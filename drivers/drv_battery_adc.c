/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add bounded battery ADC sampling.
 */
#include "drv_battery_adc.h"

#define DRV_BATTERY_ADC_TIMEOUT_MS   100U
#define DRV_BATTERY_ADC_REFERENCE_MV 3300UL
#define DRV_BATTERY_ADC_DIVIDER      3UL

typedef enum
{
    ADC_STAGE_UNINITIALIZED,
    ADC_STAGE_CALIBRATING,
    ADC_STAGE_ENABLING,
    ADC_STAGE_READY,
    ADC_STAGE_SAMPLING,
    ADC_STAGE_STOPPING,
    ADC_STAGE_DISABLING,
    ADC_STAGE_FAULT
} drv_battery_adc_stage_t;

static drv_battery_adc_stage_t stage;
static uint32_t stage_tick;
static uint32_t sample_tick;
static uint16_t sample_raw;
static uint8_t cancel_requested;

static void _adc_disable(uint32_t now)
{
    if ((ADC1->CR & ADC_CR_ADEN) == 0U)
    {
        __HAL_RCC_ADC1_CLK_DISABLE();
        stage = ADC_STAGE_UNINITIALIZED;
        cancel_requested = 0U;
        return;
    }
    ADC1->CR |= ADC_CR_ADDIS;
    stage = ADC_STAGE_DISABLING;
    stage_tick = now;
}

/**
 * @brief    Configure PA1 battery conversion without waiting for calibration.
 */
void drv_battery_adc_init(uint32_t now)
{
    if (stage != ADC_STAGE_UNINITIALIZED)
    {
        return;
    }
    __HAL_RCC_ADC1_CLK_ENABLE();
    RCC->CCIPR = (RCC->CCIPR & ~RCC_CCIPR_ADC1SEL) | RCC_ADCCLKSOURCE_HSI;
    ADC_COMMON->CCR &= ~ADC_CCR_CKMODE;
    ADC1->CFGR = 0U;
    ADC1->SMPR1 = (ADC1->SMPR1 & ~ADC_SMPR1_SMP1) | ADC_SMPR1_SMP1;
    ADC1->SQR1 = ADC_SQR1_SQ1_0;
    ADC1->ISR = UINT32_MAX;
    stage_tick = now;
    cancel_requested = 0U;
    stage = ADC_STAGE_CALIBRATING;
    ADC1->CR |= ADC_CR_ADCAL;
}

/**
 * @brief    Report whether ADC startup or operation has begun.
 */
uint8_t drv_battery_adc_initialized(void)
{
    return stage != ADC_STAGE_UNINITIALIZED;
}

/**
 * @brief    Report conversion shutdown that must finish before STOP2.
 */
uint8_t drv_battery_adc_shutdown_pending(void)
{
    return cancel_requested != 0U || stage == ADC_STAGE_STOPPING || stage == ADC_STAGE_DISABLING;
}

/**
 * @brief    Report a latched ADC startup or shutdown fault.
 */
uint8_t drv_battery_adc_faulted(void)
{
    return stage == ADC_STAGE_FAULT;
}

/**
 * @brief    Progress ADC startup calibration and enable phases.
 *
 * @return   One when a single conversion can be started.
 */
