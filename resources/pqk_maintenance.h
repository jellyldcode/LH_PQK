/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Reserve explicit Flash admission semantics.
 */
#ifndef __PQK_MAINTENANCE_H__
#define __PQK_MAINTENANCE_H__

#include "pqk_runtime.h"

typedef enum
{
    PQK_SAVE_DAILY,
    PQK_SAVE_LOW_POWER,
    PQK_SAVE_MANUAL
} pqk_save_reason_t;

typedef enum
{
    PQK_SAVE_NOT_REQUESTED,
    PQK_SAVE_BUSY,
    PQK_SAVE_DENIED,
    PQK_SAVE_UNAVAILABLE
} pqk_save_result_t;

typedef struct
{
    uint8_t product_active;
    uint8_t algorithm_active;
    uint8_t diagnostic_active;
    uint8_t incompatible_transfer;
} pqk_activity_t;

pqk_save_result_t pqk_maintenance_request(pqk_save_reason_t reason, const pqk_activity_t *activity);
uint8_t pqk_maintenance_can_stop(void);

#endif
