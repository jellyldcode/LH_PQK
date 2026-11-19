/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Preserve EXTI facts across the final WFI window.
 */
#include "pqk_stop.h"
#include "pqk_board.h"
#include "pqk_clock.h"

/**
 * @brief    Consume only the selected EXTI source in interrupt context.
 *
 * @param    pin is the EXTI line mask.
 * @param    event is its runtime notification bit.
 */
void pqk_stop_exti_irq(uint32_t pin, uint32_t event)
{
    if ((EXTI->PR & EXTI->IMR & pin) != 0U)
    {
        __HAL_GPIO_EXTI_CLEAR_IT(pin);
        pqk_event_post_isr(event);
    }
}

static uint8_t _stop_pending(void)
{
    uint32_t wake_lines = GPIO_PIN_0 | GPIO_PIN_3 | GPIO_PIN_10;
    return pqk_event_pending() != 0U || pqk_board_interaction() != 0U ||
           ((EXTI->IMR & GPIO_PIN_10) != 0U && pqk_board_rtc_low() != 0U) ||
           (EXTI->PR & EXTI->IMR & wake_lines) != 0U ||
           (SCB->ICSR & SCB_ICSR_ISRPENDING_Msk) != 0U;
}

/**
 * @brief    Enter STOP2 after an atomic final check and restore before IRQs.
 *
 * @return   One when WFI was executed, zero when admission was canceled.
 */
uint8_t pqk_stop_enter(void)
{
    uint32_t key = pqk_irq_lock();
    uint32_t events = 0U;
    uint8_t slept = 0U;
    if (key != 0U)
    {
        pqk_irq_unlock(key);
        return 0U;
    }
    SysTick->CTRL = 0U;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    if (_stop_pending() == 0U)
    {
        pqk_board_stop_io();
        pqk_board_swd(0U);
        if (_stop_pending() == 0U)
        {
            __DSB();
            /* A newly pending enabled IRQ wakes WFI even while PRIMASK is set. */
            HAL_PWREx_EnterSTOP2Mode(PWR_STOPENTRY_WFI);
            __ISB();
            slept = 1U;
            if ((EXTI->PR & GPIO_PIN_0) != 0U)
            {
                events |= PQK_WAKE_KEY;
            }
            if ((EXTI->PR & GPIO_PIN_3) != 0U)
            {
                events |= PQK_WAKE_USB;
            }
            if ((EXTI->PR & EXTI->IMR & GPIO_PIN_10) != 0U)
            {
                events |= PQK_WAKE_RTC;
            }
            /* Preserve multiple simultaneous sources; do not clear other lines. */
            pqk_stop_exti_irq(GPIO_PIN_0, PQK_WAKE_KEY);
            pqk_stop_exti_irq(GPIO_PIN_3, PQK_WAKE_USB);
            pqk_stop_exti_irq(GPIO_PIN_10, PQK_WAKE_RTC);
            if (events == 0U)
            {
                pqk_event_post_isr(PQK_WAKE_OTHER);
            }
            pqk_clock_run();
        }
    }
    pqk_board_swd(1U);
    pqk_board_run_io();
    /* Neither HAL_Init nor an assignment to uwTick occurs on wake. */
    if (slept == 0U)
    {
        HAL_InitTick(TICK_INT_PRIORITY);
    }
    pqk_irq_unlock(key);
    return slept;
}
