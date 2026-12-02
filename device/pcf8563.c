/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-01                  Trust follows the chip state alone; no confirmation is kept in RAM.
 * 2026-12-02                  A set is marked in the chip from before its first write to the calendar
 *                             until the history has followed, so that a reset in between is seen.
 */
#include "pcf8563.h"
#include "drv_i2c.h"
#include "py32f4xx_hal.h"
#include <string.h>

#define RTC_INVALID_SECONDS UINT32_MAX
#define RTC_UNHEALTHY_CONTROL 0xA8U
#define RTC_CACHE_MS 2000U

/* The mark is kept in the minute alarm register, which follows the calendar and is read with it.
   With its top bit set that alarm takes no part in anything, and the other seven bits only hold what
   was written. The chip keeps them exactly as long as it keeps its time: a reset of the MCU, or a
   dip of the supply that the chip rides out, leaves the mark where it is. Both values are a minute
   in BCD with the alarm off. */
#define RTC_MARK_AT 9U
#define RTC_MARK_SET 0xD5U
#define RTC_MARK_CLEAR 0x80U
#define RTC_UNMARK_TRIES 3U

enum rtc_step
{
    RTC_IDLE,
    RTC_CONFIG_IRQ,
    RTC_CONFIG_CLOCK,
    RTC_READ,
    RTC_UNMARK,
    RTC_SET_MARK,
    RTC_SET_PRECHECK,
    RTC_SET_CONTROL,
    RTC_SET_CALENDAR,
    RTC_SET_READBACK
};

static enum rtc_step step;
static bool config_done;
static bool refresh_due = true;
static bool suspended;
static bool ready;
static bool fault;
static bool set_pending;
static bool set_started;
static bool mark_known;     /* The mark has been read since the reset, before any set of this run. */
static bool mark_left;      /* It was set then, and has yet to be dealt with. */
static bool mark_mine;      /* The set under way takes the mark out again if it ends with the calendar untouched. */
static bool unmark_sent;    /* A write that clears the mark has gone out since it was asked for. */
static uint8_t unmark_left; /* Writes that may still be tried to clear the mark. */
static uint8_t mark;        /* The register as last read. */
static uint8_t result;
static uint8_t calendar_fault;
static uint32_t seconds = RTC_INVALID_SECONDS;
static uint32_t before_set;
static uint32_t sampled_at;
static uint8_t calendar[7];
static uint8_t rtc_readback[8];
static uint8_t tx[8];
static uint8_t rx[10];
static drv_i2c_xfer_t xfer = {.addr = 0x51U, .w = tx, .r = rx};

static uint8_t _pcf8563_bcd(uint8_t value)
{
    if ((value & 0x0FU) > 9U || (value >> 4) > 9U)
    {
        return 0xFFU;
    }
    return (uint8_t)((value >> 4) * 10U + (value & 0x0FU));
}

bool pcf8563_valid_fields(const uint8_t d[7])
{
    uint8_t day = _pcf8563_bcd(d[3]);
    uint8_t month = _pcf8563_bcd(d[5]);

    return _pcf8563_bcd(d[0]) <= 59U && _pcf8563_bcd(d[1]) <= 59U && _pcf8563_bcd(d[2]) <= 23U &&
           day >= 1U && day <= 31U && d[4] <= 6U && month >= 1U && month <= 12U && _pcf8563_bcd(d[6]) <= 99U;
}

static uint8_t _pcf8563_month_days(uint8_t year, uint8_t month)
{
    static const uint8_t lengths[] = {31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U};

    return lengths[month - 1U] + ((month == 2U && (year % 4U) == 0U) ? 1U : 0U);
}

static uint32_t _pcf8563_seconds(const uint8_t d[7])
{
    uint32_t days;
    uint8_t year;
    uint8_t month;
    uint8_t day;
    uint8_t i;

    if (!pcf8563_valid_fields(d))
    {
        return RTC_INVALID_SECONDS;
    }
    year = _pcf8563_bcd(d[6]);
    month = _pcf8563_bcd(d[5]);
    day = _pcf8563_bcd(d[3]);
    if (day > _pcf8563_month_days(year, month))
    {
        return RTC_INVALID_SECONDS;
    }
    days = (uint32_t)year * 365U + ((uint32_t)year + 3U) / 4U + day - 1U;
    for (i = 1U; i < month; i++)
    {
        days += _pcf8563_month_days(year, i);
    }
    return days * 86400U + (uint32_t)_pcf8563_bcd(d[2]) * 3600U + (uint32_t)_pcf8563_bcd(d[1]) * 60U + _pcf8563_bcd(d[0]);
}

