/* GPIO 与 EXTI：板级引脚的上电状态、唤醒脚、STOP2 前后要改的引脚。
   引脚状态依据 doc/硬件网络描述.md 第 4 章。 */
#ifndef DRV_GPIO_H
#define DRV_GPIO_H

#include <stdbool.h>
#include <stdint.h>

/* STOP2 唤醒源，可以同时置位 */
#define DRV_GPIO_WAKE_KEY 0x01U
#define DRV_GPIO_WAKE_USB 0x02U

void drv_gpio_init(void);

bool drv_gpio_key_down(void); /* PB0 原始电平，true 为按下 */
bool drv_gpio_usb_in(void);   /* PA3 原始电平，true 为 USB 插入 */

void drv_gpio_stop2_enter(void);    /* WFI 之前：清唤醒脚的 pending 和唤醒记录，PA13/PA14 改模拟，PA15 改输入 */
void drv_gpio_stop2_exit(void);     /* 唤醒之后：PA13/PA14 回到 SWD，PA15 回到推挽低 */
uint8_t drv_gpio_wake_source(void); /* 上次 drv_gpio_stop2_enter() 之后触发过的唤醒脚 */

void drv_gpio_wake_isr(uint8_t source); /* EXTI0、EXTI3 中断入口调用 */

/* IMU FIFO watermark interrupt（PD9），六轴数据就绪。打开：输入、无上下拉、上升沿 EXTI；关闭：回到复位默认的模拟态，EXTI9 关闭 */
void drv_gpio_imu_int_enable(bool on);
bool drv_gpio_imu_int_high(void); /* PD9 原始电平。只在打开期间有意义 */
bool drv_gpio_imu_int_take(void); /* EXTI9_5 中断入口调用：是 PD9 触发的就清掉 pending 并返回 true */

void drv_gpio_sensor_power(bool on);
void drv_gpio_boost(bool on);
void drv_gpio_charge(bool on);
bool drv_gpio_charge_done(void);
void drv_gpio_nfc_detect(bool on);
uint32_t drv_gpio_nfc_edge(void);
bool drv_gpio_nfc_field(void);
void drv_gpio_nfc_isr(void);

#endif /* DRV_GPIO_H */
