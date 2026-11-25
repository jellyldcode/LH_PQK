/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __USER_DATA_H__
#define __USER_DATA_H__

#include <stdbool.h>
#include <stdint.h>

#define USER_LAYOUT_VERSION 1U
#define USER_DATA_SIZE 512U
#define USER_PREFIX_SIZE 128U
#define USER_PREFIX_CHUNK 32U

#define USER_PENDING 0U
#define USER_OK 1U
#define USER_FAILED 2U
#define USER_BUSY 3U
#define USER_PARAM 4U

typedef struct
{
    uint8_t language;
    uint8_t mute;
    uint8_t pump;
    uint8_t track;
} user_settings_t;

/**
 * @brief    Load settings and schedule startup validation or initialization.
 */
void user_data_init(void);

/**
 * @brief    Advance queued Flash and NFC operations in the main loop.
 *
 * @param    defer_rtc_fault is true while another flow needs exclusive use of the write result.
 * @param    tag_access is true while diagnostics owns a raw block operation.
 */
void user_data_task(bool defer_rtc_fault, bool tag_access);

/**
 * @brief    Return the active settings from the last successful commit.
 */
user_settings_t user_data_settings(void);

/**
 * @brief    Queue validated settings for persistence.
 */
uint8_t user_data_save_settings(const user_settings_t *settings);

/**
 * @brief    Copy a range of bytes from the committed Flash area.
 */
bool user_data_read(uint16_t offset, uint8_t *data, uint8_t length);

/**
 * @brief    Stage or commit an ordered URI prefix chunk.
 */
uint8_t user_data_prefix(uint8_t offset, bool commit, const uint8_t *data, uint8_t length);

/**
 * @brief    Discard an uncommitted URI prefix upload.
 */
void user_data_cancel_prefix(void);

/**
 * @brief    Queue factory defaults and history clear while retaining the URI prefix.
 */
uint8_t user_data_restore(void);

/**
 * @brief    Append a qualifying history entry and schedule NFC publication.
 */
uint8_t user_data_record(uint32_t end_seconds, uint16_t brush_seconds, uint8_t zones);

/**
 * @brief    Queue history adjustment after an RTC write.
 */
uint8_t user_data_retime(uint32_t before, uint32_t after);

/**
 * @brief    Return the completion of the last queued Flash mutation.
 */
uint8_t user_data_result(void);

/**
 * @brief    Schedule a rewrite of the product message after direct tag access.
 */
uint8_t user_data_rewrite_ndef(void);

/**
 * @brief    Report whether queued user operations or an NFC rewrite are active.
 */
bool user_data_busy(void);

/**
 * @brief    Report whether startup user-area validation failed.
 */
bool user_data_crc_error(void);

/**
 * @brief    Report a failed product NFC rewrite until the next successful rewrite.
 */
bool user_data_nfc_error(void);

#endif
