/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add bounded interrupt-driven single-wire sender.
 */
#ifndef __DRV_VOICE_H__
#define __DRV_VOICE_H__

#include <stdint.h>
#include "pqk_defs.h"

typedef struct
{
    uint32_t generation;
    uint32_t last_start_tick;
    uint32_t last_end_tick;
    uint8_t state;
    uint8_t pending_count;
    uint8_t last_code;
    uint8_t last_result;
    uint8_t playback_state;
    uint8_t fault;
} drv_voice_status_t;

typedef struct
{
    uint32_t ticket;
    uint32_t generation;
    uint32_t queued_tick;
    uint32_t start_tick;
    uint32_t end_tick;
    uint8_t code;
    uint8_t state;
} drv_voice_result_t;

void drv_voice_init(void);
uint8_t drv_voice_code_valid(uint8_t command);
uint16_t drv_voice_request(uint8_t command, uint32_t generation, uint32_t *ticket);
uint16_t drv_voice_cancel(uint32_t ticket);
void drv_voice_release(uint32_t ticket);
const drv_voice_result_t *drv_voice_result(uint32_t ticket);
void drv_voice_revoke(uint32_t generation);
void drv_voice_poll(uint32_t now);
void drv_voice_irq(void);
uint8_t drv_voice_active(void);
uint8_t drv_voice_frame_active(void);
uint8_t drv_voice_initialized(void);
void drv_voice_shutdown(void);
const drv_voice_status_t *drv_voice_status(void);

#endif
