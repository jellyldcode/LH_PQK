/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Sequence SH5001 power-down and RTC wake setup.
 */
#include "pqk_devices.h"
#include "pqk_board.h"
#include "pqk_error_events.h"
#include "pqk_defs.h"

typedef struct
{
    uint8_t reg;
    uint8_t value;
} register_write_t;

static const register_write_t imu_o1[] =
{
    {0x40U, 0x00U}, {0x41U, 0x00U}, {0x30U, 0x08U}, {0x20U, 0xA1U},
    {0x2BU, 0x01U}, {0xBDU, 0x0EU}, {0xD9U, 0x98U}, {0xD1U, 0x6BU},
    {0xD4U, 0xF1U}, {0xD5U, 0xFEU}, {0xD6U, 0xFFU}, {0xD7U, 0xFCU},
    {0xD8U, 0xE2U}, {0x40U, 0x00U}, {0x41U, 0x00U}, {0x42U, 0x05U}
};
static const register_write_t imu_o2[] =
{
    {0x40U, 0x00U}, {0x41U, 0x00U}, {0x20U, 0xA5U}, {0x30U, 0x08U},
    {0x2BU, 0x01U}, {0xBDU, 0x0EU}, {0xD1U, 0x6BU}, {0xD4U, 0xF1U},
    {0xD5U, 0xFEU}, {0xD6U, 0xFFU}, {0xD7U, 0xFCU}, {0xD8U, 0xE2U},
    {0xD9U, 0x98U}, {0x69U, 0x0CU}, {0x74U, 0x0CU}, {0x80U, 0x0CU},
    {0x40U, 0x00U}, {0x41U, 0x00U}, {0x42U, 0x05U}
};
static const uint8_t month_days[] = {31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U};

typedef enum
{
    DEVICE_IMU_WAIT = 0U,
    DEVICE_IMU_ID = 1U,
    DEVICE_IMU_REVISION = 2U,
    DEVICE_IMU_OSCILLATOR = 3U,
    DEVICE_IMU_POWERDOWN = 4U,
    DEVICE_IMU_ROUTE_READ = 5U,
    DEVICE_IMU_ROUTE_WRITE = 6U,
    DEVICE_IMU_VERIFY = 7U,
    DEVICE_IMU_RESET_GATE = 8U,
    DEVICE_IMU_RESET = 9U,
    DEVICE_RTC_CONTROL = 10U,
    DEVICE_RTC_CALENDAR = 11U,
    DEVICE_RTC_CALENDAR_VERIFY = 12U,
    DEVICE_RTC_FLAGS_CLEAR = 13U,
    DEVICE_RTC_ALARM = 14U,
    DEVICE_RTC_AUX_DISABLE = 15U,
    DEVICE_RTC_ENABLE = 16U,
    DEVICE_RTC_CONTROL_VERIFY = 17U,
    DEVICE_RTC_SECONDS_VERIFY = 18U,
    DEVICE_RTC_QUIESCE = 19U,
    DEVICE_RTC_SOURCES = 21U,
    DEVICE_RTC_INT_RELEASE = 20U
} device_phase_t;

static pqk_devices_status_t status;
static pqk_i2c_diagnostics_t diagnostics;
static device_phase_t phase;
static uint8_t index;
static uint8_t imu_address;
static uint8_t imu_revision;
static uint8_t value;
static uint8_t ctrl[2];
static uint8_t raw_calendar[7];
static uint8_t next_day;
static uint8_t confirmed;
static uint8_t calendar_retries;
static uint8_t configuration_retries;
static uint8_t transfer_active;
static uint8_t attempts;
static uint8_t completed_attempts;
static uint8_t completed_timeout;
static uint8_t retry_wait;
static uint8_t rtc_flags;
static uint8_t rtc_source_rounds;
static uint8_t rtc_int_checks;
static uint8_t calendar_reason_seen = 0xFFU;
static uint32_t retry_tick;
static uint32_t operation_tick;
static uint32_t wait_tick;
static uint32_t wait_duration;
static device_phase_t wait_next_phase;

