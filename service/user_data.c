/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "user_data.h"
#include "drv_flash.h"
#include "drv_i2c.h"
#include "gt6699.h"
#include "imu.h"
#include "pcf8563.h"
#include "sensor_power.h"
#include "battery.h"
#include <string.h>

#define USER_MAGIC "PQK1"
#define NFC_URL_PREFIX "https://city.hexlan.com:18080/?id="
#define USER_LAYOUT_AT 4U
#define USER_SETTINGS_AT 6U
#define USER_PREFIX_LEN_AT 10U
#define USER_PREFIX_AT 11U
#define USER_HISTORY_STATUS_AT 141U
#define USER_SEQUENCE_AT 142U
#define USER_COUNT_AT 144U
#define USER_HISTORY_AT 146U
#define USER_CRC_AT 258U
#define USER_IMAGE_SIZE 260U
#define HISTORY_LIMIT 14U
#define HISTORY_ENTRY_SIZE 8U
#define REPORT_SIZE 65U
#define REPORT_WEEK_SECONDS 604800U
#define NDEF_FIRST_BLOCK 1U
#define NDEF_TLV 0x03U
#define NDEF_TERMINATOR 0xFEU

#define HISTORY_VALID 0U
#define HISTORY_RESET 1U
#define HISTORY_RTC_LOSS 2U
#define HISTORY_RTC_STOP 3U
#define HISTORY_TIME_ERROR 4U
#define HISTORY_EMPTY 5U
#define HISTORY_STORAGE_ERROR 6U

enum user_operation
{
    USER_OP_NONE,
    USER_OP_INIT,
    USER_OP_SETTINGS,
    USER_OP_PREFIX,
    USER_OP_RESTORE,
    USER_OP_RECORD,
    USER_OP_RETIME,
    USER_OP_REWRITE,
    USER_OP_INVALIDATE
};

static const user_settings_t defaults = {0U, 0U, 80U, 0x30U};
static const uint8_t mime_type[] = "application/vnd.lh-pqk.report";
static uint8_t work[272U];
static user_settings_t settings;
static user_settings_t next_settings;
static enum user_operation operation;
static uint8_t result;
static uint8_t prefix_received;
static uint32_t end_time;
static uint32_t rtc_before;
static uint32_t rtc_after;
static uint16_t duration;
static uint8_t zone_mask;
static bool crc_error;
static bool storage_failed;
static bool ndef_requested;
static bool ndef_waiting;
static bool ndef_failed;
static uint8_t ndef_block;
static uint8_t ndef_blocks;
static uint8_t rtc_fault;

static uint16_t _user_get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8U));
}

static uint32_t _user_get32(const uint8_t *p)
{
    return (uint32_t)_user_get16(p) | ((uint32_t)_user_get16(p + 2U) << 16U);
}

static void _user_put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8U);
}

static void _user_put32(uint8_t *p, uint32_t value)
{
    _user_put16(p, (uint16_t)value);
    _user_put16(p + 2U, (uint16_t)(value >> 16U));
}

static void _user_put_be16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8U);
    p[1] = (uint8_t)value;
}

static uint16_t _user_crc(const uint8_t *data, uint16_t len)
{
    uint16_t value = UINT16_MAX;
    uint8_t bit;

    while (len != 0U)
    {
        value ^= (uint16_t)*data++ << 8U;
        for (bit = 0U; bit < 8U; bit++)
        {
            value = (uint16_t)((value << 1U) ^ ((value & 0x8000U) != 0U ? 0x1021U : 0U));
        }
        len--;
    }
    return value;
}

static user_settings_t _user_read_settings(const uint8_t *image)
{
    user_settings_t value = {image[6], image[7], image[8], image[9]};

    return value;
}

static bool _user_settings_valid(const user_settings_t *value)
{
    return value->language <= 1U && value->mute <= 1U && value->pump <= 100U && value->track >= 0x30U && value->track <= 0x3AU;
}

