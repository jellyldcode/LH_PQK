/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "sensor_power.h"
#include "drv_gpio.h"
#include "drv_i2c.h"
#include "py32f4xx_hal.h"

/* Provisional settling time for both rails and the I2C2 pull-ups. */
#define SENSOR_POWER_SETTLE_MS 50U

static uint8_t users;
static uint32_t enabled_at;
static bool powered;
static bool ready;

void sensor_power_request(uint8_t user, bool on)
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

void sensor_power_task(void)
{
    if (users == 0U)
    {
        if (powered && (!ready || drv_i2c_idle(DRV_I2C_BUS2)))
        {
            if (ready)
            {
                drv_gpio_nfc_detect(false);
                drv_i2c_close(DRV_I2C_BUS2);
            }
            drv_gpio_sensor_power(false);
            ready = false;
            powered = false;
        }
    }
    else if (!powered)
    {
        drv_gpio_sensor_power(true);
        enabled_at = HAL_GetTick();
        powered = true;
    }
    else if (!ready && (uint32_t)(HAL_GetTick() - enabled_at) >= SENSOR_POWER_SETTLE_MS)
    {
        drv_i2c_open(DRV_I2C_BUS2);
        drv_gpio_nfc_detect(true);
        ready = true;
    }
}

bool sensor_power_ready(void)
{
    return users != 0U && ready;
}

bool sensor_power_off(void)
{
    return !powered && users == 0U;
}
