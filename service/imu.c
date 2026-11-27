#include "imu.h"
#include "lsm6dsoe.h"
#include "py32f4xx_hal.h"

#define POWER_UP_MS 100U /* 上电到器件可以访问 */
#define RETRY_MS    100U /* 初始化失败后的重试和失败状态探测间隔 */
#define RETRY_N     3U   /* 连续失败这么多次后进入失败状态 */
#define DISCARD_N   3U  /* 初始化表走完后丢弃的样本对数 */
#define STALL_TICKS 10U /* 连续这么多个 10 ms 没有新点，算数据中断 */

#define FIFO_POLL_TICKS 5U /* Poll after 50 ms without a watermark batch. */

#define RING_MASK (IMU_RING_LEN - 1U)

/* Keep one ring slot free, as in the original ring interface. */
#define RING_VISIBLE (IMU_RING_LEN - 1U)

typedef char ring_len_check[((IMU_RING_LEN & RING_MASK) == 0U && IMU_RING_LEN <= 256U) ? 1 : -1];
typedef char sample_size_check[(sizeof(imu_sample_t) == LSM6DSOE_SAMPLE_BYTES) ? 1 : -1];

/* 规划里是四个状态：关断、初始化中、采样、失败。这里多出来的几个是重试和某张步骤表还没有走完 */
#define ST_BOOT           0U /* 上电等待 */
#define ST_IDENTIFY       1U /* 读取 芯片 ID */
#define ST_IDENTIFY_WAIT  2U /* 等待下一次识别重试 */
#define ST_IDENTIFY_OFF   3U /* 识别成功后的关断表 */
#define ST_OFF            4U /* 关断 */
#define ST_INIT           5U /* 初始化表 */
#define ST_INIT_WAIT      6U /* 等待下一次初始化重试 */
#define ST_RUN            7U /* 采样。丢弃前 3 对样本也在这里，丢完之前 imu_valid() 为 false */
#define ST_STOPPING       8U /* 关断表，走完回到关断 */
#define ST_FAIL_STOP      9U /* 初始化失败之后的关断表 */
#define ST_FAIL           10U /* 失败，定时探测 芯片 ID */
#define ST_FAIL_IDENTIFY  11U /* 失败状态中的 芯片 ID 探测 */
#define ST_FAIL_OFF       12U /* 恢复识别后的关断表 */
#define ST_STOP_WAIT      13U /* 停止采样时关断表失败，等待下一次重试 */

static imu_sample_t ring[IMU_RING_LEN];
static imu_sample_t batch[LSM6DSOE_BATCH_SAMPLES];
static volatile bool batch_pending;
static volatile bool batch_failed;
static volatile bool batch_more;
static volatile uint8_t batch_samples;

/* Sampling can be requested by the FIFO interrupt. */
static volatile uint16_t count;  /* 采样计数 */
static volatile uint8_t filled;  /* 本次开始采样以来入环的点数，到 RING_VISIBLE 为止 */
static volatile uint8_t discard; /* 还要丢弃的样本对数 */
static volatile bool fresh;      /* 上次 10 ms 任务之后读到过样本 */
static volatile bool sampling;   /* 允许发起读取，读到的点入环 */

static uint8_t state;
static uint8_t users;
static uint8_t sampling_holds;
static uint8_t stall; /* 连续没有新点的 10 ms 次数 */
static bool stalled;
static bool failed;
static bool identified;
static uint32_t t_boot;
static uint32_t retry_at;
static uint8_t retry_count;

static bool retry_due(void)
{
    return (uint32_t)(HAL_GetTick() - retry_at) >= RETRY_MS;
}

static bool retry_limit_reached(void)
{
    if (retry_count < RETRY_N)
    {
        retry_count++;
    }
    return retry_count >= RETRY_N;
}

static void enter_fail(void)
{
    failed = true;
    retry_at = HAL_GetTick();
    state = ST_FAIL;
}

static void identify_failed(void)
{
    if (retry_limit_reached())
    {
        enter_fail();
    }
    else
    {
        retry_at = HAL_GetTick();
        state = ST_IDENTIFY_WAIT;
    }
}

/* Keep publication out of the I2C/DMA interrupt. */
static void _imu_batch_done(uint8_t result, uint8_t samples, bool more)
{
    batch_samples = result == LSM6DSOE_SAMPLE ? samples : 0U;
    batch_failed = result == LSM6DSOE_BUS_FAIL;
    batch_more = more;
    batch_pending = false;
}

static bool _imu_publish(void)
{
    uint8_t i;
    uint8_t samples = batch_samples;
    bool more = batch_more;

    for (i = 0U; i < samples; i++)
    {
        if (discard != 0U)
        {
            discard--;
        }
        else
        {
            ring[count & RING_MASK] = batch[i];
            count++;
            if (filled < RING_VISIBLE)
            {
                filled++;
            }
        }
    }
    if (samples != 0U)
    {
        fresh = true;
        batch_more = false;
        batch_samples = 0U;
    }
    return samples != 0U && more;
}

