#include "imu.h"
#include "lsm6dsoe.h"
#include "py32f4xx_hal.h"

#define POWER_UP_MS 10U /* 上电到器件可以访问 */
#define DISCARD_N   3U  /* 初始化表走完后丢弃的样本对数 */
#define STALL_TICKS 10U /* 连续这么多个 10 ms 没有新点，算数据中断 */

#define RING_MASK (IMU_RING_LEN - 1U)

/* 读者能看到的点数。写入槽就是最旧的那一槽，DMA 随时可能在改它，所以比环少 1 */
#define RING_VISIBLE (IMU_RING_LEN - 1U)

typedef char ring_len_check[((IMU_RING_LEN & RING_MASK) == 0U && IMU_RING_LEN <= 256U) ? 1 : -1];
typedef char sample_size_check[(sizeof(imu_sample_t) == 12U) ? 1 : -1];

/* 规划里是四个状态：关断、初始化中、采样、失败。这里多出来的几个是某张步骤表还没有走完 */
#define ST_BOOT      0U /* 上电等待 */
#define ST_IDENTIFY  1U /* 上电后的关断表：识别器件，并保证它不在出数 */
#define ST_OFF       2U /* 关断 */
#define ST_INIT      3U /* 初始化表 */
#define ST_RUN       4U /* 采样。丢弃前 3 对样本也在这里，丢完之前 imu_valid() 为 false */
#define ST_STOPPING  5U /* 关断表，走完回到关断 */
#define ST_FAIL_STOP 6U /* 初始化失败之后的关断表 */
#define ST_FAIL      7U /* 失败 */

static imu_sample_t ring[IMU_RING_LEN];

/* 下面带 volatile 的在采样完成的中断里改写 */
static volatile uint16_t count;  /* 采样计数 */
static volatile uint8_t filled;  /* 本次开始采样以来入环的点数，到 RING_VISIBLE 为止 */
static volatile uint8_t discard; /* 还要丢弃的样本对数 */
static volatile bool fresh;      /* 上次 10 ms 任务之后读到过样本 */
static volatile bool sampling;   /* 允许发起读取，读到的点入环 */

static uint8_t state;
static uint8_t users;
static uint8_t stall; /* 连续没有新点的 10 ms 次数 */
static bool stalled;
static bool failed;
static bool identified;
static uint32_t t_boot;

/* 一次读取结束。在中断里，或者关着中断调用 */
static void sample_done(uint8_t result)
{
    if (result != LSM6DSOE_SAMPLE || !sampling)
    {
        return;
    }

    fresh = true;
    if (discard != 0U)
    {
        discard--;
        return;
    }

    /* 12 字节已经对调好。计数加 1，读者从这一刻起能看到这个槽 */
    count++;
    if (filled < RING_VISIBLE)
    {
        filled++;
    }
}

/* 发起一次读取，数据直接读进环的写入槽。上一次读取没有结束时什么都不做。
   取写入槽和发起读取之间不能插进采样完成的中断，否则数据会读进已经发布的槽 */
static void kick(void)
{
    uint32_t pm = __get_PRIMASK();

    __disable_irq();
    if (sampling)
    {
        (void)lsm6dsoe_read((uint8_t *)&ring[count & RING_MASK], sample_done);
    }
    __set_PRIMASK(pm);
}

static void sampling_start(void)
{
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

void imu_task(void)
{
    uint8_t r;

    switch (state)
    {
    case ST_BOOT:
        if ((uint32_t)(HAL_GetTick() - t_boot) > POWER_UP_MS)
        {
            lsm6dsoe_off_start();
            state = ST_IDENTIFY;
        }
        break;

    case ST_IDENTIFY:
        /* 握手要报六轴修订，所以不等有人要六轴就先识别。
           MCU 复位而六轴没有掉电时，器件可能还在出数，这张表顺便把它关掉 */
        r = lsm6dsoe_table_poll();
        if (r != LSM6DSOE_BUSY)
        {
            identified = (r == LSM6DSOE_OK);
            state = ST_OFF;
        }
        break;

    case ST_OFF:
        if (users != 0U)
        {
            failed = false;
            lsm6dsoe_init_start();
            state = ST_INIT;
        }
        break;

    case ST_INIT:
        r = lsm6dsoe_table_poll();
        if (r == LSM6DSOE_OK)
        {
            identified = true;
            sampling_start();
            state = ST_RUN;
        }
        else if (r == LSM6DSOE_FAIL)
        {
            /* 表可能停在中断已经打开的那一步之后，不把器件留在那个状态 */
            failed = true;
            lsm6dsoe_off_start();
            state = ST_FAIL_STOP;
        }
        break;

    case ST_RUN:
        if (users == 0U)
        {
            sampling_stop();
            lsm6dsoe_off_start();
            state = ST_STOPPING;
        }
        break;

    case ST_STOPPING:
        /* 关断表失败没有对应的报错位。日志接入后在这里记一条 */
        if (lsm6dsoe_table_poll() != LSM6DSOE_BUSY)
        {
            state = ST_OFF;
        }
        break;

    case ST_FAIL_STOP:
        if (lsm6dsoe_table_poll() != LSM6DSOE_BUSY)
        {
            state = ST_FAIL;
        }
        break;

    default: /* ST_FAIL：不自动重试，等所有使用者放手 */
        if (users == 0U)
        {
            state = ST_OFF;
        }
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

    /* 状态里两位没有同时就绪的那一次没有读数据，INT1 停在高电平，不会再有上升沿 */
    if (lsm6dsoe_drdy_high())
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
    return identified ? LSM6DSOE_REVISION : 0U;
}

uint16_t imu_period_us(void)
{
    return identified ? LSM6DSOE_PERIOD_US : 0U;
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
