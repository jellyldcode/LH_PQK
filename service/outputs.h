/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __OUTPUTS_H__
#define __OUTPUTS_H__

#include <stdbool.h>
#include <stdint.h>

#define OUTPUTS_LED_RGB_BYTES 18U

/**
 * @brief    Advance LED transfer, pump ramp and voice commands.
 */
void outputs_task_10ms(void);

/**
 * @brief    Report whether all test outputs have stopped.
 */
bool outputs_idle(void);

/**
 * @brief    Stop test outputs and enqueue a voice stop command.
 */
void outputs_stop(void);

/**
 * @brief    Request LED boost power on or a frame-ordered shutdown.
 */
void outputs_boost(bool on);

/**
 * @brief    Report the physical boost output level.
 */
bool outputs_boost_on(void);

/**
 * @brief    Report whether a color update can be accepted.
 */
bool outputs_boost_ready(void);

/**
 * @brief    Apply an RGB triplet to the selected physical lamps.
 */
void outputs_led_set(uint8_t mask, const uint8_t rgb[3]);

/**
 * @brief    Copy the target colors in physical lamp order.
 */
void outputs_led_get(uint8_t rgb[OUTPUTS_LED_RGB_BYTES]);

/**
 * @brief    Set an immediate or ramped pump duty percentage.
 */
void outputs_pump(uint8_t duty, bool ramp);

/**
 * @brief    Return the current pump duty percentage.
 */
uint8_t outputs_pump_duty(void);

/**
 * @brief    Freeze or resume a pump ramp without changing its current output.
 */
void outputs_pump_hold(bool hold);

/**
 * @brief    Queue a voice byte and prioritize the stop command.
 */
bool outputs_voice(uint8_t command);

/**
 * @brief    Set the charge enable output.
 */
void outputs_charge(bool on);

/**
 * @brief    Report the requested charge enable output level.
 */
bool outputs_charge_on(void);

#endif
