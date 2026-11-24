/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "m68.h"
#include "drv_i2c.h"
#include "sensor_power.h"
#include "py32f4xx_hal.h"

/* An extra tick keeps the wall-time interval at or above 25 ms. */
#define M68_INTERVAL_MS 26U
#define M68_FRESH_MS 100U
#define M68_REG_CAL 0x5AU
#define M68_REG_E1 0xE1U
#define M68_REG_E2 0xE2U

static bool enabled;
static bool check;
static bool discard;
static bool calibrated;
static bool ready;
static bool fault;
static bool fresh;
static bool bad_state;
static bool calibrating;
static bool cal_started;
static bool cal_request;
static bool pressure_due;
static bool sent;
static uint8_t cal_result;
static uint32_t last_cmd;
static uint32_t last_pressure;
static uint8_t e1[2] = {0xFFU, 0xFFU};
static uint8_t e2[2];
static uint8_t reg[2];
static uint8_t data[2];
static drv_i2c_xfer_t xfer = {.addr = 0x72U, .w = reg, .r = data};

static void _m68_complete(bool ok, uint32_t now)
{
    fault = !ok;
    ready = ok;
    if (reg[0] == M68_REG_CAL)
    {
        cal_result = ok ? 1U : 2U;
        calibrating = calibrating && ok;
    }
    else if (reg[0] == M68_REG_E1)
    {
        if (ok)
        {
            e1[0] = data[0];
            e1[1] = data[1];
            cal_started |= e1[0] == 1U || e1[0] == 2U;
            if (e1[1] == 0x50U || (e1[0] == 0U && (cal_started || e1[1] == 0xA2U)))
            {
                calibrating = false;
            }
            calibrated = !calibrating && e1[0] == 0U && e1[1] == 0xA2U;
        }
        else
        {
            calibrated = false;
            calibrating = false;
        }
    }
    else
    {
        fresh = ok;
        if (ok)
        {
            e2[0] = data[0];
            e2[1] = data[1];
            bad_state = e2[0] != 0U || (e2[1] != 0U && e2[1] != 0x32U && e2[1] != 0x96U && e2[1] != 0x1EU);
            last_pressure = now;
        }
        else
        {
            bad_state = false;
        }
    }
}

static bool _m68_send(uint8_t address, uint32_t now)
{
    reg[0] = address;
    reg[1] = 1U;
    xfer.wlen = address == M68_REG_CAL ? 2U : 1U;
    xfer.rlen = address == M68_REG_CAL ? 0U : 2U;
    if (!drv_i2c_start(DRV_I2C_BUS2, &xfer, false))
    {
        return false;
    }
    sent = true;
    last_cmd = now;
    return true;
}

void m68_enable(bool on)
{
    if (enabled == on)
    {
        return;
    }
    discard = xfer.state != DRV_I2C_IDLE;
    enabled = on;
    check = on;
    ready = false;
    fault = false;
    fresh = false;
    calibrated = false;
    bad_state = false;
    calibrating = false;
    cal_request = false;
    pressure_due = false;
    e1[0] = 0xFFU;
    e1[1] = 0xFFU;
    e2[0] = 0U;
    e2[1] = 0U;
    sensor_power_request(SENSOR_POWER_PRESS, on);
}

void m68_task(void)
{
    uint32_t now = HAL_GetTick();
    uint8_t state = xfer.state;

    if (state == DRV_I2C_BUSY)
    {
        return;
    }
    if (state != DRV_I2C_IDLE)
    {
        xfer.state = DRV_I2C_IDLE;
        if (!discard && enabled && sensor_power_ready() && (!cal_request || reg[0] == M68_REG_CAL))
        {
            _m68_complete(state == DRV_I2C_OK, now);
        }
        discard = false;
    }
    if (!enabled || !sensor_power_ready() || (sent && (uint32_t)(now - last_cmd) < M68_INTERVAL_MS))
    {
        return;
    }
    if (cal_request)
    {
        if (_m68_send(M68_REG_CAL, now))
        {
            cal_request = false;
            check = false;
        }
    }
    else if (check || calibrating || (fault && !calibrated && pressure_due))
    {
        if (_m68_send(M68_REG_E1, now))
        {
            check = false;
            pressure_due = false;
        }
    }
    else if (calibrated && pressure_due && _m68_send(M68_REG_E2, now))
    {
        pressure_due = false;
    }
}

void m68_task_50ms(void)
{
    pressure_due = enabled;
}

bool m68_cal_start(void)
{
    if (!enabled || cal_request || calibrating || (xfer.state != DRV_I2C_IDLE && reg[0] == M68_REG_CAL))
    {
        return false;
    }
    cal_result = 0U;
    cal_request = true;
    calibrating = true;
    cal_started = false;
    calibrated = false;
    fresh = false;
    bad_state = false;
    return true;
}

void m68_cal_stop(void)
{
    calibrating = false;
    if (cal_request)
    {
        cal_result = 2U;
        cal_request = false;
    }
}

uint8_t m68_cal_start_result(void)
{
    return cal_result;
}

bool m68_cal_active(void)
{
    return calibrating;
}

bool m68_ready(void)
{
    return ready;
}

bool m68_no_ack(void)
{
    return fault;
}

bool m68_uncalibrated(void)
{
    return ready && !calibrated && !calibrating && e1[1] != 0xFFU;
}

bool m68_bad_state(void)
{
    return bad_state;
}

bool m68_pressure(uint8_t out[2])
{
    out[0] = e2[0];
    out[1] = e2[1];
    return fresh && calibrated && (uint32_t)(HAL_GetTick() - last_pressure) <= M68_FRESH_MS;
}

void m68_cal_status(uint8_t out[2])
{
    out[0] = e1[0];
    out[1] = e1[1];
}
