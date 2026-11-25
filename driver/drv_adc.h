/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __DRV_ADC_H__
#define __DRV_ADC_H__

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief    Start ADC configuration and self-calibration.
 */
void drv_adc_open(void);

/**
 * @brief    Stop sampling, reset the ADC and gate its clock.
 */
void drv_adc_close(void);

/**
 * @brief    Schedule the next eight-conversion battery batch.
 */
void drv_adc_request(void);

/**
 * @brief    Request a batch starting after this call and return its identifier.
 */
uint32_t drv_adc_request_fresh(void);

/**
 * @brief    Read the requested batch once its conversions complete.
 */
bool drv_adc_batch_result(uint32_t batch, uint16_t *millivolts);

/**
 * @brief    Advance ADC calibration and conversion completion.
 */
void drv_adc_task(void);

/**
 * @brief    Return the averaged 12-bit count, or UINT16_MAX if invalid.
 */
uint16_t drv_adc_battery_raw(void);

/**
 * @brief    Return the estimated battery millivolts, or UINT16_MAX if invalid.
 */
uint16_t drv_adc_battery_mv(void);

/**
 * @brief    Stop conversion after the DMA batch completes or faults.
 */
void drv_adc_dma_isr(void);

#endif
