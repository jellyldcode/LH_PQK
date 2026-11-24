/* 中断优先级。只分两级，依据 doc/设备固件框架规划.md 第 3 节。 */
#ifndef DRV_IRQ_H
#define DRV_IRQ_H

#include "py32f4xx_hal.h"

#define DRV_IRQ_PRIO_HIGH 1U                /* I2C1 事件与错误、I2C1 的 DMA、六轴数据就绪 */
#define DRV_IRQ_PRIO_LOW  TICK_INT_PRIORITY /* 其余全部，与 SysTick 相同 */

#endif /* DRV_IRQ_H */
