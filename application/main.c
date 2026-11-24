/**
  ******************************************************************************
  * @file    main.c
  * @author  MCU Application Team
  * @brief   Main program body
  ******************************************************************************
  * @attention
  *
  * <h2><center>&copy; Copyright (c) 2023 Puya Semiconductor Co.
  * All rights reserved.</center></h2>
  *
  * This software component is licensed by Puya under BSD 3-Clause license,
  * the "License"; You may not use this file except in compliance with the
  * License. You may obtain a copy of the License at:
  *                        opensource.org/licenses/BSD-3-Clause
  *
  ******************************************************************************
  * @attention
  *
  * <h2><center>&copy; Copyright (c) 2016 STMicroelectronics.
  * All rights reserved.</center></h2>
  *
  * This software component is licensed by ST under BSD 3-Clause license,
  * the "License"; You may not use this file except in compliance with the
  * License. You may obtain a copy of the License at:
  *                        opensource.org/licenses/BSD-3-Clause
  *
  ******************************************************************************
  */

#include "main.h"
#include "drv_gpio.h"
#include "drv_power.h"
#include "key.h"

/* 步骤 1 的临时关机条件：没有按键活动、USB 不在位，持续这么久就进 STOP2。
   步骤 6 由产品状态机的关机处理取代。 */
#define APP_IDLE_TO_STOP2_MS 5000U

/* 步骤 1 还没有 RTT，运行情况用调试器看这个结构体。步骤 2 由产品状态帧取代 */
typedef struct
{
    uint32_t stop2_count; /* 调用 drv_power_stop2() 的次数 */
    uint8_t wake_source;  /* 最近一次的唤醒源 DRV_GPIO_WAKE_xxx，0 为没睡成 */
    uint8_t key_short;    /* 短按次数 */
    uint8_t key_long_3s;  /* 长按满 3 秒的次数 */
    uint8_t key_long_5s;  /* 长按满 5 秒的次数 */
    uint8_t usb_in;       /* 1 为 USB 插入 */
} app_debug_t;

volatile app_debug_t app_debug;

static uint32_t idle_since;

/* 到期返回 true 并把时间点前移一个周期 */
static bool due(uint32_t *last, uint32_t period_ms)
{
    if ((uint32_t)(HAL_GetTick() - *last) < period_ms)
    {
        return false;
    }
    *last += period_ms;
    return true;
}

static void task_10ms(void)
{
    uint8_t events = key_take_events();
    bool usb_in = drv_gpio_usb_in();
    uint32_t now = HAL_GetTick();

    if ((events & KEY_EVT_SHORT) != 0U)
    {
        app_debug.key_short++;
    }
    if ((events & KEY_EVT_LONG_3S) != 0U)
    {
        app_debug.key_long_3s++;
    }
    if ((events & KEY_EVT_LONG_5S) != 0U)
    {
        app_debug.key_long_5s++;
    }
    app_debug.usb_in = usb_in ? 1U : 0U;

    if (events != 0U || key_busy() || usb_in)
    {
        idle_since = now;
    }
    else if ((uint32_t)(now - idle_since) >= APP_IDLE_TO_STOP2_MS)
    {
        app_debug.wake_source = drv_power_stop2();
        app_debug.stop2_count++;
        idle_since = HAL_GetTick();
    }
}

int main(void)
{
    uint32_t t10;
    uint32_t t50;
    uint32_t t100;
    uint32_t t1000;
    bool idle;

    HAL_Init();

    /* 先配引脚再升频。HAL_Init() 之后 SysTick 已经在采样按键，
       PB0 停在复位的模拟态时读回 0，会被当成按下。 */
    drv_gpio_init();
    drv_power_init();

    t10 = HAL_GetTick();
    t50 = t10;
    t100 = t10;
    t1000 = t10;
    idle_since = t10;

    /* 每一轮按设备固件框架规划第 1 节的顺序检查，到期才做。一轮没有事做就 WFI 等下一个中断 */
    while (1)
    {
        idle = true;

        /* 1. 六轴环里有新点：逐点喂给算法调度，一轮最多 8 点。步骤 3、7 接入 */

        /* 2. 下行缓冲里有整行：解码并执行一条命令。步骤 2 接入 */

        /* 3. 按键事件、USB 和充电状态消抖、产品状态机或诊断、灯动画、气泵渐入、语音队列、总线超时检查 */
        if (due(&t10, 10U))
        {
            task_10ms();
            idle = false;
        }

        /* 4. 读压感 0xE2。步骤 4 接入 */
        if (due(&t50, 50U))
        {
            idle = false;
        }

        /* 5. 电池实时电压、协议上行。步骤 2、4 接入 */
        if (due(&t100, 100U))
        {
            idle = false;
        }

        /* 6. RTC 相对秒刷新、链路超时判定。步骤 2、4 接入 */
        if (due(&t1000, 1000U))
        {
            idle = false;
        }

        if (idle)
        {
            __WFI();
        }
    }
}

#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
    while (1)
    {
    }
}
#endif /* USE_FULL_ASSERT */

/************************ (C) COPYRIGHT Puya *****END OF FILE******************/
