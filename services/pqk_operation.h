/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add bounded S2 result retention.
 */
#ifndef __PQK_OPERATION_H__
#define __PQK_OPERATION_H__

#include "pqk_defs.h"
#include "pqk_frame.h"

typedef struct
{
    uint64_t owner;
    uint32_t diagnostic;
    uint32_t revoke;
    uint32_t duration;
    uint32_t service_token;
    uint8_t outcome;
    uint8_t used;
    uint8_t record[36];
    uint8_t result[64];
} pqk_operation_t;

void pqk_operation_init(void);
void pqk_operation_expire(uint32_t now);
pqk_operation_t *pqk_operation_allocate(uint64_t owner, uint32_t request, uint16_t command, uint32_t now, uint16_t *error, uint32_t *detail);
pqk_operation_t *pqk_operation_find(uint64_t owner, uint32_t key, uint8_t by_request);
pqk_operation_t *pqk_operation_at(uint8_t index);
void pqk_operation_finish(pqk_operation_t *op, uint8_t state, uint16_t error, uint32_t detail, uint32_t now);
uint16_t pqk_operation_active(void);

#endif
