#include "drv_gpio.h"
#include "drv_irq.h"
#include "py32f4xx_hal.h"

#define KEY_PORT GPIOB
#define KEY_PIN  GPIO_PIN_0 /* 按下为低 */
#define USB_PORT GPIOA
#define USB_PIN  GPIO_PIN_3 /* USB 插入为低 */
#define IMU_INT_PORT GPIOD
#define IMU_INT_PIN  GPIO_PIN_9 /* GS_INT1，数据就绪为高 */

static volatile uint8_t wake_source;
static volatile uint32_t nfc_edge_at;

static void pins_set(GPIO_TypeDef *port, uint32_t pins, uint32_t mode, uint32_t pull)
{
    GPIO_InitTypeDef gpio = { 0 };

    gpio.Pin = pins;
    gpio.Mode = mode;
    gpio.Pull = pull;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(port, &gpio);
}

static void _gpio_outputs_low(void)
{
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_4 | GPIO_PIN_7, GPIO_PIN_RESET);
    pins_set(GPIOA, GPIO_PIN_4 | GPIO_PIN_7, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL);
}

static void voice_pin_low(void)
{
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_RESET);
    pins_set(GPIOA, GPIO_PIN_15, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL);
}

/* Configure idle signals before enabling peripheral clocks. */
void drv_gpio_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();

    voice_pin_low();
    _gpio_outputs_low();

    /* NFC_INT、NFC_PWR、I2C2：电源组未开，输入、无上下拉。PB4 借此去掉复位时的 NJTRST 上拉 */
    pins_set(GPIOB, GPIO_PIN_4 | GPIO_PIN_5, GPIO_MODE_INPUT, GPIO_NOPULL);
    pins_set(GPIOD, GPIO_PIN_6 | GPIO_PIN_7, GPIO_MODE_INPUT, GPIO_NOPULL);

    /* I2C1 未启用：PC0/PC1 开漏输出高，I2C1 时钟保持关闭 */
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_0 | GPIO_PIN_1, GPIO_PIN_SET);
    pins_set(GPIOC, GPIO_PIN_0 | GPIO_PIN_1, GPIO_MODE_OUTPUT_OD, GPIO_PULLUP);

    /* RTC_INT：输入上拉。EXTI8、EXTI9、EXTI10 复位后就是关闭的；
       EXTI9 只在六轴采样期间由 drv_gpio_imu_int_enable() 打开，PD8、PD9 平时保持模拟态 */
    pins_set(GPIOB, GPIO_PIN_10, GPIO_MODE_INPUT, GPIO_PULLUP);

    drv_gpio_sensor_power(false);
    drv_gpio_boost(false);
    drv_gpio_charge(false);
    pins_set(GPIOA, GPIO_PIN_5, GPIO_MODE_INPUT, GPIO_PULLUP);

    /* KEY、USB_DET：上拉输入，下降沿 EXTI，只用于 STOP2 唤醒。
       优先级用低的一级，与 SysTick 相同；唤醒不依赖优先级 */
    pins_set(KEY_PORT, KEY_PIN, GPIO_MODE_IT_FALLING, GPIO_PULLUP);
    pins_set(USB_PORT, USB_PIN, GPIO_MODE_IT_FALLING, GPIO_PULLUP);
    HAL_NVIC_SetPriority(EXTI0_IRQn, TICK_INT_PRIORITY, 0U);
    HAL_NVIC_EnableIRQ(EXTI0_IRQn);
    HAL_NVIC_SetPriority(EXTI3_IRQn, TICK_INT_PRIORITY, 0U);
    HAL_NVIC_EnableIRQ(EXTI3_IRQn);
}

bool drv_gpio_key_down(void)
{
    return HAL_GPIO_ReadPin(KEY_PORT, KEY_PIN) == GPIO_PIN_RESET;
}

bool drv_gpio_usb_in(void)
{
    return HAL_GPIO_ReadPin(USB_PORT, USB_PIN) == GPIO_PIN_RESET;
}

void drv_gpio_stop2_enter(void)
{
    __HAL_GPIO_EXTI_CLEAR_IT(KEY_PIN | USB_PIN);
    NVIC_ClearPendingIRQ(EXTI0_IRQn);
    NVIC_ClearPendingIRQ(EXTI3_IRQn);
    wake_source = 0U;

    pins_set(GPIOA, GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_7, GPIO_MODE_ANALOG, GPIO_NOPULL);
    pins_set(GPIOC, GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_5, GPIO_MODE_ANALOG, GPIO_NOPULL);

    /* 调试线拔掉后 SWD 脚不能留着上下拉，改成模拟。PA15 改成输入 */
    pins_set(GPIOA, GPIO_PIN_13 | GPIO_PIN_14, GPIO_MODE_ANALOG, GPIO_NOPULL);
    pins_set(GPIOA, GPIO_PIN_15, GPIO_MODE_INPUT, GPIO_NOPULL);
}

