#include "proto.h"
#include "drv_rtt.h"
#include "fw_version.h"

#define PROTO_VERSION       0x01U
#define USER_LAYOUT_VERSION 1U /* 用户区布局版本。步骤 5 改由用户区模块提供 */

#define FRAME_HEARTBEAT  0x00U
#define FRAME_HELLO      0x01U
#define FRAME_DIAG_FIRST 0x10U
#define FRAME_DIAG_LAST  0x1BU
#define FRAME_STATUS     0x70U
#define FRAME_REPLY      0x80U /* 应答帧号等于命令帧号加 0x80 */

#define RESULT_OK      0x00U
#define RESULT_UNKNOWN 0x01U /* 未知命令 */
#define RESULT_MODE    0x03U /* 当前模式不允许 */

#define CMD_MAX 48U /* 下行一行解码后的最大字节数 */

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

static void send_status(void)
{
    static const uint8_t frame = FRAME_STATUS;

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

/* 握手：回到初始状态，应答之后紧跟一帧产品状态。已经在线时再次握手也这样处理。
   六轴订阅、日志、诊断在后续步骤接入后，也在这里清掉 */
static void hello(uint8_t seq)
{
    uint8_t r[13];

    r[0] = FRAME_HELLO + FRAME_REPLY;
    r[1] = seq;
    r[2] = RESULT_OK;
    r[3] = FW_VERSION_MAJOR;
    r[4] = FW_VERSION_MINOR;
    r[5] = FW_VERSION_PATCH;
    r[6] = PROTO_VERSION;
    r[7] = (uint8_t)(USER_LAYOUT_VERSION & 0xFFU);
    r[8] = (uint8_t)(USER_LAYOUT_VERSION >> 8);
    r[9] = 0U;  /* 六轴修订：未识别。步骤 3 接入 */
    r[10] = 0U; /* 六轴采样周期，微秒，2 字节：未识别为 0。步骤 3 接入 */
    r[11] = 0U;
    r[12] = 0U; /* 设备标识长度：本期没有 */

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

    /* 诊断模式在步骤 4 接入，在那之前诊断命令都是「当前模式不允许」。
       六轴订阅 0x02、日志开关 0x03、诊断模式 0x04 还没有接入，暂按未知命令应答 */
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

void proto_task_100ms(void)
{
    if (online)
    {
        send_status();
    }
}

/* 离线后停止全部推送，回到握手之前。六轴订阅、日志、诊断接入后，离线时也在这里清掉 */
void proto_task_1s(void)
{
    if (online && ++silent > LINK_SILENT_MAX)
    {
        online = false;
    }
}

bool proto_online(void)
{
    return online;
}