static void kick(void)
{
    uint32_t pm = __get_PRIMASK();

    __disable_irq();
    if (sampling && !batch_pending && batch_samples == 0U && !batch_failed)
    {
        batch_pending = lsm6dsoe_read((uint8_t *)batch, _imu_batch_done);
    }
    __set_PRIMASK(pm);
}

static void sampling_start(void)
{
    batch_samples = 0U;
    batch_failed = false;
    batch_more = false;
    discard = DISCARD_N;
    filled = 0U;
    fresh = false;
    stall = 0U;
    stalled = false;
    sampling = true;

    /* 数据就绪可能在打开中断之前就已经是高电平，那样不会再有上升沿 */
    lsm6dsoe_drdy_enable(true);
    if (lsm6dsoe_drdy_high())
    {
        kick();
    }
}

/* 正在进行的那一次读取会照常做完，读到的点不入环。关断表的事务排在它后面 */
static void sampling_stop(void)
{
    sampling = false;
    lsm6dsoe_drdy_enable(false);
    stalled = false;
}

/* 把读者可见的 n 点分成两段，first 是第一点的采样计数 */
static void split(uint16_t first, uint16_t n,
                  const imu_sample_t **seg1, uint16_t *n1,
                  const imu_sample_t **seg2, uint16_t *n2)
{
    uint16_t pos = first & RING_MASK;
    uint16_t a = (uint16_t)(IMU_RING_LEN - pos);

    if (a > n)
    {
        a = n;
    }
    *seg1 = &ring[pos];
    *n1 = a;
    *seg2 = ring;
    *n2 = (uint16_t)(n - a);
}

void imu_init(void)
{
    t_boot = HAL_GetTick();
    state = ST_BOOT;
    retry_at = t_boot;
    retry_count = 0U;
}

void imu_request(uint8_t user, bool on)
{
    if (on)
    {
        users |= user;
    }
    else
    {
        users &= (uint8_t)~user;
    }
}

void imu_suspend_sampling(uint8_t owner, bool suspend)
{
    if (suspend)
    {
        sampling_holds |= owner;
    }
    else
    {
        sampling_holds &= (uint8_t)~owner;
    }
}

void imu_task(void)
{
    uint8_t r;
    bool wanted = users != 0U && sampling_holds == 0U;

    switch (state)
    {
    case ST_BOOT:
        if ((uint32_t)(HAL_GetTick() - t_boot) > POWER_UP_MS)
        {
            lsm6dsoe_identify_start();
            state = ST_IDENTIFY;
        }
        break;

    case ST_IDENTIFY:
        r = lsm6dsoe_table_poll();
        if (r == LSM6DSOE_OK)
        {
            identified = true;
            lsm6dsoe_off_start();
            state = ST_IDENTIFY_OFF;
        }
        else if (r == LSM6DSOE_FAIL)
        {
            identified = false;
            identify_failed();
        }
        break;

    case ST_IDENTIFY_WAIT:
        if (retry_due())
        {
            lsm6dsoe_identify_start();
            state = ST_IDENTIFY;
        }
        break;

    case ST_IDENTIFY_OFF:
        r = lsm6dsoe_table_poll();
        if (r == LSM6DSOE_OK)
        {
            retry_count = 0U;
            state = ST_OFF;
        }
        else if (r == LSM6DSOE_FAIL)
        {
            identify_failed();
        }
        break;

    case ST_OFF:
        if (wanted)
        {
            lsm6dsoe_init_start();
            state = ST_INIT;
        }
        break;

    case ST_INIT:
        r = lsm6dsoe_table_poll();
        if (r == LSM6DSOE_OK)
        {
            identified = true;
            failed = false;
            retry_count = 0U;
            sampling_start();
            state = ST_RUN;
        }
        else if (r == LSM6DSOE_FAIL)
        {
            /* 表可能停在中断已经打开的那一步之后，不把器件留在那个状态 */
            failed = true;
            (void)retry_limit_reached();
            lsm6dsoe_off_start();
            state = ST_FAIL_STOP;
        }
        break;

    case ST_RUN:
        if (batch_failed)
        {
            /* A partial FIFO read can leave the read pointer between samples. */
            sampling_stop();
            failed = true;
            (void)retry_limit_reached();
            lsm6dsoe_off_start();
            state = ST_FAIL_STOP;
        }
        else if (!wanted)
        {
            sampling_stop();
            lsm6dsoe_off_start();
            state = ST_STOPPING;
        }
        else if (_imu_publish())
        {
            kick();
        }
        break;

    case ST_STOPPING:
        /* 关断表没有读回确认就不算关断，否则可能带着 ODR 和中断进 STOP2。
           按 100 ms 间隔重试，连续失败 3 次后转失败，由失败状态的定时识别再写关断表。
           日志接入后在失败处记一条 */
        r = lsm6dsoe_table_poll();
        if (r == LSM6DSOE_OK)
        {
            retry_count = 0U;
            state = ST_OFF;
        }
        else if (r == LSM6DSOE_FAIL)
        {
            if (retry_limit_reached())
            {
                enter_fail();
            }
            else
            {
                retry_at = HAL_GetTick();
                state = ST_STOP_WAIT;
            }
        }
        break;

    case ST_STOP_WAIT:
        /* 期间又有采样请求也先把关断做完，回到关断后再走初始化 */
        if (retry_due())
        {
            lsm6dsoe_off_start();
            state = ST_STOPPING;
        }
        break;

    case ST_FAIL_STOP:
        if (lsm6dsoe_table_poll() != LSM6DSOE_BUSY)
        {
            if (retry_count >= RETRY_N)
            {
                enter_fail();
            }
            else
            {
                retry_at = HAL_GetTick();
                state = ST_INIT_WAIT;
            }
        }
        break;

    case ST_INIT_WAIT:
        if (retry_due())
        {
            if (!wanted)
            {
                retry_count = 0U;
                state = ST_OFF;
            }
            else
            {
                lsm6dsoe_init_start();
                state = ST_INIT;
            }
        }
        break;

    case ST_FAIL:
        if (sampling_holds == 0U && retry_due())
        {
            lsm6dsoe_identify_start();
            state = ST_FAIL_IDENTIFY;
        }
        break;

    case ST_FAIL_IDENTIFY:
        r = lsm6dsoe_table_poll();
        if (r == LSM6DSOE_OK)
        {
            identified = true;
            lsm6dsoe_off_start();
            state = ST_FAIL_OFF;
        }
        else if (r == LSM6DSOE_FAIL)
        {
            retry_at = HAL_GetTick();
            state = ST_FAIL;
        }
        break;

    case ST_FAIL_OFF:
        r = lsm6dsoe_table_poll();
        if (r == LSM6DSOE_OK)
        {
            retry_count = 0U;
            failed = false;
            state = ST_OFF;
        }
        else if (r == LSM6DSOE_FAIL)
        {
            retry_at = HAL_GetTick();
            state = ST_FAIL;
        }
        break;

    default:
        state = ST_FAIL;
        retry_at = HAL_GetTick();
        break;
    }
}

