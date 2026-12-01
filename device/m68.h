/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-11-30                  Record each 0xE2 read for the IMU batch; single pressed decision.
 * 2026-12-01                  An undefined 0xE1 value is not uncalibrated while the chip starts.
 */
#ifndef __M68_H__
#define __M68_H__

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief    Acquire or release pressure sampling and clear old samples.
 */
void m68_enable(bool on);

/* Pressure records carried by one IMU batch at most. */
#define M68_PRESS_BATCH_MAX 7U

/**
 * @brief    Advance pending I2C operations without waiting.
 *
 * @param    samples is the current IMU sample count, stamped on each finished 0xE2 read.
 */
void m68_task(uint16_t samples);

/**
 * @brief    Schedule a pressure reading or recovery check.
 */
void m68_task_30ms(void);

/**
 * @brief    Decide pressed from the 0xE2 level byte. This is the only place that decides it.
 *
 * @return   True for light (0x32) or heavy (0x96) pressure. Reverse pressure (0x1E) is not pressed.
 */
bool m68_is_pressed(uint8_t level);

/**
 * @brief    Encode the pressure records that belong to an IMU batch without consuming them.
 *
 * @param    first is the sample count of the first point in the batch.
 * @param    points is the number of points in the batch. An invalid batch passes 0 and takes every record.
 * @param    out receives one byte per record: bit0-4 point offset, bit6 valid, bit7 pressed.
 *
 * @return   Number of records written. Records older than first are dropped.
 */
uint8_t m68_press_peek(uint16_t first, uint16_t points, uint8_t out[M68_PRESS_BATCH_MAX]);

/**
 * @brief    Consume the records returned by the last peek once the batch line is committed.
 */
void m68_press_drop(uint8_t count);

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
 *
 * @return   False while 0xE1 holds an undefined value and the chip has only just begun to answer.
 *           Such a value is read again until it is a defined one.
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