static void _pcf8563_sample(bool verify)
{
    uint8_t decoded[7] = {rx[2] & 0x7FU, rx[3] & 0x7FU, rx[4] & 0x3FU, rx[5] & 0x3FU, rx[6] & 7U, rx[7] & 0x1FU, rx[8]};

    mark = rx[RTC_MARK_AT];
    if (!mark_known)
    {
        /* No set of this run has gone out yet, see _pcf8563_next(): a mark here is one the reset
           found in place. */
        mark_known = true;
        mark_left = mark == RTC_MARK_SET;
    }
    seconds = (rx[7] & 0x80U) == 0U ? _pcf8563_seconds(decoded) : RTC_INVALID_SECONDS;
    sampled_at = HAL_GetTick();
    ready = true;
    if ((rx[2] & 0x80U) != 0U)
    {
        calendar_fault = PCF8563_TIME_LOSS;
    }
    else if ((rx[0] & RTC_UNHEALTHY_CONTROL) != 0U)
    {
        calendar_fault = PCF8563_TIME_STOP;
    }
    else
    {
        calendar_fault = seconds == RTC_INVALID_SECONDS ? PCF8563_TIME_INVALID : PCF8563_TIME_OK;
    }
    /* The readback of a set goes to the host, which compares it with what it asked for. */
    if (verify)
    {
        rtc_readback[0] = rx[0];
        memcpy(&rtc_readback[1], &rx[2], 7U);
        result = PCF8563_SET_DONE;
        set_pending = false;
    }
}

/* The set ends with the calendar untouched: it has changed nothing between the calendar and what
   is kept by it. A mark that this set may have put in is taken out again. A mark that was in place
   before stays: whoever is owed it has not asked for it to go. */
static void _pcf8563_refuse(void)
{
    result = PCF8563_SET_REFUSED;
    set_pending = false;
    if (set_started && mark_mine)
    {
        unmark_left = RTC_UNMARK_TRIES;
        unmark_sent = false;
    }
}

static void _pcf8563_complete(bool ok)
{
    fault = !ok;
    if (!ok)
    {
        ready = false;
        seconds = RTC_INVALID_SECONDS;
        if (set_pending && step >= RTC_SET_CONTROL)
        {
            /* What the calendar holds now is not known. */
            result = PCF8563_SET_FAILED;
            set_pending = false;
        }
        else if (set_pending && (step >= RTC_SET_MARK || !mark_known))
        {
            /* The mark could not be written or read back, or the RTC could not be read at all. */
            _pcf8563_refuse();
        }
        step = RTC_IDLE;
        return;
    }
    switch (step)
    {
    case RTC_CONFIG_IRQ:
        step = RTC_CONFIG_CLOCK;
        break;
    case RTC_CONFIG_CLOCK:
        config_done = true;
        step = RTC_READ;
        break;
    case RTC_UNMARK:
        /* The reading that follows tells whether the mark has gone. */
        unmark_sent = true;
        step = RTC_READ;
        break;
    case RTC_SET_MARK:
        step = RTC_SET_PRECHECK;
        break;
    case RTC_SET_PRECHECK:
        _pcf8563_sample(false);
        if (mark != RTC_MARK_SET)
        {
            /* The chip has not kept the mark. Without it a reset during the set would go unseen. */
            _pcf8563_refuse();
            step = RTC_IDLE;
            break;
        }
        before_set = calendar_fault == PCF8563_TIME_OK ? seconds : RTC_INVALID_SECONDS;
        step = RTC_SET_CONTROL;
        break;
    case RTC_SET_CONTROL:
        step = RTC_SET_CALENDAR;
        break;
    case RTC_SET_CALENDAR:
        step = RTC_SET_READBACK;
        break;
    case RTC_SET_READBACK:
    case RTC_READ:
        _pcf8563_sample(step == RTC_SET_READBACK);
        step = RTC_IDLE;
        break;
    default:
        break;
    }
}

static void _pcf8563_prepare(void)
{
    xfer.wlen = 2U;
    xfer.rlen = 0U;
    tx[1] = 0U;
    switch (step)
    {
    case RTC_CONFIG_IRQ:
        tx[0] = 1U;
        break;
    case RTC_CONFIG_CLOCK:
        tx[0] = 0x0DU;
        tx[2] = 0U;
        xfer.wlen = 3U;
        break;
    case RTC_UNMARK:
        tx[0] = RTC_MARK_AT;
        tx[1] = RTC_MARK_CLEAR;
        break;
    case RTC_SET_MARK:
        tx[0] = RTC_MARK_AT;
        tx[1] = RTC_MARK_SET;
        break;
    case RTC_SET_CONTROL:
        tx[0] = 0U;
        break;
    case RTC_SET_CALENDAR:
        tx[0] = 2U;
        memcpy(&tx[1], calendar, sizeof(calendar));
        xfer.wlen = sizeof(tx);
        break;
    default:
        tx[0] = 0U;
        xfer.wlen = 1U;
        xfer.rlen = sizeof(rx);
        break;
    }
}

