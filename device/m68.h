/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __M68_H__
#define __M68_H__

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief    Acquire or release pressure sampling and clear old samples.
 */
void m68_enable(bool on);

/**
 * @brief    Advance pending I2C operations without waiting.
 */
void m68_task(void);

/**
 * @brief    Schedule a pressure reading or recovery check.
 */
void m68_task_50ms(void);

/**
 * @brief    Queue one calibration start write.
 */
bool m68_cal_start(void);

/**
 * @brief    Stop polling calibration without aborting the device calibration.
 */
void m68_cal_stop(void);

/**
 * @brief    Return 0 while pending, 1 on acknowledgement, or 2 on failure.
 */
uint8_t m68_cal_start_result(void);

/**
 * @brief    Report whether software calibration is active.
 */
bool m68_cal_active(void);

/**
 * @brief    Report whether the last pressure device exchange succeeded.
 */
bool m68_ready(void);

/**
 * @brief    Report whether the last pressure exchange failed.
 */
bool m68_no_ack(void);

/**
 * @brief    Report whether the responding device lacks a valid calibration.
 */
bool m68_uncalibrated(void);

/**
 * @brief    Report a device status or pressure field error.
 */
bool m68_bad_state(void);

/**
 * @brief    Copy the cached raw pressure bytes and report their freshness.
 */
bool m68_pressure(uint8_t e2[2]);

/**
 * @brief    Copy the two most recently read calibration bytes.
 */
void m68_cal_status(uint8_t e1[2]);

#endif
