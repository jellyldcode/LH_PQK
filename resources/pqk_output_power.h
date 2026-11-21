/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Track fixed output supply owners and stabilization.
 */
#ifndef __PQK_OUTPUT_POWER_H__
#define __PQK_OUTPUT_POWER_H__

#include <stdint.h>

#define PQK_POWER_OWNER_LED (1UL << 0)
#define PQK_POWER_STABLE_MS 150U

typedef struct
{
    uint32_t owners;
    uint32_t generation;
    uint32_t enabled_tick;
    uint8_t enabled;
    uint8_t ready;
} pqk_output_power_status_t;

uint8_t pqk_output_power_acquire(uint32_t owner, uint32_t generation, uint32_t now);
void pqk_output_power_release(uint32_t owner, uint32_t generation);
uint8_t pqk_output_power_ready(uint32_t now);
const pqk_output_power_status_t *pqk_output_power_status(void);

#endif