static bool _user_valid(const uint8_t *image)
{
    user_settings_t value = _user_read_settings(image);

    return memcmp(image, USER_MAGIC, 4U) == 0 && _user_get16(image + USER_LAYOUT_AT) == USER_LAYOUT_VERSION &&
           image[USER_PREFIX_LEN_AT] <= USER_PREFIX_SIZE && image[USER_COUNT_AT] <= HISTORY_LIMIT &&
           image[USER_HISTORY_STATUS_AT] <= HISTORY_STORAGE_ERROR && _user_settings_valid(&value) &&
           _user_get16(image + USER_CRC_AT) == _user_crc(image, USER_CRC_AT);
}

static void _user_queue(enum user_operation request)
{
    operation = request;
    result = USER_PENDING;
    if (request != USER_OP_PREFIX)
    {
        prefix_received = 0U;
    }
    imu_suspend_sampling(IMU_HOLD_STORAGE, true);
}

void user_data_init(void)
{
    const uint8_t *image = drv_flash_user();

    crc_error = !_user_valid(image);
    settings = crc_error ? defaults : _user_read_settings(image);
    result = USER_OK;
    if (crc_error || image[USER_HISTORY_STATUS_AT] == HISTORY_VALID)
    {
        _user_queue(USER_OP_INIT);
    }
}

static void _user_clear_history(uint8_t *image)
{
    memset(image + USER_HISTORY_STATUS_AT, 0, USER_CRC_AT - USER_HISTORY_STATUS_AT);
    image[USER_HISTORY_STATUS_AT] = HISTORY_EMPTY;
}

static void _user_apply_settings(uint8_t *image, const user_settings_t *value)
{
    image[USER_SETTINGS_AT] = value->language;
    image[USER_SETTINGS_AT + 1U] = value->mute;
    image[USER_SETTINGS_AT + 2U] = value->pump;
    image[USER_SETTINGS_AT + 3U] = value->track;
}

static void _user_defaults(void)
{
    memset(work, 0, USER_IMAGE_SIZE);
    memcpy(work, USER_MAGIC, 4U);
    _user_put16(work + USER_LAYOUT_AT, USER_LAYOUT_VERSION);
    _user_apply_settings(work, &defaults);
    work[USER_PREFIX_LEN_AT] = sizeof(NFC_URL_PREFIX) - 1U;
    memcpy(work + USER_PREFIX_AT, NFC_URL_PREFIX, sizeof(NFC_URL_PREFIX) - 1U);
    _user_clear_history(work);
}

static void _user_append(void)
{
    uint8_t count = work[USER_COUNT_AT];
    uint8_t state = work[USER_HISTORY_STATUS_AT];
    uint8_t *entry = work + USER_HISTORY_AT;

    if (count == HISTORY_LIMIT)
    {
        count--;
    }
    memmove(entry + HISTORY_ENTRY_SIZE, entry, count * HISTORY_ENTRY_SIZE);
    _user_put32(entry, end_time);
    _user_put16(entry + 4U, duration);
    entry[6] = 0x40U | (zone_mask & 0x3FU);
    entry[7] = 0U;
    work[USER_COUNT_AT] = count + 1U;
    if (rtc_fault != 0U)
    {
        work[USER_HISTORY_STATUS_AT] = rtc_fault;
    }
    else if (end_time == UINT32_MAX || (count != 0U && state == HISTORY_VALID && end_time < _user_get32(entry + HISTORY_ENTRY_SIZE)))
    {
        work[USER_HISTORY_STATUS_AT] = HISTORY_TIME_ERROR;
    }
    else if (count == 0U)
    {
        work[USER_HISTORY_STATUS_AT] = HISTORY_VALID;
    }
}

