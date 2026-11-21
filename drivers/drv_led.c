/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add fixed-buffer six-pixel WS2812 service.
 */
#include "drv_led.h"
#include "pqk_board.h"
#include "py32f410_hal_dma.h"
#include <string.h>

#define LED_COUNT           6U
#define LED_BYTES           (LED_COUNT * 3U)
#define LED_SPI_BYTES       (LED_COUNT * 24U * 5U / 8U)
#define LED_REFRESH_MS      40U
#define LED_LATCH_MS        1U
#define LED_DMA_MAP_SPI1_TX DMA_CHANNEL_MAP_SPI1_TX

typedef enum
{
    LED_STATE_IDLE,
    LED_STATE_DMA,
    LED_STATE_LATCH
} drv_led_state_t;

static DMA_HandleTypeDef dma_led;
static drv_led_status_t led;
static uint8_t initialized;
static volatile uint8_t dma_done;
static volatile uint8_t dma_failed;
static uint8_t latch_frame_valid;
static uint8_t force_black;
static uint8_t frame_rgb[LED_BYTES];
static uint8_t encoded[LED_SPI_BYTES];
static uint8_t transition_from[LED_BYTES];
static uint8_t transition_to[LED_BYTES];
static uint32_t transition_start;
static uint32_t last_refresh;
static uint32_t latch_tick;
static uint16_t transition_ms;
static uint8_t state;
static uint32_t frame_revision;
static uint32_t operation_deadline;

static void _led_dma_complete(DMA_HandleTypeDef *handle)
{
    (void)handle;
    dma_done = 1U;
}

static void _led_dma_error(DMA_HandleTypeDef *handle)
{
    (void)handle;
    dma_failed = 1U;
}

static void _led_encode(void)
{
    uint16_t out_bit = 0U;
    memset(encoded, 0, sizeof(encoded));
    for (uint8_t pixel = 0U; pixel < LED_COUNT; pixel++)
    {
        const uint8_t order[3] = { 1U, 0U, 2U };
        for (uint8_t color = 0U; color < 3U; color++)
        {
            uint8_t value = frame_rgb[pixel * 3U + order[color]];
            for (uint8_t bit = 0U; bit < 8U; bit++)
            {
                uint8_t symbol = (value & 0x80U) != 0U ? 0x1CU : 0x18U;
                for (uint8_t symbol_bit = 0U; symbol_bit < 5U; symbol_bit++)
                {
                    if ((symbol & (1U << (4U - symbol_bit))) != 0U)
                    {
                        encoded[out_bit >> 3] |= (uint8_t)(1U << (7U - (out_bit & 7U)));
                    }
                    out_bit++;
                }
                value <<= 1;
            }
        }
    }
}

static uint8_t _led_spi_init(void)
{
    GPIO_InitTypeDef gpio = { 0 };
    __HAL_RCC_DMA1_CLK_ENABLE();
    __HAL_RCC_SPI1_CLK_ENABLE();
    gpio.Pin = GPIO_PIN_7;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    gpio.Alternate = GPIO_AF1_SPI1;
    HAL_GPIO_Init(GPIOA, &gpio);

    SPI1->CR1 = 0U;
    SPI1->CR2 = 0U;
    SPI1->CR1 = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI | SPI_CR1_BIDIMODE |
                SPI_CR1_BIDIOE | SPI_CR1_BR_2;
    SPI1->CR2 = 0U;

    memset(&dma_led, 0, sizeof(dma_led));
    dma_led.Instance = DMA1_Channel1;
    dma_led.Init.Direction = DMA_MEMORY_TO_PERIPH;
    dma_led.Init.PeriphInc = DMA_PADDR_FIX;
    dma_led.Init.MemInc = DMA_MADDR_INC;
    dma_led.Init.PeriphDataAlignment = DMA_PDATAALIGN_BYTE;
    dma_led.Init.MemDataAlignment = DMA_MDATAALIGN_BYTE;
    dma_led.Init.Mode = DMA_NORMAL;
    dma_led.Init.Priority = DMA_PRIORITY_3;
    dma_led.Init.PeriphReload = DMA_PRELOAD_DISABLE;
    dma_led.Init.MemReload = DMA_MRELOAD_DISABLE;
    dma_led.Init.BlockLen = 0U;
    dma_led.Init.TransMode = DMA_TRANSFER_SINGLE;
    dma_led.Init.ArbMode = DMA_ARB_FAST;
    dma_led.Init.BTCSuspend = DMA_BTC_SUSPEND_DISABLE;
    if (HAL_DMA_Init(&dma_led) != HAL_OK)
    {
        return 0U;
    }
    HAL_DMA_ChannelMap(&dma_led, LED_DMA_MAP_SPI1_TX);
    dma_led.XferCpltCallback = _led_dma_complete;
    dma_led.XferErrorCallback = _led_dma_error;
    HAL_NVIC_SetPriority(DMA1_Channel1_IRQn, 2U, 0U);
    HAL_NVIC_EnableIRQ(DMA1_Channel1_IRQn);
    initialized = 1U;
    return 1U;
}

