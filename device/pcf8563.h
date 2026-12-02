/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-01                  Trust follows the chip state alone; no confirmation is kept in RAM.
 * 2026-12-02                  A set is marked in the chip until the history has followed it.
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
 * @brief    Queue a copy of the new calendar for write and readback. The set first puts a mark into
 *           the chip and reads it back; the mark stays until pcf8563_unmark().
 */
bool pcf8563_set(const uint8_t calendar[7]);

/**
 * @brief    Cancel a calendar request if its first write, that of the mark, has yet to start.
 *
 * @return   True if the queued request was canceled.
 */
bool pcf8563_cancel_set(void);

/**
 * @brief    Return the calendar seconds read immediately before the most recent write.
 */
uint32_t pcf8563_before_set(void);

#define PCF8563_SET_PENDING 0U
#define PCF8563_SET_DONE 1U    /* Written and read back. */
#define PCF8563_SET_FAILED 2U  /* The bus failed after the first write to the calendar, which may hold anything. */
#define PCF8563_SET_REFUSED 3U /* It ended with the calendar untouched: the mark was not kept, or the bus failed before. */

/**
 * @brief    Return the outcome of the set, with the readback when it is PCF8563_SET_DONE.
 */
uint8_t pcf8563_set_result(uint8_t readback[8]);

#define PCF8563_MARK_UNREAD 0U /* The RTC has not been read since the reset. */
#define PCF8563_MARK_NONE 1U
#define PCF8563_MARK_LEFT 2U   /* The first reading found the mark of a set: a reset cut that set short. */

/**
 * @brief    Report whether the reset found the mark of a set in place. PCF8563_MARK_LEFT lasts until
 *           pcf8563_unmark().
 */
uint8_t pcf8563_left_mark(void);

/**
 * @brief    Ask for the mark to be cleared: what was kept by the calendar agrees with it again. Called
 *           when the history has been written after a set, and when a mark the reset found has been
 *           dealt with.
 */
void pcf8563_unmark(void);

#endif