static void _user_retime(void)
{
    uint8_t i;
    uint8_t *entry;
    int64_t delta = (int64_t)rtc_after - rtc_before;
    int64_t changed;
    bool valid = rtc_before != UINT32_MAX && rtc_after != UINT32_MAX;

    for (i = 0U; valid && i < work[USER_COUNT_AT]; i++)
    {
        entry = work + USER_HISTORY_AT + i * HISTORY_ENTRY_SIZE;
        changed = (int64_t)_user_get32(entry) + delta;
        valid = changed >= 0 && changed < UINT32_MAX && _user_get32(entry) != UINT32_MAX;
    }
    if (!valid)
    {
        if (work[USER_HISTORY_STATUS_AT] == HISTORY_VALID || work[USER_HISTORY_STATUS_AT] == HISTORY_EMPTY)
        {
            work[USER_HISTORY_STATUS_AT] = HISTORY_TIME_ERROR;
        }
        return;
    }
    for (i = 0U; i < work[USER_COUNT_AT]; i++)
    {
        entry = work + USER_HISTORY_AT + i * HISTORY_ENTRY_SIZE;
        _user_put32(entry, (uint32_t)((int64_t)_user_get32(entry) + delta));
    }
}

static bool _user_commit(void)
{
    const uint8_t *image = drv_flash_user();
    bool rebuild = operation != USER_OP_SETTINGS;
    bool initialize = operation == USER_OP_INIT && crc_error;
    bool ok;

    if (initialize)
    {
        _user_defaults();
    }
    else if (!_user_valid(image))
    {
        return false;
    }
    else if (operation == USER_OP_PREFIX)
    {
        /* Move the staged prefix before loading the remaining Flash fields. */
        memmove(work + USER_PREFIX_AT, work, prefix_received);
        memcpy(work, image, USER_PREFIX_AT);
        memset(work + USER_PREFIX_AT + prefix_received, 0, USER_PREFIX_SIZE - prefix_received);
        memcpy(work + USER_PREFIX_AT + USER_PREFIX_SIZE, image + USER_PREFIX_AT + USER_PREFIX_SIZE,
               USER_IMAGE_SIZE - USER_PREFIX_AT - USER_PREFIX_SIZE);
        work[USER_PREFIX_LEN_AT] = prefix_received;
    }
    else
    {
        memcpy(work, image, USER_IMAGE_SIZE);
    }

    switch (operation)
    {
    case USER_OP_INIT:
        if (!initialize)
        {
            work[USER_HISTORY_STATUS_AT] = HISTORY_RESET;
        }
        break;
    case USER_OP_SETTINGS:
        _user_apply_settings(work, &next_settings);
        break;
    case USER_OP_RESTORE:
        _user_apply_settings(work, &defaults);
        _user_clear_history(work);
        break;
    case USER_OP_RECORD:
        _user_append();
        break;
    case USER_OP_RETIME:
        _user_retime();
        break;
    case USER_OP_INVALIDATE:
        work[USER_HISTORY_STATUS_AT] = rtc_fault;
        break;
    default:
        break;
    }
    if (rebuild && operation != USER_OP_RESTORE && !initialize)
    {
        _user_put16(work + USER_SEQUENCE_AT, (uint16_t)(_user_get16(work + USER_SEQUENCE_AT) + 1U));
    }
    _user_put16(work + USER_CRC_AT, _user_crc(work, USER_CRC_AT));
    ok = drv_flash_user_write(work, USER_IMAGE_SIZE);
    if (ok)
    {
        settings = _user_read_settings(work);
        ndef_requested |= rebuild;
    }
    return ok;
}

static uint8_t _user_report_status(const uint8_t *image, uint32_t now)
{
    uint8_t state = image[USER_HISTORY_STATUS_AT];
    uint8_t i;

    if (state != HISTORY_VALID)
    {
        return state;
    }
    if (now == UINT32_MAX || rtc_fault != 0U)
    {
        return rtc_fault != 0U ? rtc_fault : HISTORY_TIME_ERROR;
    }
    for (i = 0U; i < image[USER_COUNT_AT]; i++)
    {
        if (_user_get32(image + USER_HISTORY_AT + i * HISTORY_ENTRY_SIZE) > now)
        {
            return HISTORY_TIME_ERROR;
        }
    }
    return HISTORY_VALID;
}

