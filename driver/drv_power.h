/* 时钟与 STOP2。调用顺序依据 doc/硬件网络描述.md 第 4 章实测过的 PWR_STOP2_WFI。 */
#ifndef DRV_POWER_H
#define DRV_POWER_H

#include <stdbool.h>
#include <stdint.h>

/* 上电调用一次：解除调试保持，时钟升到 128 MHz。在 HAL_Init() 之后 */
void drv_power_init(void);

/* 进 STOP2，被 PB0 或 PA3 的下降沿唤醒后恢复时钟和引脚再返回。
   返回唤醒源 DRV_GPIO_WAKE_xxx；返回 0 表示进入前按键已按下或 USB 已插入，没有休眠。
   调用前由上层把外设和其余 IO 收到第 4 章的状态。SysTick 在休眠期间不计数。 */
uint8_t drv_power_stop2(void);

/**
 * @brief    Read and validate the retained battery snapshot.
 */
bool drv_power_battery_load(uint8_t *level, uint16_t *millivolts, uint32_t *seconds);

/**
 * @brief    Save a battery snapshot in the MCU backup domain.
 */
void drv_power_battery_save(uint8_t level, uint16_t millivolts, uint32_t seconds);

#endif /* DRV_POWER_H */
