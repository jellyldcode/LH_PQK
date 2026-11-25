/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __PRODUCT_H__
#define __PRODUCT_H__

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    uint32_t now;
    uint8_t keys;
    bool usb;
    bool raw_usb;
    bool charge_done;
} product_inputs_t;

/**
 * @brief    Advance product stages and resource ownership from debounced inputs.
 */
void product_task(const product_inputs_t *inputs);

/**
 * @brief    Release product peripherals before protocol diagnostics take ownership.
 */
void product_enter_diagnostic(void);

/**
 * @brief    Report whether the product can enter STOP2.
 */
bool product_can_sleep(void);

/**
 * @brief    Return the configured or currently selected music track.
 */
uint8_t product_track(void);

#endif
