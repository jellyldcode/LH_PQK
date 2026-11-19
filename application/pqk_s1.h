/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Expose S1 observation and explicit RTC confirmation.
 */
#ifndef __PQK_S1_H__
#define __PQK_S1_H__

#include "pqk_maintenance.h"
#include "pqk_devices.h"

typedef struct
{
    uint32_t tick;
    uint32_t stable_interaction;
    uint32_t hclk_hz;
    uint32_t pclk1_hz;
    uint32_t pclk2_hz;
    uint32_t flash_latency;
    uint32_t systick_reload;
    uint8_t clock_configured;
    uint8_t degraded;
    uint32_t reset_flags;
    uint32_t last_sources;
    uint32_t all_sources;
    uint32_t stop_count;
    uint32_t stop_canceled;
    uint32_t save_attempted_date;
    pqk_save_result_t save_result;
    pqk_devices_status_t devices;
    pqk_runtime_snapshot_t runtime;
} pqk_s1_status_t;

/* Set only after an external calendar check in S1, or verified S4 time-setting. */
extern volatile uint32_t g_pqk_s1_calendar_confirmed;
extern volatile pqk_s1_status_t g_pqk_s1_status;
extern volatile uint32_t g_pqk_s1_snapshot_sequence;

void pqk_s1_run(void);

#endif
