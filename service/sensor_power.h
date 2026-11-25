/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __SENSOR_POWER_H__
#define __SENSOR_POWER_H__

#include <stdbool.h>
#include <stdint.h>

#define SENSOR_POWER_PRESS 0x01U
#define SENSOR_POWER_NFC   0x02U
#define SENSOR_POWER_DIAG  0x04U
#define SENSOR_POWER_NDEF  0x08U

/**
 * @brief    Set or clear a consumer bit for both sensor rails.
 */
void sensor_power_request(uint8_t user, bool on);

/**
 * @brief    Advance rail settling and drain I2C2 before switching off.
 */
void sensor_power_task(void);

/**
 * @brief    Report whether I2C2 can accept sensor requests.
 */
bool sensor_power_ready(void);

/**
 * @brief    Report whether the sensor power group can enter STOP2.
 */
bool sensor_power_off(void);

#endif
