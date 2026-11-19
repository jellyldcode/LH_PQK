/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Add the S1 cooperative runtime.
 */
#ifndef __PQK_RUNTIME_H__
#define __PQK_RUNTIME_H__

#include "py32f4xx_hal.h"

#define PQK_WAKE_KEY (1UL << 0)
#define PQK_WAKE_USB (1UL << 1)
#define PQK_WAKE_RTC (1UL << 2)
#define PQK_WAKE_RESET (1UL << 3)
#define PQK_WAKE_OTHER (1UL << 4)
#define PQK_EVENT_INTERACTION (PQK_WAKE_KEY | PQK_WAKE_USB)
#define PQK_FLASH_DATA_START 0x0801E000UL
#define PQK_FLASH_DATA_END 0x08020000UL
#define PQK_MAX_ATTEMPTS 3U

typedef enum
{
    PQK_ERROR_CLOCK,
    PQK_ERROR_I2C,
    PQK_ERROR_IMU,
    PQK_ERROR_RTC,
    PQK_ERROR_RTC_TIME,
    PQK_ERROR_RTC_INT,
    PQK_ERROR_STORAGE,
    PQK_ERROR_COUNT
} pqk_error_t;

typedef struct
{
    uint32_t count;
    uint32_t timeouts;
    uint32_t last_tick;
    uint32_t detail;
    uint32_t attempts;
    uint32_t retries;
} pqk_error_record_t;

typedef struct
{
    uint32_t pending;
    uint32_t wake_count[3];
    pqk_error_record_t errors[PQK_ERROR_COUNT];
} pqk_runtime_snapshot_t;

uint32_t pqk_irq_lock(void);
void pqk_irq_unlock(uint32_t key);
uint32_t pqk_time_now(void);
uint8_t pqk_time_elapsed(uint32_t start, uint32_t duration);
void pqk_event_post_isr(uint32_t events);
uint32_t pqk_event_take(void);
uint32_t pqk_event_pending(void);
void pqk_error_record(pqk_error_t error, uint32_t detail, uint32_t attempts, uint8_t timeout);
void pqk_runtime_snapshot(pqk_runtime_snapshot_t *snapshot);

#endif
