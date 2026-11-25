/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __DRV_FLASH_H__
#define __DRV_FLASH_H__

#include <stdbool.h>
#include <stdint.h>

#define DRV_FLASH_USER_SIZE 512U

/**
 * @brief    Return the read-only mapping of the reserved user area.
 */
const uint8_t *drv_flash_user(void);

/**
 * @brief    Update changed user pages and verify readback. Pad the tail with 0xFF.
 */
bool drv_flash_user_write(const uint8_t *image, uint16_t length);

#endif
