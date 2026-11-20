/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Define the S1 shutdown device sequencer.
 */
#ifndef __PQK_DEVICES_H__
#define __PQK_DEVICES_H__

#include "drv_i2c.h"

/* Enable only after the populated RTC and its flag semantics are confirmed. */
#define PQK_RTC_FLAGS_UNCONFIRMED 0U
#define PQK_RTC_FLAGS_AND_CLEAR 1U
#ifndef PQK_RTC_FLAGS_POLICY
#define PQK_RTC_FLAGS_POLICY PQK_RTC_FLAGS_UNCONFIRMED
#endif
#if PQK_RTC_FLAGS_POLICY != PQK_RTC_FLAGS_UNCONFIRMED && PQK_RTC_FLAGS_POLICY != PQK_RTC_FLAGS_AND_CLEAR
#error Unsupported RTC flag write policy
#endif

#define PQK_RTC_REASON_UNCONFIRMED 0x01U
#define PQK_RTC_REASON_VL 0x02U
#define PQK_RTC_REASON_STOP 0x04U
#define PQK_RTC_REASON_FORMAT 0x08U
#define PQK_RTC_REASON_CONTROL 0x10U

typedef struct
{
    pqk_i2c_failure_t bus;
    uint32_t transaction;
    uint8_t attempt;
    uint8_t device_phase;
    uint8_t result;
    uint8_t final_attempts;
} pqk_i2c_failure_record_t;

typedef struct
{
    pqk_i2c_failure_record_t first;
    pqk_i2c_failure_record_t last;
    uint32_t transaction;
    uint32_t completed_tick;
    uint8_t first_valid;
    uint8_t last_valid;
    uint8_t result;
    uint8_t address;
    uint8_t reg;
    uint8_t read;
    uint8_t attempts;
    uint8_t device_phase;
    uint8_t selected_imu_address;
    uint8_t calendar_reason;
} pqk_i2c_diagnostics_t;

typedef struct
{
    uint32_t pending_date;
    uint32_t alarm_count;
    uint32_t timer_count;
    uint32_t generation;
    uint8_t busy;
    uint8_t imu_powerdown_configured;
    uint8_t rtc_available;
    uint8_t calendar_valid;
    uint8_t calendar_confirmed;
    uint8_t rtc_armed;
    uint8_t degraded;
} pqk_devices_status_t;

void pqk_devices_start(uint8_t cold, uint8_t calendar_confirmed);
void pqk_devices_poll(void);
const pqk_devices_status_t *pqk_devices_status(void);
const pqk_i2c_diagnostics_t *pqk_devices_i2c_diagnostics(void);

#endif