static uint8_t _led_start_frame(uint32_t now)
{
    _led_encode();
    dma_done = 0U;
    dma_failed = 0U;
    frame_revision = led.generation;
    if (HAL_DMA_Start_IT(&dma_led, (uint32_t)encoded, (uint32_t)&SPI1->DR, LED_SPI_BYTES) != HAL_OK)
    {
        return 0U;
    }
    SPI1->CR1 |= SPI_CR1_SPE;
    SPI1->CR2 |= SPI_CR2_TXDMAEN;
    state = LED_STATE_DMA;
    led.busy = 1U;
    last_refresh = now;
    return 1U;
}

static void _led_abort(uint32_t now)
{
    if (initialized != 0U)
    {
        HAL_NVIC_DisableIRQ(DMA1_Channel1_IRQn);
        SPI1->CR2 &= ~SPI_CR2_TXDMAEN;
        SPI1->CR1 &= ~SPI_CR1_SPE;
        HAL_DMA_DeInit(&dma_led);
        NVIC_ClearPendingIRQ(DMA1_Channel1_IRQn);
        __HAL_RCC_SPI1_FORCE_RESET();
        __HAL_RCC_SPI1_RELEASE_RESET();
        __HAL_RCC_SPI1_CLK_DISABLE();
        initialized = 0U;
    }
    pqk_board_led_low();
    dma_done = 0U;
    dma_failed = 0U;
    latch_frame_valid = 0U;
    latch_tick = now;
    state = LED_STATE_LATCH;
}

/**
 * @brief    Reset desired/output facts without starting clocks or using RAM queues.
 */
void drv_led_init(void)
{
    memset(&led, 0, sizeof(led));
    memset(transition_from, 0, sizeof(transition_from));
    memset(transition_to, 0, sizeof(transition_to));
    initialized = 0U;
    state = LED_STATE_IDLE;
    force_black = 0U;
    pqk_board_led_low();
}

/**
 * @brief    Merge one single-pixel or broadcast target and its transition.
 */