static pqk_io_result_t _devices_transfer(uint8_t address, uint8_t reg, uint8_t *data, uint8_t read)
{
    pqk_io_result_t result;
    if (retry_wait != 0U)
    {
        if (pqk_time_elapsed(retry_tick, 2U) == 0U)
        {
            return PQK_IO_PENDING;
        }
        retry_wait = 0U;
    }
    if (transfer_active == 0U)
    {
        if (attempts == 0U)
        {
            diagnostics.transaction++;
            diagnostics.result = 0U;
            diagnostics.address = address;
            diagnostics.reg = reg;
            diagnostics.read = read;
            diagnostics.device_phase = (uint8_t)phase;
        }
        attempts++;
        diagnostics.attempts = attempts;
        pqk_i2c_start(address, reg, *data, read);
        transfer_active = 1U;
    }
    result = pqk_i2c_poll(data);
    if (result == PQK_IO_ERROR)
    {
        uint32_t cause = pqk_i2c_cause();
        diagnostics.last.bus = *pqk_i2c_failure();
        diagnostics.last.transaction = diagnostics.transaction;
        diagnostics.last.attempt = attempts;
        diagnostics.last.device_phase = (uint8_t)phase;
        diagnostics.last.result = 0U;
        diagnostics.last.final_attempts = 0U;
        diagnostics.last_valid = 1U;
        if (diagnostics.first_valid == 0U)
        {
            diagnostics.first = diagnostics.last;
            diagnostics.first_valid = 1U;
        }
        pqk_error_record(PQK_ERROR_I2C, cause, attempts, (cause >> 31) != 0U);
        if (attempts < PQK_MAX_ATTEMPTS)
        {
            pqk_i2c_open();
            transfer_active = 0U;
            retry_wait = 1U;
            retry_tick = pqk_time_now();
            return PQK_IO_PENDING;
        }
    }
    if (result != PQK_IO_PENDING)
    {
        completed_attempts = attempts;
        completed_timeout = result == PQK_IO_ERROR && (pqk_i2c_cause() >> 31) != 0U;
        diagnostics.completed_tick = pqk_time_now();
        diagnostics.result = result == PQK_IO_DONE ? 1U : 2U;
        if (diagnostics.first_valid != 0U && diagnostics.first.result == 0U && diagnostics.first.transaction == diagnostics.transaction)
        {
            diagnostics.first.result = diagnostics.result;
            diagnostics.first.final_attempts = attempts;
        }
        if (diagnostics.last_valid != 0U && diagnostics.last.result == 0U && diagnostics.last.transaction == diagnostics.transaction)
        {
            diagnostics.last.result = diagnostics.result;
            diagnostics.last.final_attempts = attempts;
        }
        transfer_active = 0U;
        attempts = 0U;
    }
    return result;
}

static uint8_t _devices_bcd(uint8_t raw, uint8_t limit, uint8_t *decoded)
{
    uint8_t low = raw & 0x0FU;
    uint8_t high = raw >> 4;
    *decoded = high * 10U + low;
    return low <= 9U && high <= 9U && *decoded <= limit;
}

static uint8_t _devices_calendar(void)
{
    uint8_t second;
    uint8_t minute;
    uint8_t hour;
    uint8_t day;
    uint8_t month;
    uint8_t year;
    uint8_t days;
    /* The S1 year convention is 2000-2099 with the century bit clear. */
    if ((raw_calendar[5] & 0x80U) != 0U || raw_calendar[4] > 6U ||
        _devices_bcd(raw_calendar[0] & 0x7FU, 59U, &second) == 0U ||
        _devices_bcd(raw_calendar[1] & 0x7FU, 59U, &minute) == 0U ||
        _devices_bcd(raw_calendar[2] & 0x3FU, 23U, &hour) == 0U ||
        _devices_bcd(raw_calendar[3] & 0x3FU, 31U, &day) == 0U ||
        _devices_bcd(raw_calendar[5] & 0x1FU, 12U, &month) == 0U ||
        _devices_bcd(raw_calendar[6], 99U, &year) == 0U || month == 0U || day == 0U)
    {
        return 0U;
    }
    days = month_days[month - 1U];
    if (month == 2U && year % 4U == 0U)
    {
        days++;
    }
    if (day > days)
    {
        return 0U;
    }
    next_day = day == days ? 1U : day + 1U;
    next_day = (next_day / 10U) * 16U + next_day % 10U;
    if ((rtc_flags & 0x08U) != 0U && confirmed != 0U &&
        (ctrl[0] & 0xA8U) == 0U && (raw_calendar[0] & 0x80U) == 0U)
    {
        status.pending_date = (2000UL + year) * 10000UL + (uint32_t)month * 100UL + day;
    }
    return 1U;
}

