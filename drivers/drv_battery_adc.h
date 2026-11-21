/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add bounded battery ADC sampling.
 */
#ifndef __DRV_BATTERY_ADC_H__
#define __DRV_BATTERY_ADC_H__

#include "pqk_runtime.h"

typedef enum
{
    DRV_BATTERY_ADC_IDLE,
    DRV_BATTERY_ADC_PENDING,
    DRV_BATTERY_ADC_COMPLETE,
    DRV_BATTERY_ADC_TIMEOUT,
    DRV_BATTERY_ADC_FAULT
} drv_battery_adc_result_t;

void drv_battery_adc_init(uint32_t now);
uint8_t drv_battery_adc_initialized(void);
uint8_t drv_battery_adc_shutdown_pending(void);
uint8_t drv_battery_adc_faulted(void);
uint8_t drv_battery_adc_ready(uint32_t now);
uint8_t drv_battery_adc_start(uint32_t now);
void drv_battery_adc_cancel(uint32_t now);
drv_battery_adc_result_t drv_battery_adc_poll(uint32_t now, uint16_t *raw, uint16_t *millivolt);

#endif