uint16_t drv_led_set(uint8_t led_id, const uint8_t rgb[3], uint8_t requested_brightness, uint16_t requested_transition, uint32_t generation, uint32_t now)
{
    if (led_id > LED_COUNT || requested_brightness > 100U || requested_transition > 10000U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    if (led.fault != 0U)
    {
        return PQK_ERR_CAPABILITY_UNAVAILABLE;
    }
    led.owner_generation = generation;
    led.generation++;
    force_black = 0U;
    transition_ms = requested_transition;
    transition_start = now;
    memcpy(transition_from, led.sent_rgb, LED_BYTES);
    memcpy(transition_to, led.target_rgb, LED_BYTES);
    for (uint8_t pixel = 0U; pixel < LED_COUNT; pixel++)
    {
        if (led_id == 0U || led_id == pixel + 1U)
        {
            for (uint8_t color = 0U; color < 3U; color++)
            {
                transition_to[pixel * 3U + color] = (uint8_t)(((uint16_t)rgb[color] * requested_brightness) / 100U);
            }
        }
    }
    memcpy(led.target_rgb, transition_to, LED_BYTES);
    led.busy = 1U;
    operation_deadline = now + requested_transition + 150U;
    last_refresh = now - LED_REFRESH_MS;
    return 0U;
}

/**
 * @brief    Discard prior intent and prioritize a black frame for revocation.
 */
void drv_led_stop(uint32_t generation, uint32_t now)
{
    led.owner_generation = generation;
    led.generation++;
    force_black = 1U;
    operation_deadline = now + 100U;
    transition_ms = 0U;
    transition_start = now;
    memset(transition_to, 0, LED_BYTES);
    memset(led.target_rgb, 0, LED_BYTES);
    led.busy = 1U;
    if (state == LED_STATE_DMA)
    {
        _led_abort(now);
    }
    last_refresh = now - LED_REFRESH_MS;
}

/**
 * @brief    Poll DMA completion, transition interpolation, and WS2812 reset latch.
 */
void drv_led_poll(uint32_t now)
{
    if (led.busy != 0U && (int32_t)(now - operation_deadline) >= 0)
    {
        led.fault = 1U;
        _led_abort(now);
        memset(led.target_rgb, 0, LED_BYTES);
        memset(transition_to, 0, LED_BYTES);
        return;
    }
    if (state == LED_STATE_DMA)
    {
        if (dma_failed != 0U || (uint32_t)(now - last_refresh) >= 10U)
        {
            led.fault = 1U;
            led.valid = 0U;
            _led_abort(now);
            return;
        }
        if (dma_done == 0U || (SPI1->SR & (SPI_SR_BSY | SPI_SR_FTLVL)) != 0U)
        {
            return;
        }
        SPI1->CR2 &= ~SPI_CR2_TXDMAEN;
        SPI1->CR1 &= ~SPI_CR1_SPE;
        pqk_board_led_low();
        latch_tick = now;
        latch_frame_valid = 1U;
        state = LED_STATE_LATCH;
    }
    if (state == LED_STATE_LATCH)
    {
        if ((uint32_t)(now - latch_tick) < LED_LATCH_MS)
        {
            return;
        }
        if (latch_frame_valid != 0U)
        {
            memcpy(led.sent_rgb, frame_rgb, LED_BYTES);
            led.transmitted_tick = now;
            led.valid = 1U;
            if (frame_revision == led.generation && memcmp(frame_rgb, led.target_rgb, LED_BYTES) == 0)
            {
                led.completed_generation = frame_revision;
                led.busy = 0U;
                force_black = 0U;
            }
        }
        state = LED_STATE_IDLE;
        latch_frame_valid = 0U;
    }
    if (led.busy == 0U)
    {
        return;
    }
    if ((uint32_t)(now - last_refresh) < LED_REFRESH_MS && force_black == 0U)
    {
        return;
    }
    uint32_t elapsed = now - transition_start;
    for (uint8_t i = 0U; i < LED_BYTES; i++)
    {
        int32_t delta = (int32_t)transition_to[i] - transition_from[i];
        frame_rgb[i] = transition_to[i];
        if (transition_ms != 0U && elapsed < transition_ms)
        {
            frame_rgb[i] = (uint8_t)((int32_t)transition_from[i] + delta * (int32_t)elapsed / transition_ms);
        }
    }
    if (initialized == 0U && _led_spi_init() == 0U)
    {
        led.fault = 1U;
        return;
    }
    GPIO_InitTypeDef gpio = { 0 };
    gpio.Pin = GPIO_PIN_7;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    gpio.Alternate = GPIO_AF1_SPI1;
    HAL_GPIO_Init(GPIOA, &gpio);
    if (_led_start_frame(now) == 0U)
    {
        led.fault = 1U;
        _led_abort(now);
    }
}

/**
 * @brief    Report pending transmission, latch, or prioritized black frame.
 */
uint8_t drv_led_active(void)
{
    return state != LED_STATE_IDLE || led.busy != 0U || force_black != 0U;
}

/* Cancel the transition while retaining the last completed MCU frame. */
void drv_led_cancel(uint32_t now)
{
    if (state == LED_STATE_DMA)
    {
        _led_abort(now);
    }
    memcpy(led.target_rgb, led.sent_rgb, LED_BYTES);
    memcpy(transition_to, led.sent_rgb, LED_BYTES);
    memcpy(transition_from, led.sent_rgb, LED_BYTES);
    transition_ms = 0U;
    led.generation++;
    led.busy = 1U;
    operation_deadline = now + 100U;
    last_refresh = now - LED_REFRESH_MS;
}

/* Zone-to-window mapping from the single board mapping table. */
uint8_t drv_led_zone_id(uint8_t zone)
{
    static const uint8_t zone_to_led[6] = { 4U, 6U, 1U, 3U, 2U, 5U };
    return zone >= 1U && zone <= 6U ? zone_to_led[zone - 1U] : 0U;
}

/**
 * @brief    Disable SPI and DMA after a black frame has completed its latch.
 */
void drv_led_shutdown(void)
{
    if (initialized != 0U && drv_led_active() == 0U)
    {
        SPI1->CR2 &= ~SPI_CR2_TXDMAEN;
        SPI1->CR1 &= ~SPI_CR1_SPE;
        dma_led.Instance->CCR &= ~DMA_CCR_EN;
        HAL_DMA_DeInit(&dma_led);
        __HAL_RCC_SPI1_CLK_DISABLE();
        HAL_NVIC_DisableIRQ(DMA1_Channel1_IRQn);
        initialized = 0U;
        pqk_board_led_low();
    }
}

/**
 * @brief    Read target and last MCU-transmitted RGB facts.
 */
const drv_led_status_t *drv_led_status(void)
{
    return &led;
}

/**
 * @brief    Dispatch the DMA1 channel 1 interrupt to the HAL callback.
 */
void drv_led_dma_irq(void)
{
    HAL_DMA_IRQHandler(&dma_led);
}

/**
 * @brief    Keep transition time frozen while the supply is stabilizing.
 */
void drv_led_wait_power(uint32_t now)
{
    transition_start = now;
}

/**
 * @brief    Bind the original supply-inclusive operation deadline.
 */
void drv_led_deadline(uint32_t deadline)
{
    operation_deadline = deadline;
}

/**
 * @brief    Isolate a failed transmitter without reporting a successful black frame.
 */
void drv_led_isolate_fault(uint32_t now)
{
    _led_abort(now);
    led.fault = 1U;
    led.valid = 0U;
    led.busy = 0U;
    force_black = 0U;
    state = LED_STATE_IDLE;
    memset(led.target_rgb, 0, LED_BYTES);
    memset(transition_to, 0, LED_BYTES);
}