static void _devices_rtc_sources(uint8_t source)
{
    uint8_t flags = source & 0x0CU;
    status.alarm_count += (flags & 0x08U & (uint8_t)~rtc_flags) != 0U;
    status.timer_count += (flags & 0x04U & (uint8_t)~rtc_flags) != 0U;
    rtc_flags |= flags;
}

static void _devices_calendar_state(void)
{
    uint8_t format_valid = _devices_calendar();
    uint8_t reason = 0U;
    reason |= (raw_calendar[0] & 0x80U) != 0U ? PQK_RTC_REASON_VL : 0U;
    reason |= (ctrl[0] & 0x20U) != 0U ? PQK_RTC_REASON_STOP : 0U;
    reason |= (ctrl[0] & 0x88U) != 0U ? PQK_RTC_REASON_CONTROL : 0U;
    reason |= format_valid == 0U ? PQK_RTC_REASON_FORMAT : 0U;
    status.calendar_valid = reason == 0U;
    if (status.calendar_valid == 0U)
    {
        confirmed = 0U;
        status.calendar_confirmed = 0U;
    }
    reason |= confirmed == 0U ? PQK_RTC_REASON_UNCONFIRMED : 0U;
    diagnostics.calendar_reason = reason;
    if (reason != 0U)
    {
        /* Keep the legacy summary parameter and wrapping counters intact. */
        pqk_error_record(PQK_ERROR_RTC_TIME, ((uint32_t)ctrl[0] << 16) | ((uint32_t)raw_calendar[0] << 8) | confirmed, 1U, 0U);
    }
    if (calendar_reason_seen != reason)
    {
        if (reason != 0U || calendar_reason_seen != 0xFFU)
        {
            pqk_error_events_post(pqk_time_now(), PQK_ERR_RTC_CALENDAR_STATE, reason);
        }
        calendar_reason_seen = reason;
    }
}

static void _devices_finish(uint8_t fault)
{
    status.degraded |= fault;
    status.busy = 0U;
    pqk_i2c_close();
}

static void _devices_rtc_fail(uint32_t cause, uint8_t actual_attempts, uint8_t timeout)
{
    pqk_board_rtc_irq(0U);
    status.rtc_armed = 0U;
    status.rtc_available = 0U;
    pqk_error_record(PQK_ERROR_RTC, cause, actual_attempts, timeout);
    _devices_finish(1U);
}

/**
 * @brief    Start one bounded preparation cycle in foreground context.
 *
 * @param    cold requests initial IMU identification and power-down.
 * @param    calendar_confirmed is an explicit external confirmation of RTC time.
 */
void pqk_devices_start(uint8_t cold, uint8_t calendar_confirmed)
{
    status.busy = 1U;
    status.generation++;
    status.rtc_armed = 0U;
    status.rtc_available = 0U;
    status.calendar_valid = 0U;
    if (cold != 0U)
    {
        status.imu_powerdown_configured = 0U;
    }
    confirmed = calendar_confirmed != 0U;
    status.calendar_confirmed = confirmed;
    status.degraded = status.imu_powerdown_configured == 0U && cold == 0U;
    transfer_active = 0U;
    attempts = 0U;
    retry_wait = 0U;
    index = 0U;
    calendar_retries = 0U;
    configuration_retries = 0U;
    rtc_flags = 0U;
    rtc_source_rounds = 0U;
    rtc_int_checks = 0U;
    phase = cold != 0U ? DEVICE_IMU_WAIT : DEVICE_RTC_CONTROL;
    imu_address = 0x37U;
    operation_tick = pqk_time_now();
    wait_tick = operation_tick;
    wait_duration = 100U;
    wait_next_phase = DEVICE_IMU_ID;
    pqk_board_rtc_irq(0U);
    pqk_i2c_open();
}

/**
 * @brief    Advance the device sequence without delaying the main loop.
 */
