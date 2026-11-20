/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Add atomic notifications and error records.
 */
#include "pqk_runtime.h"
#include "pqk_error_events.h"
#include "pqk_defs.h"

static volatile uint32_t pending_events;
static volatile uint32_t wake_count[3];
static pqk_error_record_t errors[PQK_ERROR_COUNT];

/**
 * @brief    Save the interrupt mask and enter a critical section.
 *
 * @return   The interrupt mask to restore.
 */
uint32_t pqk_irq_lock(void)
{
    uint32_t key = __get_PRIMASK();
    __disable_irq();
    __DMB();
    return key;
}

/**
 * @brief    Restore the caller's interrupt mask.
 *
 * @param    key is the previously saved mask.
 */
void pqk_irq_unlock(uint32_t key)
{
    __DMB();
    __set_PRIMASK(key);
}

/**
 * @brief    Read the running millisecond clock, excluding STOP2 residence.
 *
 * @return   The wrapping millisecond count.
 */
uint32_t pqk_time_now(void)
{
    return HAL_GetTick();
}

/**
 * @brief    Compare a bounded duration using unsigned subtraction.
 *
 * @param    start is the starting tick.
 * @param    duration is less than 0x80000000 milliseconds.
 *
 * @return   One when the duration has elapsed.
 */
uint8_t pqk_time_elapsed(uint32_t start, uint32_t duration)
{
    return (uint32_t)(pqk_time_now() - start) >= duration;
}

/**
 * @brief    Latch interrupt facts without performing device work.
 *
 * @param    events contains the observed source bits.
 */
void pqk_event_post_isr(uint32_t events)
{
    uint32_t key = pqk_irq_lock();
    uint32_t i;
    pending_events |= events;
    for (i = 0U; i < 3U; i++)
    {
        if ((events & (1UL << i)) != 0U)
        {
            wake_count[i]++;
        }
    }
    pqk_irq_unlock(key);
}

/**
 * @brief    Atomically consume all current notifications.
 *
 * @return   The consumed source bits.
 */
uint32_t pqk_event_take(void)
{
    uint32_t key = pqk_irq_lock();
    uint32_t events = pending_events;
    pending_events = 0U;
    pqk_irq_unlock(key);
    return events;
}

/**
 * @brief    Read pending notifications without consuming them.
 *
 * @return   The latched source bits.
 */
uint32_t pqk_event_pending(void)
{
    uint32_t key = pqk_irq_lock();
    uint32_t events = pending_events;
    pqk_irq_unlock(key);
    return events;
}

/**
 * @brief    Record one observed failure and capture its active event.
 *
 * @param    error is the error slot.
 * @param    detail is the last hardware or validation cause.
 * @param    attempts is the actual count for the operation that failed.
 * @param    timeout indicates a timed out final attempt.
 */
void pqk_error_record(pqk_error_t error, uint32_t detail, uint32_t attempts, uint8_t timeout)
{
    if ((uint32_t)error < PQK_ERROR_COUNT)
    {
        pqk_error_record_t *record = &errors[error];
        record->count++;
        record->timeouts += timeout != 0U;
        record->last_tick = pqk_time_now();
        record->detail = detail;
        record->attempts = attempts;
        record->retries = attempts > 0U ? attempts - 1U : 0U;
        /* Calendar state transitions have a separate stable reason event. */
        if (error != PQK_ERROR_RTC_TIME)
        {
            static const uint16_t codes[PQK_ERROR_COUNT] =
            {
                PQK_ERR_CLOCK_CONFIGURATION, PQK_ERR_I2C_TRANSACTION, PQK_ERR_IMU_SHUTDOWN,
                PQK_ERR_RTC_ACCESS, PQK_ERR_RTC_CALENDAR, PQK_ERR_RTC_INTERRUPT, PQK_ERR_STORAGE_UNAVAILABLE
            };
            pqk_error_events_post(record->last_tick, codes[error], detail);
        }
    }
}

/**
 * @brief    Copy a coherent runtime snapshot in foreground context.
 *
 * @param    snapshot receives notifications, counters and error records.
 */
void pqk_runtime_snapshot(pqk_runtime_snapshot_t *snapshot)
{
    uint32_t i;
    uint32_t key = pqk_irq_lock();
    snapshot->pending = pending_events;
    for (i = 0U; i < 3U; i++)
    {
        snapshot->wake_count[i] = wake_count[i];
    }
    for (i = 0U; i < PQK_ERROR_COUNT; i++)
    {
        snapshot->errors[i] = errors[i];
    }
    pqk_irq_unlock(key);
}
