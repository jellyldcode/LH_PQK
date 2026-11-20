/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Bind S2 services to S1 observations.
 */
#ifndef __PQK_S2_H__
#define __PQK_S2_H__

#include "pqk_s1.h"
#include "pqk_link.h"

typedef struct
{
    uint32_t poll_count;
    uint32_t last_loop_cycles;
    uint32_t max_loop_cycles;
    uint32_t max_service_cycles;
} pqk_s2_metrics_t;

extern volatile pqk_s2_metrics_t g_pqk_s2_metrics;

void pqk_s2_init(void);
void pqk_s2_begin(void);
void pqk_s2_poll(const pqk_s1_status_t *snapshot, uint32_t generation, uint8_t control_allowed);
void pqk_s2_prepare_stop(uint16_t reason);

#endif