void imu_task_10ms(void)
{
    if (state != ST_RUN)
    {
        return;
    }

    if (fresh)
    {
        fresh = false;
        stall = 0U;
        stalled = false;
    }
    else if (stall < STALL_TICKS && ++stall == STALL_TICKS)
    {
        stalled = true;
    }

    /* Recover a missed watermark edge, including one cleared during a FIFO read. */
    if (lsm6dsoe_drdy_high() || stall >= FIFO_POLL_TICKS)
    {
        kick();
    }
}

void imu_drdy_isr(void)
{
    kick();
}

bool imu_is_off(void)
{
    return state == ST_OFF || state == ST_FAIL;
}

bool imu_valid(void)
{
    return state == ST_RUN && discard == 0U && !stalled;
}

bool imu_failed(void)
{
    return failed;
}

bool imu_stalled(void)
{
    return stalled;
}

uint8_t imu_revision(void)
{
    return identified ? lsm6dsoe_revision() : 0U;
}

uint16_t imu_period_us(void)
{
    return identified ? lsm6dsoe_period_us() : 0U;
}

uint16_t imu_count(void)
{
    return count;
}

uint16_t imu_ring_read(uint16_t *rd, uint16_t max,
                       const imu_sample_t **seg1, uint16_t *n1,
                       const imu_sample_t **seg2, uint16_t *n2)
{
    uint16_t head = count;
    uint16_t n = (uint16_t)(head - *rd);

    /* 落后超过可见的点数：拉到最旧的一点。日志接入后在这里记一条事件 */
    if (n > RING_VISIBLE)
    {
        n = RING_VISIBLE;
        *rd = (uint16_t)(head - n);
    }
    if (n > max)
    {
        n = max;
    }

    split(*rd, n, seg1, n1, seg2, n2);
    *rd = (uint16_t)(*rd + n);
    return n;
}

uint16_t imu_ring_peek(uint16_t n,
                       const imu_sample_t **seg1, uint16_t *n1,
                       const imu_sample_t **seg2, uint16_t *n2)
{
    uint16_t head;
    uint16_t have;
    uint32_t pm = __get_PRIMASK();

    /* 计数和已入环的点数要取同一时刻的 */
    __disable_irq();
    head = count;
    have = filled;
    __set_PRIMASK(pm);

    if (n > have)
    {
        n = have;
    }
    split((uint16_t)(head - n), n, seg1, n1, seg2, n2);
    return n;
}