void drv_gpio_stop2_exit(void)
{
    GPIO_InitTypeDef gpio = { 0 };

    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF0_SWJ;
    gpio.Pin = GPIO_PIN_13; /* SWDIO，上拉 */
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA, &gpio);
    gpio.Pin = GPIO_PIN_14; /* SWCLK，下拉 */
    gpio.Pull = GPIO_PULLDOWN;
    HAL_GPIO_Init(GPIOA, &gpio);

    voice_pin_low();
    _gpio_outputs_low();
    drv_gpio_sensor_power(false);
    drv_gpio_boost(false);
    drv_gpio_charge(false);
    pins_set(GPIOA, GPIO_PIN_5, GPIO_MODE_INPUT, GPIO_PULLUP);
}

uint8_t drv_gpio_wake_source(void)
{
    return wake_source;
}

void drv_gpio_wake_isr(uint8_t source)
{
    __HAL_GPIO_EXTI_CLEAR_IT((source == DRV_GPIO_WAKE_KEY) ? KEY_PIN : USB_PIN);
    wake_source |= source;
}

void drv_gpio_imu_int_enable(bool on)
{
    if (on)
    {
        pins_set(IMU_INT_PORT, IMU_INT_PIN, GPIO_MODE_IT_RISING, GPIO_NOPULL);
        __HAL_GPIO_EXTI_CLEAR_IT(IMU_INT_PIN);
        NVIC_ClearPendingIRQ(EXTI9_5_IRQn);
        HAL_NVIC_SetPriority(EXTI9_5_IRQn, DRV_IRQ_PRIO_HIGH, 0U);
        HAL_NVIC_EnableIRQ(EXTI9_5_IRQn);
    }
    else
    {
        /* EXTI5～EXTI9 里只用了这一条线，可以整个关掉 */
        HAL_NVIC_DisableIRQ(EXTI9_5_IRQn);
        HAL_GPIO_DeInit(IMU_INT_PORT, IMU_INT_PIN);
    }
}

bool drv_gpio_imu_int_high(void)
{
    return HAL_GPIO_ReadPin(IMU_INT_PORT, IMU_INT_PIN) == GPIO_PIN_SET;
}

bool drv_gpio_imu_int_take(void)
{
    if (__HAL_GPIO_EXTI_GET_IT(IMU_INT_PIN) == 0U)
    {
        return false;
    }
    __HAL_GPIO_EXTI_CLEAR_IT(IMU_INT_PIN);
    return true;
}

void drv_gpio_sensor_power(bool on)
{
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_5, on ? GPIO_PIN_RESET : GPIO_PIN_SET);
    pins_set(GPIOC, GPIO_PIN_5, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_5, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
    pins_set(GPIOB, GPIO_PIN_5, on ? GPIO_MODE_OUTPUT_PP : GPIO_MODE_INPUT, GPIO_NOPULL);
}

void drv_gpio_boost(bool on)
{
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_2, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
    pins_set(GPIOC, GPIO_PIN_2, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL);
}

void drv_gpio_charge(bool on)
{
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_3, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
    pins_set(GPIOC, GPIO_PIN_3, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL);
}

bool drv_gpio_charge_done(void)
{
    return HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_5) == GPIO_PIN_SET;
}

void drv_gpio_nfc_detect(bool on)
{
    NVIC_DisableIRQ(EXTI4_IRQn);
    HAL_GPIO_DeInit(GPIOB, GPIO_PIN_4);
    if (on)
    {
        pins_set(GPIOB, GPIO_PIN_4, GPIO_MODE_IT_RISING_FALLING, GPIO_PULLUP);
    }
    else
    {
        pins_set(GPIOB, GPIO_PIN_4, GPIO_MODE_INPUT, GPIO_NOPULL);
    }
    __HAL_GPIO_EXTI_CLEAR_IT(GPIO_PIN_4);
    NVIC_ClearPendingIRQ(EXTI4_IRQn);
    nfc_edge_at = HAL_GetTick();
    if (on)
    {
        NVIC_SetPriority(EXTI4_IRQn, DRV_IRQ_PRIO_LOW);
        NVIC_EnableIRQ(EXTI4_IRQn);
    }
}

uint32_t drv_gpio_nfc_edge(void)
{
    return nfc_edge_at;
}

bool drv_gpio_nfc_field(void)
{
    return HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_4) == GPIO_PIN_RESET;
}

void drv_gpio_nfc_isr(void)
{
    __HAL_GPIO_EXTI_CLEAR_IT(GPIO_PIN_4);
    nfc_edge_at = HAL_GetTick();
}
