/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-01                  Trust follows the chip state alone; no confirmation is kept in RAM.
 */
#ifndef __PCF8563_H__
#define __PCF8563_H__

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief    Request a new calendar sample.
 */
void pcf8563_refresh(void);

/**
 * @brief    Advance RTC setup, refresh and setting transactions.
 */
void pcf8563_task(void);

/**
 * @brief    Stop scheduling periodic reads before STOP2.
 */
void pcf8563_suspend(void);

/**
 * @brief    Invalidate the cache and schedule a new read after wake.
 */
void pcf8563_resume(void);

/**
 * @brief    Report whether the RTC has a recent successful read.
 */
bool pcf8563_ready(void);

/**
 * @brief    Report whether the latest RTC transaction failed.
 */
bool pcf8563_failed(void);

/**
 * @brief    Report whether the calendar is fresh and healthy: no voltage-low flag, not stopped or in test
 *           mode, and decodable. The state comes from the chip alone and survives an MCU reset.
 */
bool pcf8563_trusted(void);

/**
 * @brief    Return seconds from 2000-01-01, or UINT32_MAX without a valid sample.
 */
uint32_t pcf8563_seconds(void);

#define PCF8563_TIME_OK 0U
#define PCF8563_TIME_LOSS 1U
#define PCF8563_TIME_STOP 2U
#define PCF8563_TIME_INVALID 3U

/**
 * @brief    Return the health of the last readable calendar, whether or not that reading is still fresh.
 */
uint8_t pcf8563_calendar_fault(void);

/**
 * @brief    Check the range and encoding of the seven wire calendar fields.
 */
bool pcf8563_valid_fields(const uint8_t calendar[7]);

/**
 * @brief    Queue a copy of the new calendar for write and readback.
 */
bool pcf8563_set(const uint8_t calendar[7]);

/**
 * @brief    Cancel a calendar request if its first write has yet to start.
 *
 * @return   True if the queued request was canceled.
 */
bool pcf8563_cancel_set(void);

/**
 * @brief    Return the calendar seconds read immediately before the most recent write.
 */
uint32_t pcf8563_before_set(void);

/**
 * @brief    Return 0 while pending, 1 on successful readback, or 2 on bus failure.
 */
uint8_t pcf8563_set_result(uint8_t readback[8]);

#endif
