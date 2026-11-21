/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add fixed-buffer six-pixel WS2812 service.
 */
#ifndef __DRV_LED_H__
#define __DRV_LED_H__

#include <stdint.h>
#include "pqk_defs.h"

typedef struct
{
    uint32_t generation;
    uint32_t completed_generation;
    uint32_t owner_generation;
    uint32_t transmitted_tick;
    uint8_t valid;
    uint8_t busy;
    uint8_t fault;
    uint8_t sent_rgb[18];
    uint8_t target_rgb[18];
} drv_led_status_t;

void drv_led_init(void);
uint16_t drv_led_set(uint8_t led_id, const uint8_t rgb[3], uint8_t brightness, uint16_t transition_ms, uint32_t generation, uint32_t now);
void drv_led_stop(uint32_t generation, uint32_t now);
void drv_led_poll(uint32_t now);
uint8_t drv_led_active(void);
void drv_led_shutdown(void);
void drv_led_isolate_fault(uint32_t now);
void drv_led_cancel(uint32_t now);
void drv_led_wait_power(uint32_t now);
void drv_led_deadline(uint32_t deadline);
uint8_t drv_led_zone_id(uint8_t zone);
const drv_led_status_t *drv_led_status(void);
void drv_led_dma_irq(void);

#endif
