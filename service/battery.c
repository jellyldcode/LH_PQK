/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "battery.h"
#include "drv_power.h"

#define BATTERY_REVERSE_HYSTERESIS 3U

static const uint16_t upper_mv[] = {3200U, 3500U, 3600U, 3700U, 3800U, 3900U, 4000U, 4100U, 4150U};
static uint8_t level;
static uint16_t idle_mv;
static uint32_t idle_seconds;
static bool charge_full;

static uint8_t _battery_classify(uint16_t millivolts)
{
    uint8_t candidate;

    /* The last threshold is reserved for future timed full detection. */
    for (candidate = 0U; candidate <= BATTERY_LEVEL_6; candidate++)
    {
        if (millivolts <= upper_mv[candidate])
        {
            return candidate;
        }
    }
    return BATTERY_LEVEL_6;
}

void battery_init(void)
{
    if (!drv_power_battery_load(&level, &idle_mv, &idle_seconds) || level > BATTERY_LEVEL_FULL)
    {
        level = BATTERY_LEVEL_INVALID;
        idle_mv = UINT16_MAX;
        idle_seconds = UINT32_MAX;
    }
    charge_full = false;
}

bool battery_update_idle(uint16_t millivolts, uint32_t seconds, bool charging)
{
    uint8_t candidate;
    uint8_t difference;
    bool forward;

    if (millivolts == UINT16_MAX)
    {
        return false;
    }
    candidate = _battery_classify(millivolts);
    if (charging && charge_full)
    {
        level = BATTERY_LEVEL_FULL;
    }
    else if (level == BATTERY_LEVEL_INVALID || level == BATTERY_LEVEL_FULL)
    {
        level = candidate;
    }
    else if (candidate != level)
    {
        difference = candidate > level ? (uint8_t)(candidate - level) : (uint8_t)(level - candidate);
        forward = charging ? candidate > level : candidate < level;
        if (forward || difference >= BATTERY_REVERSE_HYSTERESIS)
        {
            level = candidate;
        }
    }
    idle_mv = millivolts;
    idle_seconds = seconds;
    drv_power_battery_save(level, idle_mv, idle_seconds);
    return true;
}

void battery_mark_full(void)
{
    if (!charge_full)
    {
        charge_full = true;
        level = BATTERY_LEVEL_FULL;
        drv_power_battery_save(level, idle_mv, idle_seconds);
    }
}

void battery_end_charge(void)
{
    charge_full = false;
}

uint8_t battery_level(void)
{
    return level;
}

uint16_t battery_idle_mv(void)
{
    return idle_mv;
}

uint32_t battery_idle_time(void)
{
    return idle_seconds;
}