/* What to do next with nothing under way. */
static enum rtc_step _pcf8563_next(void)
{
    if (set_pending && mark_known)
    {
        refresh_due = false;
        return RTC_SET_MARK;
    }
    if (unmark_left != 0U)
    {
        if (!unmark_sent || mark != RTC_MARK_CLEAR)
        {
            return RTC_UNMARK;
        }
        unmark_left = 0U;
    }
    if (refresh_due || set_pending)
    {
        /* A set waits for the first reading since the reset: only that reading can tell a mark the
           reset found in place from the mark of this set. */
        refresh_due = false;
        return config_done ? RTC_READ : RTC_CONFIG_IRQ;
    }
    return RTC_IDLE;
}

void pcf8563_task(void)
{
    uint8_t state = xfer.state;

    if (state == DRV_I2C_BUSY)
    {
        return;
    }
    if (state != DRV_I2C_IDLE)
    {
        xfer.state = DRV_I2C_IDLE;
        _pcf8563_complete(state == DRV_I2C_OK);
    }
    if (suspended && !set_pending)
    {
        if (step != RTC_IDLE)
        {
            step = RTC_IDLE;
        }
        return;
    }
    if (step == RTC_IDLE)
    {
        step = _pcf8563_next();
        if (step == RTC_IDLE)
        {
            return;
        }
    }
    _pcf8563_prepare();
    if (drv_i2c_start(DRV_I2C_BUS1, &xfer, false))
    {
        if (step == RTC_SET_MARK)
        {
            /* The set marks anew. A clearing still owed for an earlier set would only undo that; it
               is made up for if this set is refused. */
            set_started = true;
            mark_mine = mark != RTC_MARK_SET || unmark_left != 0U;
            unmark_left = 0U;
        }
        else if (step == RTC_UNMARK && unmark_left != 0U)
        {
            unmark_left--;
        }
    }
}

void pcf8563_refresh(void)
{
    refresh_due = true;
}

void pcf8563_suspend(void)
{
    suspended = true;
}

void pcf8563_resume(void)
{
    suspended = false;
    ready = false;
    seconds = RTC_INVALID_SECONDS;
    pcf8563_refresh();
}

bool pcf8563_ready(void)
{
    return ready && (uint32_t)(HAL_GetTick() - sampled_at) <= RTC_CACHE_MS;
}

bool pcf8563_failed(void)
{
    return fault;
}

/* The chip holds this state itself: its voltage-low flag is set when it has lost power and is cleared only
   by writing the seconds register, which only a set does. Nothing is kept in RAM, so an MCU reset does not
   take the trust away. */
bool pcf8563_trusted(void)
{
    return pcf8563_ready() && calendar_fault == PCF8563_TIME_OK;
}

uint32_t pcf8563_seconds(void)
{
    return pcf8563_ready() ? seconds : RTC_INVALID_SECONDS;
}

uint8_t pcf8563_calendar_fault(void)
{
    return calendar_fault;
}

bool pcf8563_set(const uint8_t d[7])
{
    if (set_pending || !pcf8563_valid_fields(d))
    {
        return false;
    }
    memcpy(calendar, d, sizeof(calendar));
    result = PCF8563_SET_PENDING;
    before_set = RTC_INVALID_SECONDS;
    set_started = false;
    set_pending = true;
    return true;
}

bool pcf8563_cancel_set(void)
{
    if (!set_pending || set_started)
    {
        return false;
    }
    set_pending = false;
    if (step == RTC_SET_MARK)
    {
        step = RTC_IDLE;
    }
    refresh_due = true;
    return true;
}

uint32_t pcf8563_before_set(void)
{
    return before_set;
}

uint8_t pcf8563_set_result(uint8_t readback[8])
{
    if (result == PCF8563_SET_DONE)
    {
        memcpy(readback, rtc_readback, sizeof(rtc_readback));
    }
    return result;
}

uint8_t pcf8563_left_mark(void)
{
    if (!mark_known)
    {
        return PCF8563_MARK_UNREAD;
    }
    return mark_left ? PCF8563_MARK_LEFT : PCF8563_MARK_NONE;
}

void pcf8563_unmark(void)
{
    mark_left = false;
    if (!set_pending || !set_started)
    {
        unmark_left = RTC_UNMARK_TRIES;
        unmark_sent = false;
    }
    else
    {
        /* A set has put its mark in and is not over: the mark is that set's own now, to go when
           its history has followed or when it is refused. */
        mark_mine = true;
    }
}
