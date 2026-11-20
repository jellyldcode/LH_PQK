/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Capture bounded error events at their source.
 */
#include "pqk_error_events.h"

static pqk_error_event_t events[PQK_ERROR_EVENT_SLOTS];
static uint32_t dropped;
static uint8_t used;

/**
 * @brief    Capture the first tick and merge only equal code and parameter.
 *
 * @param    tick is the occurrence tick.
 * @param    code is the controlled wire error code.
 * @param    parameter is the exact event parameter.
 */
void pqk_error_events_post(uint32_t tick, uint16_t code, uint32_t parameter)
{
    uint8_t i;
    for (i = 0U; i < used; i++)
    {
        if (events[i].code == code && events[i].parameter == parameter)
        {
            if (events[i].count != UINT16_MAX)
            {
                events[i].count++;
            }
            return;
        }
    }
    if (used == PQK_ERROR_EVENT_SLOTS)
    {
        if (dropped != UINT32_MAX)
        {
            dropped++;
        }
        return;
    }
    events[used].tick = tick;
    events[used].parameter = parameter;
    events[used].code = code;
    events[used].count = 1U;
    used++;
}

/**
 * @brief    Consume one complete record without reconstructing history.
 *
 * @param    event receives the oldest captured record.
 *
 * @return   One when a record was consumed.
 */
uint8_t pqk_error_events_take(pqk_error_event_t *event)
{
    uint8_t i;
    if (used == 0U)
    {
        return 0U;
    }
    *event = events[0];
    used--;
    for (i = 0U; i < used; i++)
    {
        events[i] = events[i + 1U];
    }
    return 1U;
}

/**
 * @brief    Consume the saturated count of records lost at capture.
 *
 * @return   The number of dropped complete records since the last read.
 */
uint32_t pqk_error_events_take_dropped(void)
{
    uint32_t result = dropped;
    dropped = 0U;
    return result;
}

/**
 * @brief    Drop disabled records while leaving fault handling independent.
 *
 * @param    module_mask selects enabled error modules.
 * @param    enabled is zero when active reporting is disabled.
 */
void pqk_error_events_filter(uint32_t module_mask, uint8_t enabled)
{
    uint8_t i = 0U;
    while (i < used)
    {
        uint8_t module = events[i].code >> 8;
        if (enabled != 0U && module < 32U && (module_mask & (1UL << module)) != 0U)
        {
            i++;
        }
        else
        {
            uint8_t j;
            used--;
            for (j = i; j < used; j++)
            {
                events[j] = events[j + 1U];
            }
            if (dropped != UINT32_MAX)
            {
                dropped++;
            }
        }
    }
}

#ifdef PQK_TEST
/**
 * @brief    Reset capture state only in the native test fixture.
 */
void pqk_error_events_reset(void)
{
    used = 0U;
    dropped = 0U;
}
#endif
