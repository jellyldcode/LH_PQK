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

/* 一批六轴最多带的压感记录条数，帧命令表 5.3 节 */
#define M68_PRESS_BATCH_MAX 7U

/**
 * @brief    Advance pending I2C operations without waiting.
 * @param    samples  Current IMU sample count, stamped on each finished 0xE2 read.
 */
void m68_task(uint16_t samples);

/**
 * @brief    Schedule a pressure reading or recovery check.
 */
void m68_task_30ms(void);

/**
 * @brief    The only pressed decision: 0xE2 Byte1 is 0x32 or 0x96.
 */
bool m68_is_pressed(uint8_t level);

/**
 * @brief    Encode the pressure records for an IMU batch without consuming them.
 * @param    first   Sample count of the batch's first point.
 * @param    points  Points in the batch. 0 for an invalid batch, which takes every record.
 * @param    out     Records: bit0-4 point offset, bit6 valid, bit7 pressed.
 * @return   Number of records written. Records older than first are dropped.
 */
uint8_t m68_press_peek(uint16_t first, uint16_t points, uint8_t out[M68_PRESS_BATCH_MAX]);

/**
 * @brief    Consume the records returned by the last peek once the batch line is written.
 */
void m68_press_drop(uint8_t n);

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