static void _user_report(uint8_t *report, const uint8_t *image)
{
    uint32_t now = pcf8563_seconds();
    uint32_t elapsed;
    uint16_t minutes;
    uint16_t seconds;
    uint8_t i;
    const uint8_t *entry;
    uint8_t *out = report + 4U;

    memset(report, 0, REPORT_SIZE);
    report[0] = 0x10U;
    report[1] = battery_level();
    report[3] = _user_report_status(image, now);
    for (i = 0U; i < image[USER_COUNT_AT]; i++)
    {
        entry = image + USER_HISTORY_AT + i * HISTORY_ENTRY_SIZE;
        minutes = UINT16_MAX;
        if (report[3] == HISTORY_VALID)
        {
            elapsed = now - _user_get32(entry);
            if (elapsed > REPORT_WEEK_SECONDS)
            {
                continue;
            }
            minutes = (uint16_t)(elapsed / 60U);
        }
        seconds = _user_get16(entry + 4U);
        _user_put_be16(out, minutes);
        out[2] = seconds <= 254U ? (uint8_t)seconds : UINT8_MAX;
        out[3] = entry[6];
        out += 4U;
        report[2]++;
    }
    if (report[3] == HISTORY_VALID && report[2] == 0U)
    {
        report[3] = HISTORY_EMPTY;
    }
    _user_put_be16(report + 60U, _user_get16(image + USER_SEQUENCE_AT));
    _user_put_be16(report + 63U, _user_crc(report, 63U));
}

static void _user_ndef_start(void)
{
    const uint8_t *image = drv_flash_user();
    uint8_t prefix_len = image[USER_PREFIX_LEN_AT];
    uint8_t *out = work;
    uint16_t size;

    ndef_requested = false;
    prefix_received = 0U;
    if (!_user_valid(image))
    {
        ndef_failed = true;
        return;
    }
    memset(work, 0, sizeof(work));
    *out++ = NDEF_TLV;
    *out++ = (uint8_t)(5U + prefix_len + 3U + sizeof(mime_type) - 1U + REPORT_SIZE);
    *out++ = 0x91U;
    *out++ = 1U;
    *out++ = prefix_len + 1U;
    *out++ = 'U';
    *out++ = 0U; /* The stored prefix already contains the URI scheme. */
    memcpy(out, image + USER_PREFIX_AT, prefix_len);
    out += prefix_len;
    *out++ = 0x52U;
    *out++ = sizeof(mime_type) - 1U;
    *out++ = REPORT_SIZE;
    memcpy(out, mime_type, sizeof(mime_type) - 1U);
    out += sizeof(mime_type) - 1U;
    _user_report(out, image);
    out += REPORT_SIZE;
    *out++ = NDEF_TERMINATOR;
    size = (uint16_t)(out - work);
    ndef_blocks = (uint8_t)((size + GT6699_BLOCK_SIZE - 1U) / GT6699_BLOCK_SIZE);
    ndef_block = 0U;
    sensor_power_request(SENSOR_POWER_NDEF, true);
}

static void _user_ndef_finish(bool ok)
{
    ndef_blocks = 0U;
    ndef_failed = !ok;
    sensor_power_request(SENSOR_POWER_NDEF, false);
}

static void _user_ndef_task(void)
{
    static const uint8_t empty[GT6699_BLOCK_SIZE] = {NDEF_TERMINATOR};
    const uint8_t *data;
    uint8_t block;
    uint8_t done;

    if (ndef_waiting)
    {
        done = gt6699_block_result(NULL);
        if (done == 0U)
        {
            return;
        }
        ndef_waiting = false;
        if (done != 1U || ndef_block == ndef_blocks)
        {
            _user_ndef_finish(done == 1U);
            return;
        }
        ndef_block++;
    }
    /* Hide the old message first and publish the new header after its payload. */
    block = ndef_block == ndef_blocks ? 0U : ndef_block;
    data = ndef_block == 0U ? empty : work + block * GT6699_BLOCK_SIZE;
    ndef_waiting = gt6699_block_start(NDEF_FIRST_BLOCK + block, data);
}

