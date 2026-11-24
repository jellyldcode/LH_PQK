/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __DRV_PWM_H__
#define __DRV_PWM_H__

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief    Apply a 0 to 100 percent PWM duty cycle to the pump output.
 */
void drv_pwm_pump(uint8_t duty);

#endif
