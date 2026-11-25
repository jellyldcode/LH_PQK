/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __BATTERY_H__
#define __BATTERY_H__

#include <stdbool.h>
#include <stdint.h>

#define BATTERY_LEVEL_INVALID 0xFFU
#define BATTERY_LEVEL_PROTECT 0U
#define BATTERY_LEVEL_LOW 1U
#define BATTERY_LEVEL_1 2U
#define BATTERY_LEVEL_6 7U
#define BATTERY_LEVEL_FULL 8U

/**
 * @brief    Restore the last valid battery snapshot from the backup domain.
 */
void battery_init(void);

/**
 * @brief    Apply an unloaded sample and persist the updated snapshot.
 */
bool battery_update_idle(uint16_t millivolts, uint32_t seconds, bool charging);

/**
 * @brief    Latch a debounced charge-complete signal until USB removal.
 */
void battery_mark_full(void);

/**
 * @brief    Release the full latch without changing the last measured level.
 */
void battery_end_charge(void);

uint8_t battery_level(void);
uint16_t battery_idle_mv(void);
uint32_t battery_idle_time(void);

#endif
