/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Restore HSI16 x 8 without depending on SysTick.
 */
#include "pqk_clock.h"

#define PQK_CLOCK_POLL_LIMIT 1000000UL

static uint8_t _clock_wait(volatile uint32_t *reg, uint32_t mask, uint32_t value)
{
    uint32_t remaining = PQK_CLOCK_POLL_LIMIT;
    while (remaining != 0U)
    {
        if ((*reg & mask) == value)
        {
            return 1U;
        }
        remaining--;
    }
    return 0U;
}

static void _clock_tick(void)
{
    SystemCoreClockUpdate();
    HAL_InitTick(TICK_INT_PRIORITY);
}

/**
 * @brief    Restore the run clock with a bounded HSI fallback.
 *
 * @return   One for 128 MHz, zero for a recorded clock failure.
 */
uint8_t pqk_clock_run(void)
{
    uint32_t cause = 1U;
    SysTick->CTRL = 0U;
    __HAL_FLASH_SET_LATENCY(FLASH_LATENCY_6);
    if (__HAL_FLASH_GET_LATENCY() != FLASH_LATENCY_6)
    {
        goto failed;
    }
    __HAL_RCC_HSI_ENABLE();
    if (_clock_wait(&RCC->CR, RCC_CR_HSIRDY, RCC_CR_HSIRDY) == 0U)
    {
        cause = 2U;
        goto failed;
    }
    __HAL_RCC_SYSCLK_CONFIG(RCC_SYSCLKSOURCE_HSI);
    if (_clock_wait(&RCC->CFGR, RCC_CFGR_SWS, RCC_SYSCLKSOURCE_STATUS_HSI) == 0U)
    {
        cause = 3U;
        goto failed;
    }
    __HAL_RCC_PLL_DISABLE();
    if (_clock_wait(&RCC->CR, RCC_CR_PLLRDY, 0U) == 0U)
    {
        cause = 4U;
        goto failed;
    }
    __HAL_RCC_HSI_CALIBRATIONVALUE_ADJUST(RCC_HSICALIBRATION_16MHz);
    MODIFY_REG(RCC->CFGR, RCC_CFGR_HPRE | RCC_CFGR_PPRE1 | RCC_CFGR_PPRE2, RCC_HCLK_DIV2);
    __HAL_RCC_PLL_CONFIG(RCC_PLLSOURCE_HSI, 8U);
    __HAL_RCC_PLL_ENABLE();
    if (_clock_wait(&RCC->CR, RCC_CR_PLLRDY, RCC_CR_PLLRDY) == 0U)
    {
        cause = 5U;
        goto failed;
    }
    __HAL_RCC_SYSCLK_CONFIG(RCC_SYSCLKSOURCE_PLLCLK);
    if (_clock_wait(&RCC->CFGR, RCC_CFGR_SWS, RCC_SYSCLKSOURCE_STATUS_PLLCLK) == 0U)
    {
        cause = 6U;
        goto failed;
    }
    _clock_tick();
    return 1U;

failed:
    /* Keep the conservative Flash latency at every fallback frequency. */
    __HAL_RCC_SYSCLK_CONFIG(RCC_SYSCLKSOURCE_HSI);
    if (_clock_wait(&RCC->CFGR, RCC_CFGR_SWS, RCC_SYSCLKSOURCE_STATUS_HSI) != 0U)
    {
        __HAL_RCC_PLL_DISABLE();
    }
    _clock_tick();
    pqk_error_record(PQK_ERROR_CLOCK, cause, 1U, cause != 1U);
    return 0U;
}
