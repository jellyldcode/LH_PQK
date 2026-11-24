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
#include "drv_i2c.h"
#include "drv_power.h"
#include "imu.h"
#include "key.h"
#include "proto.h"

/* 临时关机条件：没有按键活动、USB 不在位、上位机不在线，持续这么久就进 STOP2。
   步骤 6 由产品状态机的关机处理取代。 */
#define APP_IDLE_TO_STOP2_MS 5000U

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

/* 按条件置位或清除 */
static void flag_set(uint8_t flag, bool on)
{
    if (on)
    {
        proto_status.flags |= flag;
    }
    else
    {
        proto_status.flags &= (uint8_t)~flag;
    }
}

static void error_set(uint16_t error, bool on)
{
    if (on)
    {
        proto_status.errors |= error;
    }
    else
    {
        proto_status.errors &= (uint16_t)~error;
    }
}

static void task_10ms(void)
{
    uint8_t events = key_take_events();
    bool usb_in = drv_gpio_usb_in();
    uint32_t now = HAL_GetTick();

    /* 总线超时检查在前：超时的事务在这里按失败完成，六轴服务随后就能看到 */
    drv_i2c_task_10ms();
    imu_task_10ms();

    /* 产品状态帧里现在是真实值的：USB 插入、六轴数据有效、六轴的两个报错位、采样计数。
       阶段固定为在线待机，其余字段保持「没有数据」的初值，步骤 4～6 随各服务接入逐项填写 */
    flag_set(PROTO_FLAG_USB_IN, usb_in);
    flag_set(PROTO_FLAG_IMU_VALID, imu_valid());
    error_set(PROTO_ERR_IMU_INIT, imu_failed());
    error_set(PROTO_ERR_IMU_STALL, imu_stalled());

    /* 在线期间不进 STOP2。STOP2 里 RTT 的控制块和环保留在 RAM 中，
       唤醒后链路仍是离线，等上位机重新握手 */
    if (events != 0U || key_busy() || usb_in || proto_online())
    {
        idle_since = now;
    }
    else if ((uint32_t)(now - idle_since) >= APP_IDLE_TO_STOP2_MS && imu_is_off())
    {
        /* 六轴关断之后才睡：离线时订阅已经取消，关断表几毫秒就走完。
           I2C1 在 STOP2 期间关闭，PC0/PC1 回到开漏输出高 */
        drv_i2c_close(DRV_I2C_BUS1);
        (void)drv_power_stop2();
        drv_i2c_open(DRV_I2C_BUS1);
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

    /* I2C 的分频按 PCLK1 算，要在升频之后打开。六轴上电后先识别并关断，有人要时才初始化 */
    drv_i2c_open(DRV_I2C_BUS1);
    imu_init();
    proto_init();

    t10 = HAL_GetTick();
    t50 = t10;
    t100 = t10;
    t1000 = t10;
    idle_since = t10;

    /* 每一轮按设备固件框架规划第 1 节的顺序检查，到期才做。一轮没有事做就 WFI 等下一个中断 */
    while (1)
    {
        idle = true;

        /* 1. 六轴环里有新点：逐点喂给算法调度，一轮最多 8 点。步骤 7 接入。
           六轴服务的步骤表在这里推进；它等的是 I2C 完成中断和 1 ms 节拍，不妨碍 WFI */
        imu_task();

        /* 2. 下行缓冲里有整行：解码并执行一条命令 */
        if (proto_poll())
        {
            idle = false;
        }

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

        /* 5. 电池实时电压、协议上行。电池电压步骤 4 接入 */
        if (due(&t100, 100U))
        {
            proto_task_100ms();
            idle = false;
        }

        /* 6. RTC 相对秒刷新、链路超时判定。相对秒步骤 4 接入 */
        if (due(&t1000, 1000U))
        {
            proto_task_1s();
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
