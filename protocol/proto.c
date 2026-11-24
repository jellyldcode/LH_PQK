#include "proto.h"
#include "drv_rtt.h"
#include "fw_version.h"
#include "imu.h"

#define PROTO_VERSION       0x01U
#define USER_LAYOUT_VERSION 1U /* 用户区布局版本。步骤 5 改由用户区模块提供 */

#define FRAME_HEARTBEAT  0x00U
#define FRAME_HELLO      0x01U
#define FRAME_IMU_SUB    0x02U
#define FRAME_DIAG_FIRST 0x10U
#define FRAME_DIAG_LAST  0x1BU
#define FRAME_STATUS     0x70U
#define FRAME_IMU_BATCH  0x72U
#define FRAME_REPLY      0x80U /* 应答帧号等于命令帧号加 0x80 */

#define RESULT_OK      0x00U
#define RESULT_UNKNOWN 0x01U /* 未知命令 */
#define RESULT_PARAM   0x02U /* 参数错误 */
#define RESULT_MODE    0x03U /* 当前模式不允许 */

#define CMD_MAX 48U /* 下行一行解码后的最大字节数 */

#define IMU_BATCH_MAX     16U   /* 六轴批一帧最多的点数 */
#define IMU_BATCH_INVALID 0x01U /* 批标志 bit0：这一批无效，点数为 0 */

/* 链路超时每 1 s 判定一次。计数超过 3 才算离线，这样静默不会少于 3 秒，实际在 3～4 秒之间 */
#define LINK_SILENT_MAX 3U

proto_status_t proto_status = {
    .phase = PROTO_PHASE_STANDBY,
    .batt_level = 0xFFU,
    .batt_mv = 0xFFFFU,
    .batt_idle_mv = 0xFFFFU,
    .batt_idle_time = 0xFFFFFFFFU,
    .press_e1 = { 0xFFU, 0xFFU },
    .speed = 0x7F,
    .track = 0x30U,
};

/* 状态帧共 31 字节，结构体占其中的偏移 1～29 */
typedef char proto_status_size_check[(sizeof(proto_status_t) == 29U) ? 1 : -1];

static bool online;
static uint8_t silent; /* 最近一条下行帧之后已经做过的 1 s 判定次数 */
static uint8_t drops;  /* 握手后因上行环放不下而丢掉的行数，回绕 */
static uint8_t cmd[CMD_MAX];

static bool imu_sub;    /* 已订阅六轴 */
static uint16_t imu_rd; /* 六轴批已经发到的采样计数 */

static bool line_begin(uint8_t bytes)
{
    if (drv_rtt_line_begin((uint16_t)(2U * bytes)))
    {
        return true;
    }
    drops++;
    return false;
}

static bool send_line(const uint8_t *data, uint8_t len)
{
    if (!line_begin(len))
    {
        return false;
    }
    drv_rtt_line_write(data, len);
    drv_rtt_line_commit();
    return true;
}

/* 订阅或取消订阅六轴。订阅从当前的采样计数开始发，之前环里的点不补发 */
static void imu_subscribe(bool on)
{
    if (on && !imu_sub)
    {
        imu_rd = imu_count();
    }
    imu_sub = on;
    imu_request(IMU_USER_SUBSCRIBE, on);
}

/* 六轴批：上一批之后入环的点，最多 16 点，直接从六轴环写进上行环。
   104 Hz 下 100 ms 是 10 或 11 点，偶尔积压时剩下的留给下一批。
   一个点都没有时发无效批，首点采样计数填当前计数。
   这一行放不下时这些点留给下一批；上位机一直不读，落后到环里放不下才丢点 */
static void send_imu(void)
{
    const imu_sample_t *seg1;
    const imu_sample_t *seg2;
    uint16_t n1;
    uint16_t n2;
    uint16_t n = imu_ring_read(&imu_rd, IMU_BATCH_MAX, &seg1, &n1, &seg2, &n2);
    uint16_t first = (uint16_t)(imu_rd - n);
    uint8_t head[5];

    head[0] = FRAME_IMU_BATCH;
    head[1] = (n == 0U) ? IMU_BATCH_INVALID : 0U;
    head[2] = (uint8_t)(first & 0xFFU);
    head[3] = (uint8_t)(first >> 8);
    head[4] = (uint8_t)n;

    if (!line_begin((uint8_t)(sizeof(head) + n * sizeof(imu_sample_t))))
    {
        imu_rd = first;
        return;
    }
    drv_rtt_line_write(head, sizeof(head));
    drv_rtt_line_write(seg1, (uint16_t)(n1 * sizeof(imu_sample_t)));
    drv_rtt_line_write(seg2, (uint16_t)(n2 * sizeof(imu_sample_t)));
    drv_rtt_line_commit();
}

