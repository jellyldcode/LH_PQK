/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Define the board safety and power interface.
 */
#ifndef __PQK_BOARD_H__
#define __PQK_BOARD_H__

#include "pqk_runtime.h"
#include "py32f410_hal_gpio_ex.h"

#include "pqk_inputs.h"

void pqk_board_init(void);
void pqk_board_stop_io(void);
void pqk_board_run_io(void);
void pqk_board_swd(uint8_t enable);
uint32_t pqk_board_interaction(void);
void pqk_board_inputs_poll(void);
const pqk_board_inputs_t *pqk_board_inputs(void);
uint8_t pqk_board_pump_pwm_set(uint16_t duty_bp);
void pqk_board_pump_stop(void);
void pqk_board_charge_enable(uint8_t enable);
void pqk_board_led_low(void);
void pqk_board_boost_enable(uint8_t enable);
uint8_t pqk_board_rtc_low(void);
void pqk_board_rtc_irq(uint8_t enable);
void pqk_board_i2c1_pins(uint8_t enable);
void pqk_board_sensor_power(uint8_t enable);
uint8_t pqk_board_sensor_ready(void);
uint8_t pqk_board_sensor_is_on(void);

#endif