void pqk_devices_poll(void)
{
    pqk_io_result_t result;
    const register_write_t *sequence;
    uint8_t count;
    uint8_t reg;
    uint8_t read = 0U;
    uint8_t address = phase < DEVICE_RTC_CONTROL ? imu_address : 0x51U;
    if (status.busy == 0U)
    {
        return;
    }
    if (pqk_time_elapsed(operation_tick, 2000U) != 0U)
    {
        if (transfer_active != 0U || retry_wait != 0U)
        {
            diagnostics.result = 3U;
            diagnostics.completed_tick = pqk_time_now();
            if (diagnostics.first_valid != 0U && diagnostics.first.result == 0U && diagnostics.first.transaction == diagnostics.transaction)
            {
                diagnostics.first.result = 3U;
                diagnostics.first.final_attempts = attempts;
            }
            if (diagnostics.last_valid != 0U && diagnostics.last.result == 0U && diagnostics.last.transaction == diagnostics.transaction)
            {
                diagnostics.last.result = 3U;
                diagnostics.last.final_attempts = attempts;
            }
        }
        _devices_rtc_fail(0x80000000UL | phase, attempts, 1U);
        return;
    }
    if (phase == DEVICE_IMU_WAIT)
    {
        if (pqk_time_elapsed(wait_tick, wait_duration) != 0U)
        {
            phase = wait_next_phase;
        }
        return;
    }
    if (phase == DEVICE_RTC_INT_RELEASE)
    {
        if (pqk_time_elapsed(wait_tick, 2U) == 0U)
        {
            return;
        }
        rtc_int_checks++;
        if (pqk_board_rtc_low() != 0U)
        {
            if (rtc_int_checks < PQK_MAX_ATTEMPTS)
            {
                phase = DEVICE_RTC_QUIESCE;
                return;
            }
            pqk_error_record(PQK_ERROR_RTC_INT, GPIOB->IDR, rtc_int_checks, 0U);
            _devices_rtc_fail(0x100U, rtc_int_checks, 0U);
            return;
        }
        status.rtc_available = 1U;
        status.rtc_armed = status.calendar_valid != 0U && confirmed != 0U;
        /* Masked edges are preserved and will be consumed after enabling. */
        pqk_board_rtc_irq(status.rtc_armed);
        _devices_finish(status.rtc_armed == 0U);
        return;
    }
    switch (phase)
    {
    case DEVICE_IMU_ID:
        reg = 0x1FU;
        read = 1U;
        break;
    case DEVICE_IMU_RESET_GATE:
        reg = 0x2BU;
        value = 0x01U;
        break;
    case DEVICE_IMU_RESET:
        reg = 0x00U;
        value = 0x73U;
        break;
    case DEVICE_IMU_REVISION:
        reg = 0xDAU;
        read = 1U;
        break;
    case DEVICE_IMU_OSCILLATOR:
        reg = 0xDAU;
        break;
    case DEVICE_IMU_POWERDOWN:
        sequence = imu_revision == 1U ? imu_o1 : imu_o2;
        reg = sequence[index].reg;
        value = sequence[index].value;
        break;
    case DEVICE_IMU_ROUTE_READ:
        reg = 0x67U;
        read = 1U;
        break;
    case DEVICE_IMU_ROUTE_WRITE:
        reg = 0x67U;
        break;
    case DEVICE_IMU_VERIFY:
        reg = index == 0U ? 0x40U : 0x41U;
        read = 1U;
        break;
    case DEVICE_RTC_CONTROL:
        reg = index;
        read = 1U;
        break;
    case DEVICE_RTC_CALENDAR:
        reg = 0x02U + index;
        read = 1U;
        break;
    case DEVICE_RTC_CALENDAR_VERIFY:
        reg = 0x02U;
        read = 1U;
        break;
    case DEVICE_RTC_QUIESCE:
        reg = 0x01U;
        /* Confirmed AND-clear parts preserve both flags while disabling IRQs. */
        value = 0x0CU;
        break;
    case DEVICE_RTC_SOURCES:
        reg = 0x01U;
        read = 1U;
        break;
    case DEVICE_RTC_FLAGS_CLEAR:
        reg = 0x01U;
        /* Write one to unobserved flags so a newly arriving flag survives. */
        value = 0x0CU & (uint8_t)~rtc_flags;
        break;
    case DEVICE_RTC_ALARM:
        reg = 0x09U + index;
        value = index < 2U ? 0U : (index == 2U ? next_day : 0x80U);
        if (status.calendar_valid == 0U || confirmed == 0U)
        {
            value = 0x80U;
        }
        break;
    case DEVICE_RTC_AUX_DISABLE:
        reg = index == 0U ? 0x0DU : 0x0EU;
        value = index == 0U ? 0U : 0x03U;
        break;
    case DEVICE_RTC_ENABLE:
        reg = 0x01U;
        value = 0x0CU | ((status.calendar_valid != 0U && confirmed != 0U) ? 0x02U : 0U);
        break;
    case DEVICE_RTC_CONTROL_VERIFY:
        reg = 0x01U;
        read = 1U;
        break;
    case DEVICE_RTC_SECONDS_VERIFY:
        reg = 0x02U;
        read = 1U;
        break;
    default:
        _devices_rtc_fail(phase, 0U, 0U);
        return;
    }
    if (phase >= DEVICE_RTC_CONTROL && read == 0U && PQK_RTC_FLAGS_POLICY == PQK_RTC_FLAGS_UNCONFIRMED)
    {
        _devices_rtc_fail(0x600U, 1U, 0U);
        return;
    }
    result = _devices_transfer(address, reg, &value, read);
    if (result == PQK_IO_PENDING)
    {
        return;
    }
    if (result == PQK_IO_ERROR)
    {
        if (phase == DEVICE_IMU_ID && imu_address == 0x37U)
        {
            imu_address = 0x36U;
            pqk_i2c_open();
            wait_tick = pqk_time_now();
            phase = DEVICE_IMU_WAIT;
            wait_duration = 20U;
            wait_next_phase = DEVICE_IMU_ID;
            return;
        }
        if (phase < DEVICE_RTC_CONTROL)
        {
            status.imu_powerdown_configured = 0U;
            status.degraded = 1U;
            pqk_error_record(PQK_ERROR_IMU, ((uint32_t)phase << 24) | pqk_i2c_cause(), completed_attempts, completed_timeout);
            pqk_i2c_open();
            phase = DEVICE_RTC_CONTROL;
            index = 0U;
            return;
        }
        _devices_rtc_fail(((uint32_t)phase << 24) | pqk_i2c_cause(), completed_attempts, completed_timeout);
        return;
    }
    switch (phase)
    {
    case DEVICE_IMU_ID:
        if (value != 0xA1U && value != 0xA2U)
        {
            if (imu_address == 0x37U)
            {
                imu_address = 0x36U;
                phase = DEVICE_IMU_WAIT;
                wait_duration = 20U;
                wait_next_phase = DEVICE_IMU_ID;
                wait_tick = pqk_time_now();
            }
            else
            {
                pqk_error_record(PQK_ERROR_IMU, value, 1U, 0U);
                status.degraded = 1U;
                phase = DEVICE_RTC_CONTROL;
            }
        }
        else
        {
            diagnostics.selected_imu_address = imu_address;
            phase = DEVICE_IMU_RESET_GATE;
        }
        break;
    case DEVICE_IMU_RESET_GATE:
        phase = DEVICE_IMU_RESET;
        break;
    case DEVICE_IMU_RESET:
        /* Reset the writable oscillator bits before classifying O1 versus O2. */
        phase = DEVICE_IMU_WAIT;
        wait_duration = 100U;
        wait_next_phase = DEVICE_IMU_REVISION;
        wait_tick = pqk_time_now();
        break;
    case DEVICE_IMU_REVISION:
        imu_revision = (value & 0x07U) == 0x07U ? 2U : 1U;
        value |= 0x07U;
        phase = imu_revision == 1U ? DEVICE_IMU_OSCILLATOR : DEVICE_IMU_POWERDOWN;
        break;
    case DEVICE_IMU_OSCILLATOR:
        phase = DEVICE_IMU_POWERDOWN;
        break;
    case DEVICE_IMU_POWERDOWN:
        count = imu_revision == 1U ? sizeof(imu_o1) / sizeof(imu_o1[0]) : sizeof(imu_o2) / sizeof(imu_o2[0]);
        index++;
        if (index >= count)
        {
            phase = DEVICE_IMU_ROUTE_READ;
        }
        break;
    case DEVICE_IMU_ROUTE_READ:
        value &= 0xF9U;
        phase = DEVICE_IMU_ROUTE_WRITE;
        break;
    case DEVICE_IMU_ROUTE_WRITE:
        phase = DEVICE_IMU_VERIFY;
        index = 0U;
        break;
    case DEVICE_IMU_VERIFY:
        if (value != 0U)
        {
            pqk_error_record(PQK_ERROR_IMU, ((uint32_t)reg << 8) | value, 1U, 0U);
            status.degraded = 1U;
            phase = DEVICE_RTC_CONTROL;
            index = 0U;
        }
        else if (++index >= 2U)
        {
            status.imu_powerdown_configured = 1U;
            phase = DEVICE_RTC_CONTROL;
            index = 0U;
        }
        break;
    case DEVICE_RTC_CONTROL:
        ctrl[index++] = value;
        if (index >= 2U)
        {
            _devices_rtc_sources(ctrl[1]);
            index = 0U;
            /* Unknown populated parts are read only until semantics are confirmed. */
            phase = PQK_RTC_FLAGS_POLICY == PQK_RTC_FLAGS_AND_CLEAR ? DEVICE_RTC_QUIESCE : DEVICE_RTC_CALENDAR;
        }
        break;
    case DEVICE_RTC_CALENDAR:
        raw_calendar[index++] = value;
        if (index >= 7U)
        {
            index = 0U;
            phase = DEVICE_RTC_CALENDAR_VERIFY;
        }
        break;
    case DEVICE_RTC_CALENDAR_VERIFY:
        if (value != raw_calendar[0])
        {
            if (++calendar_retries >= PQK_MAX_ATTEMPTS)
            {
                _devices_rtc_fail(0x200U, calendar_retries, 0U);
                return;
            }
            phase = DEVICE_RTC_CALENDAR;
            index = 0U;
            break;
        }
        _devices_calendar_state();
        if (PQK_RTC_FLAGS_POLICY == PQK_RTC_FLAGS_UNCONFIRMED)
        {
            _devices_rtc_fail(0x600U, 1U, 0U);
            return;
        }
        phase = DEVICE_RTC_FLAGS_CLEAR;
        break;
    case DEVICE_RTC_QUIESCE:
        phase = DEVICE_RTC_SOURCES;
        break;
    case DEVICE_RTC_SOURCES:
        _devices_rtc_sources(value);
        phase = DEVICE_RTC_CALENDAR;
        index = 0U;
        break;
    case DEVICE_RTC_FLAGS_CLEAR:
        /* Consumed facts remain in counters and pending_date before clearing. */
        rtc_flags = 0U;
        phase = DEVICE_RTC_ALARM;
        index = 0U;
        break;
    case DEVICE_RTC_ALARM:
        if (++index >= 4U)
        {
            phase = DEVICE_RTC_AUX_DISABLE;
            index = 0U;
        }
        break;
    case DEVICE_RTC_AUX_DISABLE:
        if (++index >= 2U)
        {
            phase = DEVICE_RTC_ENABLE;
            index = 0U;
        }
        break;
    case DEVICE_RTC_ENABLE:
        phase = DEVICE_RTC_CONTROL_VERIFY;
        break;
    case DEVICE_RTC_CONTROL_VERIFY:
        if ((value & 0x03U) != ((status.calendar_valid != 0U && confirmed != 0U) ? 0x02U : 0U))
        {
            _devices_rtc_sources(value);
            _devices_rtc_fail(0x300U | value, 1U, 0U);
            return;
        }
        if ((value & 0x0CU) != 0U)
        {
            /* Drain newly observed sources in this cycle without synthetic wakes. */
            if (++rtc_source_rounds < PQK_MAX_ATTEMPTS)
            {
                phase = DEVICE_RTC_QUIESCE;
                return;
            }
            /* Leave the undrained flag latched; do not date it from stale cache. */
            _devices_rtc_sources(value);
            _devices_rtc_fail(0x700U | value, rtc_source_rounds, 0U);
            return;
        }
        phase = DEVICE_RTC_SECONDS_VERIFY;
        break;
    case DEVICE_RTC_SECONDS_VERIFY:
        if (status.calendar_valid != 0U && confirmed != 0U && value != raw_calendar[0])
        {
            if (++configuration_retries >= PQK_MAX_ATTEMPTS)
            {
                _devices_rtc_fail(0x400U, configuration_retries, 0U);
                return;
            }
            phase = DEVICE_RTC_QUIESCE;
            index = 0U;
            break;
        }
        phase = DEVICE_RTC_INT_RELEASE;
        wait_tick = pqk_time_now();
        break;
    default:
        break;
    }
}

/**
 * @brief    Read device state from the sole foreground owner.
 *
 * @return   A read only status pointer valid until the next poll.
 */
const pqk_devices_status_t *pqk_devices_status(void)
{
    return &status;
}

/**
 * @brief    Read retained I2C failures and the latest transaction outcome.
 *
 * @return   The foreground-owned diagnostic context.
 */
const pqk_i2c_diagnostics_t *pqk_devices_i2c_diagnostics(void)
{
    return &diagnostics;
}

#ifdef PQK_TEST
/**
 * @brief    Reset retained state only in the native test fixture.
 */
void pqk_devices_test_reset(void)
{
    status = (pqk_devices_status_t){0};
    diagnostics = (pqk_i2c_diagnostics_t){0};
    calendar_reason_seen = 0xFFU;
}
#endif
