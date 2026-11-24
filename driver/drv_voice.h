/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __DRV_VOICE_H__
#define __DRV_VOICE_H__

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief    Start one command on the voice data pin.
 */
bool drv_voice_start(uint8_t command);

/**
 * @brief    Report whether bit transmission is active.
 */
bool drv_voice_busy(void);

/**
 * @brief    Advance the voice data pin to the next edge.
 */
void drv_voice_timer_isr(void);

#endif
