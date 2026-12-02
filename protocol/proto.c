#include "proto.h"
#include "product.h"
#include "user_data.h"
#include "drv_rtt.h"
#include "fw_version.h"
#include "imu.h"
#include "drv_adc.h"
#include "gt6699.h"
#include "key.h"
#include "m68.h"
#include "outputs.h"
#include "pcf8563.h"
#include "sensor_power.h"
#include <string.h>

#define PROTO_VERSION       0x02U

#define FRAME_HEARTBEAT  0x00U
#define FRAME_HELLO      0x01U
#define FRAME_IMU_SUB    0x02U
#define FRAME_DIAG_MODE  0x04U
#define FRAME_DIAG_CAL   0x10U
#define FRAME_DIAG_BOOST 0x11U
#define FRAME_DIAG_PUMP  0x12U
#define FRAME_DIAG_LED   0x13U
#define FRAME_DIAG_VOICE 0x14U
#define FRAME_DIAG_CHARGE 0x15U
#define FRAME_DIAG_RTC   0x16U
#define FRAME_DIAG_NFC_READ 0x17U
#define FRAME_DIAG_NFC_WRITE 0x18U
#define FRAME_DIAG_USER_READ 0x19U
#define FRAME_DIAG_PREFIX 0x1AU
#define FRAME_DIAG_RESTORE 0x1BU
#define FRAME_DIAG_LAST FRAME_DIAG_RESTORE
#define FRAME_RTC_READ 0x1CU
#define FRAME_ZONE 0x71U
#define ZONE_QUEUE_SIZE 8U
#define USER_READ_MAX 48U
#define FRAME_STATUS     0x70U
#define FRAME_IMU_BATCH  0x72U
#define FRAME_DIAG_STATUS 0x73U
#define FRAME_REPLY      0x80U /* 应答帧号等于命令帧号加 0x80 */

#define RESULT_OK      0x00U
#define RESULT_UNKNOWN 0x01U /* 未知命令 */
#define RESULT_PARAM   0x02U /* 参数错误 */
#define RESULT_MODE    0x03U /* 当前模式不允许 */

#define RESULT_BUSY    0x04U
#define RESULT_HW      0x05U
#define RESULT_BOOST   0x06U
#define RESULT_PENDING 0xFFU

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

/* 状态帧共 32 字节，结构体占其中的偏移 1～29。偏移 30 的上行丢弃次数、偏移 31 的状态帧序号在发送时加上 */
typedef char proto_status_size_check[(sizeof(proto_status_t) == 29U) ? 1 : -1];

static bool online;
static bool diagnostic;
static uint8_t diag_pending;
static uint8_t diag_seq;
static bool diag_reply;
static bool diag_tag_dirty;
static bool diag_rewrite;
static uint8_t rtc_reply[8];
static bool rtc_retiming;
static bool rtc_write_failed;
static struct
{
    uint8_t start;
    uint8_t length;
    uint8_t zone;
} zones[ZONE_QUEUE_SIZE];
static uint8_t zone_read;
static uint8_t zone_count;
static uint8_t silent; /* 最近一条下行帧之后已经做过的 1 s 判定次数 */
static uint8_t drops;  /* 握手后因上行环放不下而丢掉的行数，回绕 */
static uint8_t status_seq; /* 下一帧产品状态的序号。握手时清零，每次发送加 1，整行丢弃时也加 */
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
   点之后是压感条数和压感记录，见帧命令表 5.3 节。
   这一行放不下时这些点和压感记录都留给下一批；上位机一直不读，落后到环里放不下才丢点 */
static void send_imu(void)
{
    const imu_sample_t *seg1;
    const imu_sample_t *seg2;
    uint16_t n1;
    uint16_t n2;
    uint16_t n = imu_ring_read(&imu_rd, IMU_BATCH_MAX, &seg1, &n1, &seg2, &n2);
    uint16_t first = (uint16_t)(imu_rd - n);
    uint8_t head[5];
    uint8_t press[1U + M68_PRESS_BATCH_MAX];

    head[0] = FRAME_IMU_BATCH;
    head[1] = (n == 0U) ? IMU_BATCH_INVALID : 0U;
    head[2] = (uint8_t)(first & 0xFFU);
    head[3] = (uint8_t)(first >> 8);
    head[4] = (uint8_t)n;
    press[0] = m68_press_peek(first, n, &press[1]);

    if (!line_begin((uint8_t)(sizeof(head) + n * sizeof(imu_sample_t) + 1U + press[0])))
    {
        imu_rd = first;
        return;
    }
    drv_rtt_line_write(head, sizeof(head));
    drv_rtt_line_write(seg1, (uint16_t)(n1 * sizeof(imu_sample_t)));
    drv_rtt_line_write(seg2, (uint16_t)(n2 * sizeof(imu_sample_t)));
    drv_rtt_line_write(press, (uint16_t)(1U + press[0]));
    drv_rtt_line_commit();
    m68_press_drop(press[0]);
}

