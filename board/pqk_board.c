/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Establish safe latches before peripheral setup.
 */
#include "pqk_board.h"

static uint8_t sensor_power;
static uint8_t sensor_ready;
static uint32_t sensor_power_tick;

static void _board_gpio(GPIO_TypeDef *port, uint32_t pins, uint32_t mode, uint32_t pull, uint32_t alternate)
{
    GPIO_InitTypeDef gpio = { 0 };
    gpio.Pin = pins;
    gpio.Mode = mode;
    gpio.Pull = pull;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = alternate;
    HAL_GPIO_Init(port, &gpio);
}

/**
 * @brief    Establish safety before any fallible clock or device setup.
 */
void pqk_board_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_SYSCFG_CLK_ENABLE();
    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_4 | GPIO_PIN_7 | GPIO_PIN_15, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_2 | GPIO_PIN_3, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_5, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_5, GPIO_PIN_RESET);
    _board_gpio(GPIOA, GPIO_PIN_4 | GPIO_PIN_7 | GPIO_PIN_15, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
    _board_gpio(GPIOC, GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_5, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
    _board_gpio(GPIOB, GPIO_PIN_5, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
    _board_gpio(GPIOA, GPIO_PIN_0 | GPIO_PIN_1, GPIO_MODE_ANALOG, GPIO_NOPULL, 0U);
    _board_gpio(GPIOA, GPIO_PIN_5, GPIO_MODE_INPUT, GPIO_PULLUP, 0U);
    _board_gpio(GPIOC, GPIO_PIN_4, GPIO_MODE_INPUT, GPIO_PULLUP, 0U);
    _board_gpio(GPIOB, GPIO_PIN_4, GPIO_MODE_INPUT, GPIO_NOPULL, 0U);
    _board_gpio(GPIOD, GPIO_PIN_6 | GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9, GPIO_MODE_INPUT, GPIO_NOPULL, 0U);
    _board_gpio(GPIOB, GPIO_PIN_0, GPIO_MODE_IT_FALLING, GPIO_PULLUP, 0U);
    _board_gpio(GPIOA, GPIO_PIN_3, GPIO_MODE_IT_FALLING, GPIO_PULLUP, 0U);
    _board_gpio(GPIOB, GPIO_PIN_10, GPIO_MODE_IT_FALLING, GPIO_PULLUP, 0U);
    CLEAR_BIT(EXTI->IMR, GPIO_PIN_4 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10);
    CLEAR_BIT(EXTI->EMR, GPIO_PIN_4 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10);
    CLEAR_BIT(EXTI->RTSR, GPIO_PIN_4 | GPIO_PIN_8 | GPIO_PIN_9);
    CLEAR_BIT(EXTI->FTSR, GPIO_PIN_4 | GPIO_PIN_8 | GPIO_PIN_9);
    HAL_NVIC_SetPriority(EXTI0_IRQn, 2U, 0U);
    HAL_NVIC_SetPriority(EXTI3_IRQn, 2U, 0U);
    HAL_NVIC_SetPriority(EXTI15_10_IRQn, 3U, 0U);
    HAL_NVIC_EnableIRQ(EXTI0_IRQn);
    HAL_NVIC_EnableIRQ(EXTI3_IRQn);
    HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);
    pqk_board_i2c1_pins(0U);
}

/**
 * @brief    Select the existing board STOP2 pin states.
 */
void pqk_board_stop_io(void)
{
    pqk_board_sensor_power(0U);
    _board_gpio(GPIOB, GPIO_PIN_5, GPIO_MODE_INPUT, GPIO_NOPULL, 0U);
    _board_gpio(GPIOA, GPIO_PIN_15, GPIO_MODE_INPUT, GPIO_NOPULL, 0U);
    pqk_board_i2c1_pins(0U);
}

/**
 * @brief    Restore safe outputs without replaying previous commands.
 */
void pqk_board_run_io(void)
{
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_RESET);
    _board_gpio(GPIOA, GPIO_PIN_15, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
    pqk_board_sensor_power(0U);
}

/**
 * @brief    Switch the SWD pins at the STOP2 boundary.
 *
 * @param    enable selects AF0 when nonzero and analog mode otherwise.
 */
void pqk_board_swd(uint8_t enable)
{
    if (enable != 0U)
    {
        _board_gpio(GPIOA, GPIO_PIN_13, GPIO_MODE_AF_PP, GPIO_PULLUP, GPIO_AF0_SWJ);
        _board_gpio(GPIOA, GPIO_PIN_14, GPIO_MODE_AF_PP, GPIO_PULLDOWN, GPIO_AF0_SWJ);
    }
    else
    {
        HAL_DBGMCU_DisableDBGStopMode();
        HAL_DBGMCU_DisableDBGSleepMode();
#if defined(PWR_STANDBY_SURPORT)
        HAL_DBGMCU_DisableDBGStandbyMode();
#endif
        CLEAR_BIT(CoreDebug->DEMCR, CoreDebug_DEMCR_TRCENA_Msk);
        DWT->CTRL = 0U;
        _board_gpio(GPIOA, GPIO_PIN_13 | GPIO_PIN_14, GPIO_MODE_ANALOG, GPIO_NOPULL, 0U);
    }
}

/**
 * @brief    Read asserted interactive wake inputs.
 *
 * @return   A bit mask containing the key and USB sources.
 */
uint32_t pqk_board_interaction(void)
{
    uint32_t events = 0U;
    if (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_0) == GPIO_PIN_RESET)
    {
        events |= PQK_WAKE_KEY;
    }
    if (HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_3) == GPIO_PIN_RESET)
    {
        events |= PQK_WAKE_USB;
    }
    return events;
}

