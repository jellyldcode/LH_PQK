/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "drv_voice.h"
#include "drv_irq.h"

#define VOICE_TIMER_PSC (128U - 1U)
#define VOICE_HEADER_US 6000U
#define VOICE_LONG_US 3500U
#define VOICE_SHORT_US 1500U

static volatile bool busy;
static uint8_t value;
static uint8_t edge;

bool drv_voice_start(uint8_t command)
{
    if (busy)
    {
        return false;
    }
    __HAL_RCC_TIM6_CLK_ENABLE();
    TIM6->CR1 = TIM_CR1_URS;
    TIM6->DIER = 0U;
    TIM6->PSC = VOICE_TIMER_PSC;
    TIM6->ARR = VOICE_HEADER_US - 1U;
    TIM6->EGR = TIM_EGR_UG;
    TIM6->SR = 0U;
    NVIC_ClearPendingIRQ(TIM6_IRQn);
    NVIC_SetPriority(TIM6_IRQn, DRV_IRQ_PRIO_LOW);
    NVIC_EnableIRQ(TIM6_IRQn);
    value = command;
    edge = 0U;
    busy = true;
    GPIOA->BSRR = GPIO_PIN_15;
    TIM6->DIER = TIM_DIER_UIE;
    TIM6->CR1 = TIM_CR1_URS | TIM_CR1_CEN;
    return true;
}

bool drv_voice_busy(void)
{
    return busy;
}

void drv_voice_timer_isr(void)
{
    bool high;
    bool bit;

    if ((TIM6->SR & TIM_SR_UIF) == 0U)
    {
        return;
    }
    TIM6->SR = 0U;
    if (edge == 16U)
    {
        GPIOA->BSRR = (uint32_t)GPIO_PIN_15 << 16U;
        TIM6->DIER = 0U;
        TIM6->CR1 = 0U;
        NVIC_DisableIRQ(TIM6_IRQn);
        __HAL_RCC_TIM6_CLK_DISABLE();
        busy = false;
        return;
    }
    high = (edge & 1U) != 0U;
    bit = ((value >> (edge / 2U)) & 1U) != 0U;
    GPIOA->BSRR = high ? GPIO_PIN_15 : (uint32_t)GPIO_PIN_15 << 16U;
    TIM6->ARR = (high == bit ? VOICE_LONG_US : VOICE_SHORT_US) - 1U;
    edge++;
}
