/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __DRV_SPI_LED_H__
#define __DRV_SPI_LED_H__

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief    Start DMA with a buffer that stays valid until completion.
 */
bool drv_spi_led_start(const uint8_t *data, uint16_t length);

/**
 * @brief    Return 0 while active, 1 after latch, or 2 on transfer failure.
 */
uint8_t drv_spi_led_result(void);

/**
 * @brief    Record the SPI send DMA completion or error.
 */
void drv_spi_led_dma_isr(void);

#endif
