/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Define the board safety and power interface.
 */
#ifndef __PQK_BOARD_H__
#define __PQK_BOARD_H__

#include "pqk_runtime.h"

void pqk_board_init(void);
void pqk_board_stop_io(void);
void pqk_board_run_io(void);
void pqk_board_swd(uint8_t enable);
uint32_t pqk_board_interaction(void);
uint8_t pqk_board_rtc_low(void);
void pqk_board_rtc_irq(uint8_t enable);
void pqk_board_i2c1_pins(uint8_t enable);
void pqk_board_sensor_power(uint8_t enable);
uint8_t pqk_board_sensor_ready(void);
uint8_t pqk_board_sensor_is_on(void);

#endif