void proto_zone_reset(void)
{
    zone_read = 0U;
    zone_count = 0U;
}

void proto_zone_record(uint8_t start, uint8_t length, uint8_t zone)
{
    uint8_t index;

    if (!online || diagnostic || length == 0U || (uint16_t)start + length > 255U || zone > 6U)
    {
        return;
    }
    if (zone_count == ZONE_QUEUE_SIZE)
    {
        drops++;
        return;
    }
    index = (uint8_t)((zone_read + zone_count) % ZONE_QUEUE_SIZE);
    zones[index].start = start;
    zones[index].length = length;
    zones[index].zone = zone;
    zone_count++;
}

static void _proto_send_zones(void)
{
    uint8_t frame[4] = {FRAME_ZONE, 0U, 1U, 0U};

    while (zone_count != 0U)
    {
        frame[1] = zones[zone_read].start;
        frame[2] = zones[zone_read].length;
        frame[3] = zones[zone_read].zone;
        (void)send_line(frame, sizeof(frame));
        zone_read = (uint8_t)((zone_read + 1U) % ZONE_QUEUE_SIZE);
        zone_count--;
    }
}

static void send_status(void)
{
    static const uint8_t frame = FRAME_STATUS;
    uint8_t seq = status_seq++;

    proto_status.sample_count = imu_count();

    /* 放不下时这一帧的序号照样用掉，上位机从序号跳变看出设备侧丢了状态帧 */
    if (!line_begin((uint8_t)(sizeof(proto_status) + 3U)))
    {
        return;
    }
    drv_rtt_line_write(&frame, 1U);
    drv_rtt_line_write(&proto_status, sizeof(proto_status));
    drv_rtt_line_write(&drops, 1U);
    drv_rtt_line_write(&seq, 1U);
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

static void _proto_diag_mode(bool on)
{
    if (diagnostic == on)
    {
        return;
    }
    diagnostic = on;
    if (on)
    {
        product_enter_diagnostic();
    }
    proto_zone_reset();
    imu_request(IMU_USER_DIAG, on);
    sensor_power_request(SENSOR_POWER_DIAG, on);
    m68_enable(on);
    gt6699_probe(on);
    if (!on)
    {
        diag_reply = false;
        user_data_cancel_prefix();
        if (diag_pending == FRAME_DIAG_NFC_READ || diag_pending == FRAME_DIAG_NFC_WRITE)
        {
            gt6699_block_cancel();
            diag_pending = 0U;
        }
        else if (diag_pending == FRAME_DIAG_CAL || (diag_pending == FRAME_DIAG_RTC && pcf8563_cancel_set()))
        {
            diag_pending = 0U;
        }
        diag_rewrite |= diag_tag_dirty;
        diag_tag_dirty = false;
        outputs_stop();
        if (imu_sub)
        {
            imu_rd = imu_count();
        }
    }
}

static void _proto_diag_reply(uint8_t frame, uint8_t seq, const uint8_t *data, uint8_t length)
{
    uint8_t out[3U + USER_READ_MAX];

    out[0] = (uint8_t)(frame + FRAME_REPLY);
    out[1] = seq;
    out[2] = RESULT_OK;
    if (length != 0U)
    {
        memcpy(&out[3], data, length);
    }
    (void)send_line(out, (uint8_t)(3U + length));
}

static uint8_t _proto_user_result(uint8_t result)
{
    switch (result)
    {
    case USER_PENDING:
        return RESULT_PENDING;
    case USER_OK:
        return RESULT_OK;
    case USER_BUSY:
        return RESULT_BUSY;
    case USER_PARAM:
        return RESULT_PARAM;
    default:
        return RESULT_HW;
    }
}

static uint8_t _proto_diag_output(uint8_t frame, const uint8_t *p, uint8_t len)
{
    switch (frame)
    {
    case FRAME_DIAG_BOOST:
    case FRAME_DIAG_CHARGE:
        if (len != 1U || p[0] > 1U)
        {
            return RESULT_PARAM;
        }
        if (frame == FRAME_DIAG_BOOST)
        {
            outputs_boost(p[0] != 0U);
        }
        else
        {
            outputs_charge(p[0] != 0U);
        }
        return RESULT_OK;
    case FRAME_DIAG_PUMP:
        if (len != 2U || p[0] > 2U || (p[0] != 0U && p[1] > 100U))
        {
            return RESULT_PARAM;
        }
        if (p[0] == 2U)
        {
            user_settings_t settings = user_data_settings();

            settings.pump = p[1];
            return _proto_user_result(user_data_save_settings(&settings));
        }
        outputs_pump(p[0] == 0U ? 0U : p[1], false);
        return RESULT_OK;
    case FRAME_DIAG_VOICE:
        if (len != 1U)
        {
            return RESULT_PARAM;
        }
        return outputs_voice(p[0]) ? RESULT_OK : RESULT_BUSY;
    default:
        return RESULT_UNKNOWN;
    }
}

static uint8_t _proto_diag_async(uint8_t frame, const uint8_t *p, uint8_t len)
{
    switch (frame)
    {
    case FRAME_DIAG_CAL:
        if (len != 1U || p[0] > 1U)
        {
            return RESULT_PARAM;
        }
        if (p[0] == 0U)
        {
            m68_cal_stop();
            return RESULT_OK;
        }
        return m68_cal_start() ? RESULT_PENDING : RESULT_BUSY;
    case FRAME_DIAG_RTC:
        if (len != 7U || !pcf8563_valid_fields(p))
        {
            return RESULT_PARAM;
        }
        if (user_data_busy())
        {
            return RESULT_BUSY;
        }
        rtc_retiming = false;
        rtc_write_failed = false;
        return pcf8563_set(p) ? RESULT_PENDING : RESULT_BUSY;
    case FRAME_DIAG_NFC_READ:
        if (len != 1U)
        {
            return RESULT_PARAM;
        }
        return !user_data_busy() && !diag_rewrite && gt6699_block_start(p[0], NULL) ? RESULT_PENDING : RESULT_BUSY;
    case FRAME_DIAG_NFC_WRITE:
        if (len != 1U + GT6699_BLOCK_SIZE || p[0] < 1U || p[0] > 0x70U)
        {
            return RESULT_PARAM;
        }
        if (user_data_busy() || diag_rewrite || !gt6699_block_start(p[0], &p[1]))
        {
            return RESULT_BUSY;
        }
        diag_tag_dirty = true;
        return RESULT_PENDING;
    default:
        return RESULT_UNKNOWN;
    }
}

static void _proto_user_read(uint8_t seq, const uint8_t *p, uint8_t len)
{
    uint8_t data[USER_READ_MAX];
    uint16_t offset;

    if (len == 3U && p[2] <= USER_READ_MAX)
    {
        offset = (uint16_t)(p[0] | ((uint16_t)p[1] << 8U));
        if (user_data_read(offset, data, p[2]))
        {
            _proto_diag_reply(FRAME_DIAG_USER_READ, seq, data, p[2]);
            return;
        }
    }
    reply(FRAME_DIAG_USER_READ, seq, RESULT_PARAM);
}

static void _proto_diag_command(uint8_t frame, uint8_t seq, const uint8_t *p, uint8_t len)
{
    uint8_t result;
    uint8_t colors[OUTPUTS_LED_RGB_BYTES];

    if (!diagnostic)
    {
        reply(frame, seq, RESULT_MODE);
        return;
    }
    if (diag_pending != 0U)
    {
        reply(frame, seq, RESULT_BUSY);
        return;
    }
    if (frame == FRAME_DIAG_USER_READ)
    {
        _proto_user_read(seq, p, len);
        return;
    }
    if (frame == FRAME_DIAG_LED)
    {
        if (len != 4U || (p[0] & 0xC0U) != 0U)
        {
            reply(frame, seq, RESULT_PARAM);
        }
        else if (p[0] != 0U && !outputs_boost_ready())
        {
            reply(frame, seq, RESULT_BOOST);
        }
        else
        {
            outputs_led_set(p[0], &p[1]);
            outputs_led_get(colors);
            _proto_diag_reply(frame, seq, colors, sizeof(colors));
        }
        return;
    }
    if (frame == FRAME_DIAG_CAL || (frame >= FRAME_DIAG_RTC && frame <= FRAME_DIAG_NFC_WRITE))
    {
        result = _proto_diag_async(frame, p, len);
    }
    else if (frame == FRAME_DIAG_PREFIX)
    {
        if (len < 2U || len > USER_PREFIX_CHUNK + 2U || p[1] > 1U)
        {
            user_data_cancel_prefix();
            result = RESULT_PARAM;
        }
        else
        {
            result = _proto_user_result(user_data_prefix(p[0], p[1] != 0U, p + 2U, (uint8_t)(len - 2U)));
        }
    }
    else if (frame == FRAME_DIAG_RESTORE)
    {
        result = len == 0U ? _proto_user_result(user_data_restore()) : RESULT_PARAM;
    }
    else
    {
        result = _proto_diag_output(frame, p, len);
    }
    if (result == RESULT_PENDING)
    {
        diag_pending = frame;
        diag_seq = seq;
        diag_reply = true;
    }
    else
    {
        reply(frame, seq, result);
    }
}

static uint8_t _proto_rtc_result(void)
{
    uint8_t done;
    uint32_t after;

    if (rtc_retiming)
    {
        done = user_data_result();
        return done == USER_OK && rtc_write_failed ? USER_FAILED : done;
    }
    done = pcf8563_set_result(rtc_reply);
    if (done == PCF8563_SET_PENDING)
    {
        return USER_PENDING;
    }
    if (done == PCF8563_SET_REFUSED)
    {
        /* Nothing was written to the calendar, so the history stays as it is. */
        return USER_FAILED;
    }
    rtc_write_failed = done != PCF8563_SET_DONE;
    after = !rtc_write_failed && pcf8563_calendar_fault() == PCF8563_TIME_OK ? pcf8563_seconds() : UINT32_MAX;
    done = user_data_retime(pcf8563_before_set(), after);
    if (done == USER_PENDING)
    {
        rtc_retiming = true;
        return USER_PENDING;
    }
    return done == USER_BUSY ? USER_PENDING : USER_FAILED;
}

void proto_task(void)
{
    uint8_t data[GT6699_BLOCK_SIZE];
    const uint8_t *response = data;
    uint8_t length = 0U;
    uint8_t done;

    switch (diag_pending)
    {
    case FRAME_DIAG_CAL:
        done = m68_cal_start_result();
        break;
    case FRAME_DIAG_RTC:
        done = _proto_rtc_result();
        response = rtc_reply;
        length = sizeof(rtc_reply);
        break;
    case FRAME_DIAG_NFC_READ:
        done = gt6699_block_result(data);
        length = sizeof(data);
        break;
    case FRAME_DIAG_NFC_WRITE:
        done = gt6699_block_result(NULL);
        break;
    case FRAME_DIAG_PUMP:
    case FRAME_DIAG_PREFIX:
    case FRAME_DIAG_RESTORE:
        done = user_data_result();
        break;
    default:
        if (diag_rewrite && user_data_rewrite_ndef() == USER_PENDING)
        {
            diag_rewrite = false;
        }
        return;
    }
    if (done == USER_PENDING)
    {
        return;
    }
    if (diag_reply)
    {
        if (done == USER_OK)
        {
            _proto_diag_reply(diag_pending, diag_seq, response, length);
        }
        else
        {
            reply(diag_pending, diag_seq, RESULT_HW);
        }
    }
    diag_pending = 0U;
}

static void _proto_put_le(uint8_t *p, uint32_t value, uint8_t bytes)
{
    while (bytes != 0U)
    {
        *p++ = (uint8_t)value;
        value >>= 8U;
        bytes--;
    }
}

static void _proto_diag_status(void)
{
    const imu_sample_t *first;
    const imu_sample_t *second;
    uint16_t n1;
    uint16_t n2;
    bool imu_ready = imu_valid();
    uint8_t out[34] = {FRAME_DIAG_STATUS};

    out[1] = (imu_ready ? 0x01U : 0U) | (gt6699_ready() ? 0x02U : 0U) | (pcf8563_ready() ? 0x04U : 0U) |
             (m68_ready() ? 0x08U : 0U) | (!pcf8563_trusted() ? 0x10U : 0U) | (m68_pressure(&out[20]) ? 0x20U : 0U);
    out[3] = outputs_pump_duty();
    out[2] = (key_is_down() ? 0x01U : 0U) | ((proto_status.flags & PROTO_FLAG_USB_IN) != 0U ? 0x02U : 0U) |
             ((proto_status.flags & PROTO_FLAG_CHARGE_DONE) != 0U ? 0x04U : 0U) | (outputs_charge_on() ? 0x08U : 0U) |
             (outputs_boost_on() ? 0x10U : 0U) | (outputs_boost_ready() ? 0x20U : 0U) |
             (out[3] != 0U ? 0x40U : 0U) | (m68_cal_active() ? 0x80U : 0U);
    _proto_put_le(&out[4], drv_adc_battery_mv(), 2U);
    _proto_put_le(&out[6], drv_adc_battery_raw(), 2U);
    _proto_put_le(&out[8], proto_status.batt_idle_mv, 2U);
    _proto_put_le(&out[10], proto_status.batt_idle_time, 4U);
    _proto_put_le(&out[14], pcf8563_seconds(), 4U);
    m68_cal_status(&out[18]);
    if (imu_ready && imu_ring_peek(1U, &first, &n1, &second, &n2) != 0U)
    {
        out[1] |= 0x40U;
        memcpy(&out[22], first, sizeof(*first));
    }
    (void)send_line(out, sizeof(out));
}

/* A new handshake clears the previous session state. */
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
    r[9] = imu_revision(); /* IMU revision: 4 = LSM6DSOE with the samples in body axes, 0 = unknown. */
    r[10] = (uint8_t)(period & 0xFFU); /* 六轴采样周期，微秒，2 字节：没有识别到为 0 */
    r[11] = (uint8_t)(period >> 8);
    r[12] = 0U; /* 设备标识长度：本期没有 */

    _proto_diag_mode(false);
    imu_subscribe(false);
    proto_zone_reset();
    drops = 0U;
    status_seq = 0U;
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

    if (frame == FRAME_RTC_READ)
    {
        uint8_t response[5];
        uint32_t seconds;

        if (len != 2U)
        {
            reply(frame, cmd[1], RESULT_PARAM);
            return true;
        }
        seconds = pcf8563_seconds();
        response[0] = (uint8_t)seconds;
        response[1] = (uint8_t)(seconds >> 8U);
        response[2] = (uint8_t)(seconds >> 16U);
        response[3] = (uint8_t)(seconds >> 24U);
        response[4] = (pcf8563_ready() ? 0x01U : 0U) | (pcf8563_trusted() ? 0x02U : 0U) |
                      (pcf8563_failed() ? 0x04U : 0U);
        _proto_diag_reply(frame, cmd[1], response, sizeof(response));
    }
    else if (frame == FRAME_DIAG_MODE)
    {
        if (len != 3U || cmd[2] > 1U)
        {
            reply(frame, cmd[1], RESULT_PARAM);
        }
        else
        {
            _proto_diag_mode(cmd[2] == 1U);
            reply(frame, cmd[1], RESULT_OK);
        }
    }
    else if (frame >= FRAME_DIAG_CAL && frame <= FRAME_DIAG_LAST)
    {
        _proto_diag_command(frame, cmd[1], &cmd[2], (uint8_t)(len - 2U));
    }
    else
    {
        reply(frame, cmd[1], RESULT_UNKNOWN);
    }
    return true;
}

/* Send the IMU batch, zone records and product status in order. */
void proto_task_100ms(void)
{
    if (!online)
    {
        return;
    }
    if (diagnostic)
    {
        _proto_diag_status();
        return;
    }
    if (imu_sub)
    {
        send_imu();
    }
    _proto_send_zones();
    send_status();
}

/* A lost link clears the diagnostic and subscription state. */
void proto_task_1s(void)
{
    if (online && ++silent > LINK_SILENT_MAX)
    {
        online = false;
        _proto_diag_mode(false);
        imu_subscribe(false);
        proto_zone_reset();
    }
}

bool proto_online(void)
{
    return online;
}

bool proto_diagnostic(void)
{
    return diagnostic;
}

bool proto_rtc_pending(void)
{
    return diag_pending == FRAME_DIAG_RTC;
}

bool proto_nfc_pending(void)
{
    return diag_pending == FRAME_DIAG_NFC_READ || diag_pending == FRAME_DIAG_NFC_WRITE;
}
