/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "drv_pwm.h"
#include "py32f4xx_hal.h"

#define PUMP_PERIOD_TICKS (128000000U / 20000U)

static bool enabled;

void drv_pwm_pump(uint8_t duty)
{
    GPIO_InitTypeDef pin = {0};

    pin.Pin = GPIO_PIN_4;
    pin.Mode = GPIO_MODE_OUTPUT_PP;
    pin.Speed = GPIO_SPEED_FREQ_LOW;
    if (duty == 0U)
    {
        if (enabled)
        {
            GPIOA->BSRR = (uint32_t)GPIO_PIN_4 << 16U;
            HAL_GPIO_Init(GPIOA, &pin);
            PWM1->CER = 0U;
            PWM1->BDTR = 0U;
            PWM1->CR1 = 0U;
            __HAL_RCC_PWM1_CLK_DISABLE();
            enabled = false;
        }
        return;
    }
    if (duty > 100U)
    {
        return;
    }
    if (!enabled)
    {
        __HAL_RCC_PWM1_CLK_ENABLE();
        PWM1->CR1 = PWM_CR1_ARPE;
        PWM1->PSC = 0U;
        PWM1->ARR = PUMP_PERIOD_TICKS - 1U;
        PWM1->CMR = PWM_CMR_OC1M_1 | PWM_CMR_OC1PE;
        PWM1->CCR1 = PUMP_PERIOD_TICKS * duty / 100U;
        PWM1->EGR = PWM_EGR_UG;
        PWM1->CER = PWM_CER_C1E;
        PWM1->BDTR = PWM_BDTR_MOE;
        pin.Mode = GPIO_MODE_AF_PP;
        pin.Alternate = GPIO_AF10_PWM1;
        HAL_GPIO_Init(GPIOA, &pin);
        PWM1->CR1 |= PWM_CR1_CEN;
        enabled = true;
    }
    else
    {
        PWM1->CCR1 = PUMP_PERIOD_TICKS * duty / 100U;
    }
}
