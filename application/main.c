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
#include "drv_adc.h"
#include "gt6699.h"
#include "m68.h"
#include "outputs.h"
#include "pcf8563.h"
#include "sensor_power.h"

/* 临时关机条件：没有按键活动、USB 不在位、上位机不在线，持续这么久就进 STOP2。
   步骤 6 由产品状态机的关机处理取代。 */
#define APP_IDLE_TO_STOP2_MS 5000U

#define APP_INPUT_DEBOUNCE_TICKS 3U

static uint32_t idle_since;
static uint8_t usb_debounce;
static uint8_t charge_debounce;
static bool usb_present;
static bool charge_done;
static bool sleep_preparing;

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

static void _app_debounce(bool raw, bool *value, uint8_t *count)
{
    if (raw == *value)
    {
        *count = 0U;
    }
    else if (++*count >= APP_INPUT_DEBOUNCE_TICKS)
    {
        *value = raw;
        *count = 0U;
    }
}

static void _app_inputs(bool raw_usb)
{
    _app_debounce(raw_usb, &usb_present, &usb_debounce);
    if (usb_present && raw_usb)
    {
        _app_debounce(drv_gpio_charge_done(), &charge_done, &charge_debounce);
    }
    else
    {
        charge_done = false;
        charge_debounce = 0U;
    }
    flag_set(PROTO_FLAG_USB_IN, usb_present);
    flag_set(PROTO_FLAG_CHARGE_DONE, charge_done);
    flag_set(PROTO_FLAG_CHARGE_EN, outputs_charge_on());
}

static void _app_device_status(void)
{
    bool fresh = m68_pressure(proto_status.press_e2);

    m68_cal_status(proto_status.press_e1);
    flag_set(PROTO_FLAG_PRESS_FRESH, fresh);
    flag_set(PROTO_FLAG_PRESSED, fresh && !m68_bad_state() && proto_status.press_e2[1] != 0U);
    flag_set(PROTO_FLAG_IMU_VALID, imu_valid());
    error_set(PROTO_ERR_PRESS_UNCAL, m68_uncalibrated());
    error_set(PROTO_ERR_PRESS_NO_ACK, m68_no_ack());
    error_set(PROTO_ERR_PRESS_STATE, m68_bad_state());
    error_set(PROTO_ERR_IMU_INIT, imu_failed());
    error_set(PROTO_ERR_IMU_STALL, imu_stalled());
    error_set(PROTO_ERR_RTC_BUS, pcf8563_failed());
    error_set(PROTO_ERR_RTC_TIME, !pcf8563_trusted());
    error_set(PROTO_ERR_NFC, gt6699_failed());
    proto_status.batt_mv = drv_adc_battery_mv();
}

static void _app_sleep(bool activity, uint32_t now)
{
    if (activity)
    {
        idle_since = now;
        if (sleep_preparing)
        {
            pcf8563_resume();
            sleep_preparing = false;
        }
        return;
    }
    if ((uint32_t)(now - idle_since) < APP_IDLE_TO_STOP2_MS || !imu_is_off() ||
        !sensor_power_off() || !outputs_idle())
    {
        return;
    }
    pcf8563_suspend();
    sleep_preparing = true;
    if (!drv_i2c_idle(DRV_I2C_BUS1))
    {
        return;
    }
    /* Consume the last RTC completion before invalidating its cache on wake. */
    pcf8563_task();
    if (!drv_i2c_idle(DRV_I2C_BUS1))
    {
        return;
    }
    drv_i2c_close(DRV_I2C_BUS1);
    drv_adc_close();
    (void)drv_power_stop2();
    drv_i2c_open(DRV_I2C_BUS1);
    pcf8563_resume();
    drv_adc_open();
    sleep_preparing = false;
    idle_since = HAL_GetTick();
}

static void task_10ms(void)
{
    bool raw_usb = drv_gpio_usb_in();
    bool activity = key_take_events() != 0U || key_busy() || raw_usb || proto_online();

    drv_i2c_task_10ms();
    imu_task_10ms();
    outputs_task_10ms();
    _app_inputs(raw_usb);
    _app_device_status();
    _app_sleep(activity || usb_present, HAL_GetTick());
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
    drv_adc_open();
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
        sensor_power_task();
        m68_task();
        gt6699_task();
        pcf8563_task();
        drv_adc_task();
        proto_task();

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

        /* Request a pressure sample when M68 is enabled. */
        if (due(&t50, 50U))
        {
            m68_task_50ms();
            idle = false;
        }

        /* Start the next ADC batch and publish the last completed sample. */
        if (due(&t100, 100U))
        {
            drv_adc_request();
            _app_device_status();
            proto_task_100ms();
            idle = false;
        }

        /* Refresh the RTC cache and check the link timeout. */
        if (due(&t1000, 1000U))
        {
            pcf8563_refresh();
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
