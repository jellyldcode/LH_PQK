/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Define the atomic STOP2 boundary.
 */
#ifndef __PQK_STOP_H__
#define __PQK_STOP_H__

#include "pqk_runtime.h"
uint8_t pqk_stop_enter(void);
void pqk_stop_exti_irq(uint32_t pin, uint32_t event);

#endif
