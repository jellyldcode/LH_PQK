/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Report missing storage instead of fake success.
 */
#include "pqk_maintenance.h"

/**
 * @brief    Apply the S1 admission contract without performing Flash writes.
 *
 * @param    reason is the requested maintenance source.
 * @param    activity describes current product and diagnostic ownership.
 *
 * @return   Busy, denied or unavailable until S5 supplies a storage backend.
 */
pqk_save_result_t pqk_maintenance_request(pqk_save_reason_t reason, const pqk_activity_t *activity)
{
    if (activity == NULL || (reason != PQK_SAVE_DAILY && reason != PQK_SAVE_LOW_POWER && reason != PQK_SAVE_MANUAL))
    {
        return PQK_SAVE_DENIED;
    }
    if (activity->product_active != 0U || activity->algorithm_active != 0U || activity->incompatible_transfer != 0U)
    {
        return PQK_SAVE_BUSY;
    }
    if (reason == PQK_SAVE_MANUAL && activity->diagnostic_active == 0U)
    {
        return PQK_SAVE_DENIED;
    }
    if (reason != PQK_SAVE_MANUAL && activity->diagnostic_active != 0U)
    {
        return PQK_SAVE_BUSY;
    }
    pqk_error_record(PQK_ERROR_STORAGE, reason, 1U, 0U);
    return PQK_SAVE_UNAVAILABLE;
}

/**
 * @brief    Report that S1 has no active Flash transaction to drain.
 *
 * @return   One because no storage backend is installed.
 */
uint8_t pqk_maintenance_can_stop(void)
{
    return 1U;
}
