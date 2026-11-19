/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Define the S1 shutdown device sequencer.
 */
#ifndef __PQK_DEVICES_H__
#define __PQK_DEVICES_H__

#include "drv_i2c.h"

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

#endif
