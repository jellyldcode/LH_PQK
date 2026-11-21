/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-21                  Expose GPIO facts independently of MCU headers.
 */
#ifndef __PQK_INPUTS_H__
#define __PQK_INPUTS_H__
#include <stdint.h>

#define PQK_INPUT_KEY_CHANGED  (1UL << 0)
#define PQK_INPUT_USB_CHANGED  (1UL << 1)
#define PQK_INPUT_FULL_CHANGED (1UL << 2)

typedef struct
{
    uint32_t tick;
    uint32_t events;
    uint8_t key_valid;
    uint8_t key_pressed;
    uint8_t usb_valid;
    uint8_t usb_present;
    uint8_t charge_full_valid;
    uint8_t charge_full;
} pqk_board_inputs_t;

const pqk_board_inputs_t *pqk_board_inputs(void);
#endif
