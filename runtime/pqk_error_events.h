/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Capture bounded error events at their source.
 */
#ifndef __PQK_ERROR_EVENTS_H__
#define __PQK_ERROR_EVENTS_H__

#include <stdint.h>

#define PQK_ERROR_EVENT_SLOTS 4U

typedef struct
{
    uint32_t tick;
    uint32_t parameter;
    uint16_t code;
    uint16_t count;
} pqk_error_event_t;

/* All producers and the consumer run in the single foreground owner. */
void pqk_error_events_post(uint32_t tick, uint16_t code, uint32_t parameter);
uint8_t pqk_error_events_take(pqk_error_event_t *event);
uint32_t pqk_error_events_take_dropped(void);
void pqk_error_events_filter(uint32_t module_mask, uint8_t enabled);
#ifdef PQK_TEST
void pqk_error_events_reset(void);
#endif

#endif