uint8_t drv_battery_adc_ready(uint32_t now)
{
    if (stage == ADC_STAGE_CALIBRATING)
    {
        if ((ADC1->CR & ADC_CR_ADCAL) == 0U)
        {
            if (cancel_requested != 0U)
            {
                _adc_disable(now);
                return 0U;
            }
            ADC1->ISR = ADC_ISR_ADRDY;
            ADC1->CR |= ADC_CR_ADEN;
            stage = ADC_STAGE_ENABLING;
            stage_tick = now;
        }
        else if ((uint32_t)(now - stage_tick) >= DRV_BATTERY_ADC_TIMEOUT_MS)
        {
            stage = ADC_STAGE_FAULT;
        }
    }
    else if (stage == ADC_STAGE_ENABLING)
    {
        if ((ADC1->ISR & ADC_ISR_ADRDY) != 0U)
        {
            if (cancel_requested != 0U)
            {
                _adc_disable(now);
            }
            else
            {
                stage = ADC_STAGE_READY;
            }
        }
        else if ((uint32_t)(now - stage_tick) >= DRV_BATTERY_ADC_TIMEOUT_MS)
        {
            stage = ADC_STAGE_FAULT;
        }
        else if ((ADC1->CR & ADC_CR_ADEN) == 0U)
        {
            /* Retry ADEN after the documented post-calibration clock gap. */
            ADC1->CR |= ADC_CR_ADEN;
        }
    }
    else if (stage == ADC_STAGE_STOPPING)
    {
        if ((ADC1->CR & ADC_CR_ADSTART) == 0U)
        {
            _adc_disable(now);
        }
        else if ((uint32_t)(now - stage_tick) >= DRV_BATTERY_ADC_TIMEOUT_MS)
        {
            stage = ADC_STAGE_FAULT;
        }
    }
    else if (stage == ADC_STAGE_DISABLING)
    {
        if ((ADC1->CR & ADC_CR_ADEN) == 0U)
        {
            __HAL_RCC_ADC1_CLK_DISABLE();
            stage = ADC_STAGE_UNINITIALIZED;
            cancel_requested = 0U;
        }
        else if ((uint32_t)(now - stage_tick) >= DRV_BATTERY_ADC_TIMEOUT_MS)
        {
            stage = ADC_STAGE_FAULT;
        }
    }
    return stage == ADC_STAGE_READY;
}

/**
 * @brief    Start one battery conversion when the ADC is ready and idle.
 *
 * @return   One when conversion was started.
 */
uint8_t drv_battery_adc_start(uint32_t now)
{
    if (stage != ADC_STAGE_READY)
    {
        return 0U;
    }
    ADC1->ISR = ADC_ISR_EOC;
    sample_tick = now;
    stage = ADC_STAGE_SAMPLING;
    ADC1->CR |= ADC_CR_ADSTART;
    return 1U;
}

/**
 * @brief    Request bounded cancellation of an active conversion.
 */
void drv_battery_adc_cancel(uint32_t now)
{
    if (stage == ADC_STAGE_SAMPLING)
    {
        ADC1->CR |= ADC_CR_ADSTP;
        stage = ADC_STAGE_STOPPING;
        stage_tick = now;
    }
    else if (stage == ADC_STAGE_CALIBRATING || stage == ADC_STAGE_ENABLING)
    {
        cancel_requested = 1U;
        stage_tick = now;
    }
    else if (stage == ADC_STAGE_READY)
    {
        _adc_disable(now);
    }
}

/**
 * @brief    Poll one conversion and return raw plus nominal-VDDA scaling.
 */
drv_battery_adc_result_t drv_battery_adc_poll(uint32_t now, uint16_t *raw, uint16_t *millivolt)
{
    if (stage != ADC_STAGE_SAMPLING)
    {
        return stage == ADC_STAGE_FAULT ? DRV_BATTERY_ADC_FAULT : DRV_BATTERY_ADC_IDLE;
    }
    if ((ADC1->ISR & ADC_ISR_EOC) != 0U)
    {
        sample_raw = (uint16_t)(ADC1->DR & 0x0FFFU);
        *millivolt = (uint16_t)(((uint32_t)sample_raw * DRV_BATTERY_ADC_REFERENCE_MV * DRV_BATTERY_ADC_DIVIDER + 2047U) / 4095U);
        _adc_disable(now);
        *raw = sample_raw;
        return DRV_BATTERY_ADC_COMPLETE;
    }
    if ((uint32_t)(now - sample_tick) >= DRV_BATTERY_ADC_TIMEOUT_MS)
    {
        ADC1->CR |= ADC_CR_ADSTP;
        stage = ADC_STAGE_STOPPING;
        stage_tick = now;
        return DRV_BATTERY_ADC_TIMEOUT;
    }
    return DRV_BATTERY_ADC_PENDING;
}
