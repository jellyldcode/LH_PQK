/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Track fixed output supply owners and stabilization.
 */
#include "pqk_output_power.h"
#include "pqk_runtime.h"
#include "pqk_board.h"

static pqk_output_power_status_t power;

/**
 * @brief    Acquire the fixed LED supply owner and preserve stabilization time.
 */
uint8_t pqk_output_power_acquire(uint32_t owner, uint32_t generation, uint32_t now)
{
    if (owner != PQK_POWER_OWNER_LED)
    {
        return 0U;
    }
    if (power.enabled == 0U)
    {
        pqk_board_boost_enable(1U);
        power.enabled = 1U;
        power.ready = 0U;
        power.enabled_tick = now;
    }
    power.generation = generation;
    power.owners |= owner;
    return 1U;
}

/**
 * @brief    Release a matching owner and disable the final unused supply.
 */
void pqk_output_power_release(uint32_t owner, uint32_t generation)
{
    if (generation != power.generation)
    {
        return;
    }
    power.owners &= ~owner;
    if (power.owners == 0U)
    {
        pqk_board_boost_enable(0U);
        power.enabled = 0U;
        power.ready = 0U;
    }
}

/**
 * @brief    Advance the 150 ms supply stabilization guard.
 */
uint8_t pqk_output_power_ready(uint32_t now)
{
    if (power.enabled != 0U && (uint32_t)(now - power.enabled_tick) >= PQK_POWER_STABLE_MS)
    {
        power.ready = 1U;
    }
    return power.enabled != 0U && power.ready != 0U;
}

/**
 * @brief    Read power owners and their current stabilization state.
 */
const pqk_output_power_status_t *pqk_output_power_status(void)
{
    return &power;
}