void user_data_task(bool defer_rtc_fault, bool tag_access)
{
    uint8_t status = pcf8563_calendar_fault();

    if (status == PCF8563_TIME_LOSS)
    {
        rtc_fault = HISTORY_RTC_LOSS;
    }
    else if (status == PCF8563_TIME_STOP)
    {
        rtc_fault = HISTORY_RTC_STOP;
    }
    else if (status == PCF8563_TIME_INVALID)
    {
        rtc_fault = HISTORY_TIME_ERROR;
    }
    else if (pcf8563_seconds() != UINT32_MAX)
    {
        rtc_fault = 0U;
    }
    if (ndef_blocks != 0U)
    {
        _user_ndef_task();
        return;
    }
    if (operation != USER_OP_NONE)
    {
        if (imu_is_off() && drv_i2c_idle(DRV_I2C_BUS1) && drv_i2c_idle(DRV_I2C_BUS2))
        {
            storage_failed = !_user_commit();
            result = storage_failed ? USER_FAILED : USER_OK;
            operation = USER_OP_NONE;
            prefix_received = 0U;
            imu_suspend_sampling(IMU_HOLD_STORAGE, false);
        }
        return;
    }
    if (ndef_requested && !tag_access)
    {
        _user_ndef_start();
    }
    else if (!ndef_requested && !defer_rtc_fault && !tag_access && rtc_fault != 0U && !storage_failed && drv_flash_user()[USER_HISTORY_STATUS_AT] == HISTORY_VALID)
    {
        _user_queue(USER_OP_INVALIDATE);
    }
}

user_settings_t user_data_settings(void)
{
    return settings;
}

uint8_t user_data_save_settings(const user_settings_t *value)
{
    if (!_user_settings_valid(value))
    {
        return USER_PARAM;
    }
    if (user_data_busy())
    {
        return USER_BUSY;
    }
    next_settings = *value;
    _user_queue(USER_OP_SETTINGS);
    return USER_PENDING;
}

bool user_data_read(uint16_t offset, uint8_t *data, uint8_t length)
{
    if (length == 0U || offset >= USER_DATA_SIZE || length > USER_DATA_SIZE - offset)
    {
        return false;
    }
    memcpy(data, drv_flash_user() + offset, length);
    return true;
}

uint8_t user_data_prefix(uint8_t offset, bool commit, const uint8_t *data, uint8_t length)
{
    if (user_data_busy())
    {
        return USER_BUSY;
    }
    if (offset != prefix_received || length > USER_PREFIX_CHUNK || offset + length > USER_PREFIX_SIZE || (!commit && length == 0U))
    {
        prefix_received = 0U;
        return USER_PARAM;
    }
    if (length != 0U)
    {
        memcpy(work + offset, data, length);
    }
    prefix_received = offset + length;
    if (commit)
    {
        _user_queue(USER_OP_PREFIX);
        return USER_PENDING;
    }
    return USER_OK;
}

void user_data_cancel_prefix(void)
{
    if (operation != USER_OP_PREFIX)
    {
        prefix_received = 0U;
    }
}

uint8_t user_data_restore(void)
{
    if (user_data_busy())
    {
        return USER_BUSY;
    }
    _user_queue(USER_OP_RESTORE);
    return USER_PENDING;
}

uint8_t user_data_record(uint32_t end_seconds, uint16_t brush_seconds, uint8_t zones)
{
    if (brush_seconds < 30U)
    {
        return USER_PARAM;
    }
    if (user_data_busy())
    {
        return USER_BUSY;
    }
    end_time = end_seconds;
    duration = brush_seconds;
    zone_mask = zones;
    _user_queue(USER_OP_RECORD);
    return USER_PENDING;
}

uint8_t user_data_retime(uint32_t before, uint32_t after)
{
    if (user_data_busy())
    {
        return USER_BUSY;
    }
    rtc_before = before;
    rtc_after = after;
    _user_queue(USER_OP_RETIME);
    return USER_PENDING;
}

uint8_t user_data_result(void)
{
    return result;
}

uint8_t user_data_rewrite_ndef(void)
{
    if (user_data_busy())
    {
        return USER_BUSY;
    }
    _user_queue(USER_OP_REWRITE);
    return USER_PENDING;
}

bool user_data_busy(void)
{
    return operation != USER_OP_NONE || ndef_requested || ndef_blocks != 0U;
}

bool user_data_crc_error(void)
{
    return crc_error;
}

bool user_data_nfc_error(void)
{
    return ndef_failed;
}