static void send_status(void)
{
    static const uint8_t frame = FRAME_STATUS;

    proto_status.sample_count = imu_count();

    if (!line_begin((uint8_t)(sizeof(proto_status) + 2U)))
    {
        return;
    }
    drv_rtt_line_write(&frame, 1U);
    drv_rtt_line_write(&proto_status, sizeof(proto_status));
    drv_rtt_line_write(&drops, 1U);
    drv_rtt_line_commit();
}

static void reply(uint8_t frame, uint8_t seq, uint8_t result)
{
    uint8_t r[3];

    r[0] = (uint8_t)(frame + FRAME_REPLY);
    r[1] = seq;
    r[2] = result;
    (void)send_line(r, sizeof(r));
}

/* 握手：回到初始状态，取消六轴订阅，应答之后紧跟一帧产品状态。已经在线时再次握手也这样处理。
   日志、诊断在后续步骤接入后，也在这里清掉 */
static void hello(uint8_t seq)
{
    uint8_t r[13];
    uint16_t period = imu_period_us();

    r[0] = FRAME_HELLO + FRAME_REPLY;
    r[1] = seq;
    r[2] = RESULT_OK;
    r[3] = FW_VERSION_MAJOR;
    r[4] = FW_VERSION_MINOR;
    r[5] = FW_VERSION_PATCH;
    r[6] = PROTO_VERSION;
    r[7] = (uint8_t)(USER_LAYOUT_VERSION & 0xFFU);
    r[8] = (uint8_t)(USER_LAYOUT_VERSION >> 8);
    r[9] = imu_revision(); /* 六轴修订：3 是 LSM6DSOE，0 是没有识别到 */
    r[10] = (uint8_t)(period & 0xFFU); /* 六轴采样周期，微秒，2 字节：没有识别到为 0 */
    r[11] = (uint8_t)(period >> 8);
    r[12] = 0U; /* 设备标识长度：本期没有 */

    imu_subscribe(false);
    drops = 0U;
    silent = 0U;

    /* 应答写不进上行环就不算握手成功，上位机超时后会重发 */
    online = send_line(r, sizeof(r));
    if (online)
    {
        send_status();
    }
}

void proto_init(void)
{
    drv_rtt_init();
}

bool proto_poll(void)
{
    uint8_t len = drv_rtt_line_take(cmd, sizeof(cmd));
    uint8_t frame;

    if (len == 0U)
    {
        return false;
    }
    frame = cmd[0];

    if (frame == FRAME_HELLO && len >= 2U)
    {
        hello(cmd[1]);
        return true;
    }

    /* 握手之前只认握手，其余的行丢弃，不应答 */
    if (!online)
    {
        return true;
    }
    silent = 0U;

    /* 心跳没有序号，没有应答。其余命令至少要有帧号和序号，比这短的整行丢弃 */
    if (frame == FRAME_HEARTBEAT || len < 2U)
    {
        return true;
    }

    /* 六轴订阅：参数 1 字节，1 订阅，0 取消。重复订阅或重复取消都应答成功。缺参数的行整行丢弃 */
    if (frame == FRAME_IMU_SUB)
    {
        if (len < 3U)
        {
            return true;
        }
        if (cmd[2] > 1U)
        {
            reply(frame, cmd[1], RESULT_PARAM);
        }
        else
        {
            imu_subscribe(cmd[2] == 1U);
            reply(frame, cmd[1], RESULT_OK);
        }
        return true;
    }

    /* 诊断模式在步骤 4 接入，在那之前诊断命令都是「当前模式不允许」。
       日志开关 0x03、诊断模式 0x04 还没有接入，暂按未知命令应答 */
    if (frame >= FRAME_DIAG_FIRST && frame <= FRAME_DIAG_LAST)
    {
        reply(frame, cmd[1], RESULT_MODE);
    }
    else
    {
        reply(frame, cmd[1], RESULT_UNKNOWN);
    }
    return true;
}

/* 一次发送里的顺序是六轴批、分区记录、产品状态。分区记录步骤 7 接入 */
void proto_task_100ms(void)
{
    if (!online)
    {
        return;
    }
    if (imu_sub)
    {
        send_imu();
    }
    send_status();
}

/* 离线后停止全部推送，回到握手之前，六轴订阅一并取消。日志、诊断接入后，离线时也在这里清掉 */
void proto_task_1s(void)
{
    if (online && ++silent > LINK_SILENT_MAX)
    {
        online = false;
        imu_subscribe(false);
    }
}

bool proto_online(void)
{
    return online;
}
