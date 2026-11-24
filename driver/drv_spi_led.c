/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "drv_spi_led.h"
#include "drv_irq.h"

#define LED_DMA_SHIFT 8U
#define LED_SPI_MODE (SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI | SPI_CR1_BIDIMODE | SPI_CR1_BIDIOE | SPI_CR1_BR_0 | SPI_CR1_BR_1)
#define LED_TRANSFER_MS 5U
#define LED_LATCH_MS 1U

static volatile uint8_t dma_result;
static uint8_t result = 1U;
static bool shifting;
static bool latching;
static uint32_t since;

static void _spi_led_pin(bool alternate)
{
    GPIO_InitTypeDef pin = {0};

    GPIOA->BSRR = (uint32_t)GPIO_PIN_7 << 16U;
    pin.Pin = GPIO_PIN_7;
    pin.Mode = alternate ? GPIO_MODE_AF_PP : GPIO_MODE_OUTPUT_PP;
    pin.Alternate = GPIO_AF1_SPI1;
    pin.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &pin);
}

bool drv_spi_led_start(const uint8_t *data, uint16_t length)
{
    if (shifting || latching || length == 0U)
    {
        return false;
    }
    __HAL_RCC_SPI1_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();
    MODIFY_REG(SYSCFG->CFGR[2], 0x7FUL << 16U, (uint32_t)DMA_CHANNEL_MAP_SPI1_TX << 16U);
    DMA1_Channel3->CCR = 0U;
    DMA1_Channel3->CNBTR = 0U;
    DMA1_Channel3->CPAR = (uint32_t)&SPI1->DR;
    DMA1_Channel3->CMAR = (uint32_t)data;
    DMA1_Channel3->CNDTR = length;
    DMA1->IFCR = 0xFUL << LED_DMA_SHIFT;
    NVIC_ClearPendingIRQ(DMA1_Channel3_IRQn);
    NVIC_SetPriority(DMA1_Channel3_IRQn, DRV_IRQ_PRIO_LOW);
    NVIC_EnableIRQ(DMA1_Channel3_IRQn);
    SPI1->CR1 = LED_SPI_MODE | SPI_CR1_SPE;
    _spi_led_pin(true);
    dma_result = 0U;
    result = 0U;
    since = HAL_GetTick();
    shifting = true;
    DMA1_Channel3->CCR = DMA_CCR_MINC_0 | DMA_CCR_DIR | DMA_CCR_TCIE | DMA_CCR_TEIE | DMA_CCR_EN;
    SPI1->CR2 = SPI_CR2_TXDMAEN;
    return true;
}

static void _spi_led_stop(uint32_t now, uint8_t transfer_result)
{
    NVIC_DisableIRQ(DMA1_Channel3_IRQn);
    DMA1_Channel3->CCR = 0U;
    DMA1->IFCR = 0xFUL << LED_DMA_SHIFT;
    SPI1->CR2 = 0U;
    _spi_led_pin(false);
    SPI1->CR1 = 0U;
    __HAL_RCC_SPI1_CLK_DISABLE();
    result = transfer_result;
    shifting = false;
    latching = true;
    since = now;
}

uint8_t drv_spi_led_result(void)
{
    uint32_t now = HAL_GetTick();

    if (shifting)
    {
        if (dma_result == 1U && (SPI1->SR & (SPI_SR_TXE | SPI_SR_BSY)) == SPI_SR_TXE)
        {
            _spi_led_stop(now, 1U);
        }
        else if (dma_result == 2U || (uint32_t)(now - since) >= LED_TRANSFER_MS)
        {
            _spi_led_stop(now, 2U);
        }
    }
    if (latching && (uint32_t)(now - since) > LED_LATCH_MS)
    {
        latching = false;
    }
    return (shifting || latching) ? 0U : result;
}

void drv_spi_led_dma_isr(void)
{
    uint32_t flags = (DMA1->ISR >> LED_DMA_SHIFT) & 0xFU;

    DMA1->IFCR = 0xFUL << LED_DMA_SHIFT;
    if ((flags & (DMA_FLAG_TC1 | DMA_FLAG_TE1)) != 0U)
    {
        dma_result = (flags & DMA_FLAG_TE1) == 0U ? 1U : 2U;
        DMA1_Channel3->CCR = 0U;
        SPI1->CR2 = 0U;
    }
}