/**
 * @brief    Read the active low RTC interrupt level.
 *
 * @return   One when PB10 is low.
 */
uint8_t pqk_board_rtc_low(void)
{
    return HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_10) == GPIO_PIN_RESET;
}

/**
 * @brief    Isolate a faulty RTC wake source without touching shared sources.
 *
 * @param    enable enables EXTI10 only when nonzero.
 */
void pqk_board_rtc_irq(uint8_t enable)
{
    if (enable != 0U)
    {
        SET_BIT(EXTI->IMR, GPIO_PIN_10);
    }
    else
    {
        CLEAR_BIT(EXTI->IMR, GPIO_PIN_10);
    }
}

/**
 * @brief    Select I2C1 alternate function or release both lines.
 *
 * @param    enable selects AF8 when nonzero.
 */
void pqk_board_i2c1_pins(uint8_t enable)
{
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_0 | GPIO_PIN_1, GPIO_PIN_SET);
    _board_gpio(GPIOC, GPIO_PIN_0 | GPIO_PIN_1, enable != 0U ? GPIO_MODE_AF_OD : GPIO_MODE_OUTPUT_OD, GPIO_PULLUP, GPIO_AF8_I2C1);
}

/**
 * @brief    Apply the common NFC and M68 power state.
 *
 * @param    enable requests both supplies on when nonzero.
 */
void pqk_board_sensor_power(uint8_t enable)
{
    if (enable != 0U && sensor_power == 0U)
    {
        HAL_GPIO_WritePin(GPIOB, GPIO_PIN_5, GPIO_PIN_SET);
        _board_gpio(GPIOB, GPIO_PIN_5, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
        HAL_GPIO_WritePin(GPIOC, GPIO_PIN_5, GPIO_PIN_RESET);
        sensor_power_tick = pqk_time_now();
        sensor_power = 1U;
        sensor_ready = 0U;
    }
    else if (enable == 0U)
    {
        _board_gpio(GPIOD, GPIO_PIN_6 | GPIO_PIN_7, GPIO_MODE_INPUT, GPIO_NOPULL, 0U);
        HAL_GPIO_WritePin(GPIOC, GPIO_PIN_5, GPIO_PIN_SET);
        HAL_GPIO_WritePin(GPIOB, GPIO_PIN_5, GPIO_PIN_RESET);
        _board_gpio(GPIOB, GPIO_PIN_5, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
        sensor_power = 0U;
        sensor_ready = 0U;
    }
}

/**
 * @brief    Check the nonblocking common power stabilization delay.
 *
 * @return   One after 150 running milliseconds with both supplies on.
 */
uint8_t pqk_board_sensor_ready(void)
{
    if (sensor_power != 0U && sensor_ready == 0U && pqk_time_elapsed(sensor_power_tick, 150U) != 0U)
    {
        sensor_ready = 1U;
    }
    return sensor_power != 0U && sensor_ready != 0U;
}

/**
 * @brief    Read the existing sensor power state without changing it.
 *
 * @return   One when the common sensor supply is enabled.
 */
uint8_t pqk_board_sensor_is_on(void)
{
    return sensor_power;
}
