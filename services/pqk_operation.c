/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add bounded S2 result retention.
 */
#include "pqk_operation.h"
#include <string.h>

static pqk_operation_t operations[4];
static uint32_t next_id;

/**
 * @brief    Reset operation slots and identifiers only at MCU initialization.
 */
void pqk_operation_init(void)
{
    memset(operations, 0, sizeof(operations));
    next_id = 0U;
}

/**
 * @brief    Return a bounded operation slot for cooperative service progression.
 */
pqk_operation_t *pqk_operation_at(uint8_t index)
{
    return index < 4U ? &operations[index] : 0;
}

/**
 * @brief    Count operations that have not reached a terminal state.
 */
uint16_t pqk_operation_active(void)
{
    uint16_t count = 0U;
    for (uint8_t i = 0U; i < 4U; i++)
    {
        if (operations[i].used != 0U && operations[i].record[10] < 2U)
        {
            count++;
        }
    }
    return count;
}

/**
 * @brief    Release terminal results after their retention interval.
 */
void pqk_operation_expire(uint32_t now)
{
    for (uint8_t i = 0U; i < 4U; i++)
    {
        if (operations[i].used != 0U && operations[i].record[10] >= 2U && (uint32_t)(now - pqk_get_u32(operations[i].record + 16)) >= 60000U)
        {
            operations[i].used = 0U;
        }
    }
}

/**
 * @brief    Reserve an operation and its result storage before acceptance.
 */
pqk_operation_t *pqk_operation_allocate(uint64_t owner, uint32_t request, uint16_t command, uint32_t now, uint16_t *error, uint32_t *detail)
{
    *error = PQK_ERR_NO_RESOURCE;
    *detail = 1U;
    if (pqk_operation_active() >= ((command >> 8) >= 0x10U && (command >> 8) <= 0x15U ? 4U : 2U))
    {
        return 0;
    }
    if (next_id == UINT32_MAX)
    {
        *error = PQK_ERR_ID_EXHAUSTED;
        *detail = 4U;
        return 0;
    }
    *detail = 2U;
    for (uint8_t i = 0U; i < 4U; i++)
    {
        pqk_operation_t *op = &operations[i];
        if (op->used == 0U)
        {
            memset(op, 0, sizeof(*op));
            op->used = 1U;
            op->owner = owner;
            pqk_put_u32(op->record, ++next_id);
            pqk_put_u32(op->record + 4, request);
            op->record[8] = (uint8_t)(command >> 8);
            op->record[9] = (uint8_t)command;
            op->record[10] = PQK_OPERATION_STATE_RUNNING;
            op->record[11] = 1U;
            pqk_put_u32(op->record + 12, now);
            pqk_put_u32(op->record + 16, now);
            pqk_put_u16(op->record + 28, 0xFFFFU);
            return op;
        }
    }
    return 0;
}

/**
 * @brief    Find a retained operation within its owning session.
 */
pqk_operation_t *pqk_operation_find(uint64_t owner, uint32_t key, uint8_t by_request)
{
    for (uint8_t i = 0U; i < 4U; i++)
    {
        if (operations[i].used != 0U && operations[i].owner == owner && pqk_get_u32(operations[i].record + (by_request != 0U ? 4U : 0U)) == key)
        {
            return &operations[i];
        }
    }
    return 0;
}

/**
 * @brief    Seal a terminal record once without changing prior terminal facts.
 */
void pqk_operation_finish(pqk_operation_t *op, uint8_t state, uint16_t error, uint32_t detail, uint32_t now)
{
    if (op->used == 0U || op->record[10] >= 2U)
    {
        return;
    }
    op->record[10] = state;
    op->record[11] = 0U;
    pqk_put_u32(op->record + 16, now);
    pqk_put_u16(op->record + 20, error);
    pqk_put_u32(op->record + 24, detail);
    pqk_put_u16(op->record + 28, state == PQK_OPERATION_STATE_SUCCEEDED ? 1000U : 0xFFFFU);
}
