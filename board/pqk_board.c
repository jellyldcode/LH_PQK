/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Establish safe latches before peripheral setup.
 */
#include "pqk_board.h"
#include <string.h>

static uint8_t sensor_power;
static uint8_t sensor_ready;
static uint32_t sensor_power_tick;
static pqk_board_inputs_t inputs;
static uint32_t input_tick[3];
static uint8_t input_candidate[3];

static uint8_t _board_debounce(uint8_t index, uint8_t raw, uint8_t *value, uint8_t *valid)
{
    uint32_t now = pqk_time_now();
    if (raw != input_candidate[index])
    {
        input_candidate[index] = raw;
        input_tick[index] = now;
        *valid = 0U;
    }
    if ((uint32_t)(now - input_tick[index]) >= 20U && (*valid == 0U || *value != raw))
    {
        *value = raw;
        *valid = 1U;
        return 1U;
    }
    return 0U;
}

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
    memset(&inputs, 0, sizeof(inputs));
    input_candidate[0] = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_0) == GPIO_PIN_RESET;
    input_candidate[1] = HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_3) == GPIO_PIN_RESET;
    input_candidate[2] = 0U;
    input_tick[0] = pqk_time_now();
    input_tick[1] = input_tick[0];
    input_tick[2] = input_tick[0];
}

/**
 * @brief    Select the existing board STOP2 pin states.
 */
void pqk_board_stop_io(void)
{
    pqk_board_pump_stop();
    pqk_board_charge_enable(0U);
    pqk_board_boost_enable(0U);
    pqk_board_led_low();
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
    pqk_board_pump_stop();
    pqk_board_charge_enable(0U);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_RESET);
    _board_gpio(GPIOA, GPIO_PIN_15, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
    pqk_board_sensor_power(0U);
}

/**
 * @brief    Apply one pump duty to the fixed 20 kHz PWM output.
 *
 * @param    duty_bp is the requested duty in basis points.
 *
 * @return   One when PWM was configured and enabled.
 */
uint8_t pqk_board_pump_pwm_set(uint16_t duty_bp)
{
    const uint32_t period = 6400U;
    GPIO_InitTypeDef gpio = { 0 };

    if (duty_bp == 0U || duty_bp > 10000U || SystemCoreClock != 128000000UL || HAL_RCC_GetPCLK1Freq() != 64000000UL)
    {
        return 0U;
    }
    __HAL_RCC_PWM1_CLK_ENABLE();
    if ((PWM1->CR1 & PWM_CR1_CEN) == 0U)
    {
        PWM1->PSC = 0U;
        PWM1->ARR = period - 1U;
        PWM1->CCR1 = 0U;
        PWM1->CMR = PWM_CMR_OC1M_1;
        PWM1->CER = PWM_CER_C1E;
        PWM1->EGR = PWM_EGR_UG;
        PWM1->BDTR = PWM_BDTR_MOE;
        PWM1->CR1 = PWM_CR1_CEN;
        gpio.Pin = GPIO_PIN_4;
        gpio.Mode = GPIO_MODE_AF_PP;
        gpio.Pull = GPIO_NOPULL;
        gpio.Speed = GPIO_SPEED_FREQ_HIGH;
        gpio.Alternate = GPIO_AF10_PWM1;
        HAL_GPIO_Init(GPIOA, &gpio);
    }
    uint32_t compare = (period * duty_bp) / 10000U;
    /* Preserve a nonzero request at the timer's finite 6400-count resolution. */
    PWM1->CCR1 = compare != 0U ? compare : 1U;
    return 1U;
}

/**
 * @brief    Stop pump PWM and force PA4 to a low GPIO output.
 */
void pqk_board_pump_stop(void)
{
    __HAL_RCC_PWM1_CLK_ENABLE();
    CLEAR_BIT(PWM1->CER, PWM_CER_C1E);
    CLEAR_BIT(PWM1->CR1, PWM_CR1_CEN);
    PWM1->CCR1 = 0U;
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_4, GPIO_PIN_RESET);
    _board_gpio(GPIOA, GPIO_PIN_4, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
    __HAL_RCC_PWM1_CLK_DISABLE();
}

/**
 * @brief    Set the active-high charge enable output.
 *
 * @param    enable requests charging when nonzero.
 */
void pqk_board_charge_enable(uint8_t enable)
{
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_3, enable != 0U ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

/**
 * @brief    Force the WS2812 data pin low as a GPIO output.
 */
void pqk_board_led_low(void)
{
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_7, GPIO_PIN_RESET);
    _board_gpio(GPIOA, GPIO_PIN_7, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, 0U);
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
 * @brief    Poll independently debounced input facts without product actions.
 */
void pqk_board_inputs_poll(void)
{
    uint8_t usb_raw = HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_3) == GPIO_PIN_RESET;
    inputs.tick = pqk_time_now();
    inputs.events = 0U;
    if (_board_debounce(0U, HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_0) == GPIO_PIN_RESET, &inputs.key_pressed, &inputs.key_valid) != 0U)
    {
        inputs.events |= PQK_INPUT_KEY_CHANGED;
    }
    if (_board_debounce(1U, usb_raw, &inputs.usb_present, &inputs.usb_valid) != 0U)
    {
        inputs.events |= PQK_INPUT_USB_CHANGED;
    }
    /* Never interpret PA5 during absence or USB contact bounce. */
    if (usb_raw == 0U || inputs.usb_valid == 0U || inputs.usb_present == 0U ||
        (uint32_t)(inputs.tick - input_tick[1]) < 20U)
    {
        inputs.charge_full_valid = 0U;
        inputs.charge_full = 0U;
        input_tick[2] = inputs.tick;
    }
    else if (_board_debounce(2U, HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_5) == GPIO_PIN_SET, &inputs.charge_full, &inputs.charge_full_valid) != 0U)
    {
        inputs.events |= PQK_INPUT_FULL_CHANGED;
    }
}

/**
 * @brief    Read the current input snapshot without consuming or renewing control.
 *
 * @return   The foreground-owned input facts.
 */
const pqk_board_inputs_t *pqk_board_inputs(void)
{
    return &inputs;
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

/**
 * @brief    Execute the resource-owned active-high boost enable.
 */
void pqk_board_boost_enable(uint8_t enable)
{
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_2, enable != 0U ? GPIO_PIN_SET : GPIO_PIN_RESET);
}
