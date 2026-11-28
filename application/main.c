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
#include "user_data.h"
#include "battery.h"
#include "brush_algo.h"
#include "algo.h"
#include "product.h"

#define APP_WAKE_GUARD_MS 40U

// #define APP_DISABLE_STOP2

/* 主循环空闲时不执行 WFI。RTT 联机调试时打开：运行期 DBG_SLEEP 被清掉，
   内核睡着时探针访问 RTT 控制块可能失败。代价是空闲电流升高，不影响 STOP2 关机 */
// #define APP_DISABLE_IDLE_WFI

#define APP_INPUT_DEBOUNCE_TICKS 3U

static uint32_t wake_at;
static uint8_t usb_debounce;
static uint8_t charge_debounce;
static bool usb_present;
static bool charge_done;
static bool sleep_preparing;

/* 到期返回 true 并把时间点前移一个周期，周期不随处理延迟累积漂移。
   落后超过一个周期（例如 STOP2 唤醒后）时对齐到当前时刻，不连续补跑 */
static bool due(uint32_t *last, uint32_t period_ms)
{
    uint32_t now = HAL_GetTick();

    if ((uint32_t)(now - *last) < period_ms)
    {
        return false;
    }
    *last += period_ms;
    if ((uint32_t)(now - *last) >= period_ms)
    {
        *last = now;
    }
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
}

static void _app_device_status(void)
{
    bool fresh = m68_pressure(proto_status.press_e2);

    m68_cal_status(proto_status.press_e1);
    flag_set(PROTO_FLAG_PRESS_FRESH, fresh);
    flag_set(PROTO_FLAG_IMU_VALID, imu_valid());
    error_set(PROTO_ERR_PRESS_UNCAL, m68_uncalibrated());
    error_set(PROTO_ERR_PRESS_NO_ACK, m68_no_ack());
    error_set(PROTO_ERR_PRESS_STATE, m68_bad_state());
    error_set(PROTO_ERR_IMU_INIT, imu_failed());
    error_set(PROTO_ERR_IMU_STALL, imu_stalled());
    error_set(PROTO_ERR_RTC_BUS, pcf8563_failed());
    error_set(PROTO_ERR_RTC_TIME, !pcf8563_trusted());
    error_set(PROTO_ERR_NFC, gt6699_failed() || user_data_nfc_error());
    error_set(PROTO_ERR_USER_CRC, user_data_crc_error());
    proto_status.batt_mv = drv_adc_battery_mv();
    flag_set(PROTO_FLAG_CHARGE_EN, outputs_charge_on());
    proto_status.batt_level = battery_level();
    proto_status.batt_idle_mv = battery_idle_mv();
    proto_status.batt_idle_time = battery_idle_time();
    proto_status.track = product_track();
}

static uint8_t _app_brush_seconds(uint32_t milliseconds)
{
    uint32_t seconds = milliseconds / 1000U;

    return seconds > 254U ? 254U : (uint8_t)seconds;
}

static bool _app_brush_active(void)
{
    return !proto_diagnostic() && proto_status.phase >= PROTO_PHASE_POWER_ON && proto_status.phase <= PROTO_PHASE_REBRUSH;
}

static void _app_brush_status(void)
{
    const brush_algo_status_t *brush = brush_algo_status();
    bool active = _app_brush_active();
    bool pressed = (proto_status.flags & PROTO_FLAG_PRESS_FRESH) != 0U && !m68_bad_state() && m68_is_pressed(proto_status.press_e2[1]);
    uint8_t i;

    flag_set(PROTO_FLAG_PRESSED, active ? brush->pressed : pressed);
    flag_set(PROTO_FLAG_MOVING, active && !brush->still);
    flag_set(PROTO_FLAG_BRUSHING, active && brush->brushing);
    proto_status.speed = active ? brush->speed : ALGO_SPEED_NONE;
    proto_status.zone = active ? brush->zone : 0U;
    proto_status.brush_s = _app_brush_seconds(brush->brush_ms);
    for (i = 0U; i < 6U; i++)
    {
        proto_status.zone_s[i] = _app_brush_seconds(brush->zone_ms[i]);
    }
}

/* 把阶段和压感整理成算法调度的输入。压感未标定、无应答或状态异常时按「有压力」给出 */
static bool _app_brush_task(void)
{
    brush_algo_input_t in;
    uint8_t pressure[2];
    bool fault = m68_uncalibrated() || m68_no_ack() || m68_bad_state();

    in.now = HAL_GetTick();
    in.active = _app_brush_active();
    in.counting = proto_status.phase != PROTO_PHASE_PAUSE && proto_status.phase != PROTO_PHASE_REBRUSH_ASK;
    in.diagnostic = proto_diagnostic();
    in.pressure_ok = !fault && m68_pressure(pressure);
    in.pressed = in.pressure_ok ? m68_is_pressed(pressure[1]) : fault;
    return brush_algo_task(&in);
}

static void _app_sleep(bool blocked)
{
#ifdef APP_DISABLE_STOP2
    (void)blocked;
    return;
#endif
    if (blocked)
    {
        if (sleep_preparing)
        {
            pcf8563_resume();
            sleep_preparing = false;
        }
        return;
    }
    if (HAL_GetTick() - wake_at < APP_WAKE_GUARD_MS || !imu_is_off() || !sensor_power_off() ||
        !outputs_idle() || user_data_busy() || proto_rtc_pending())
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
    wake_at = HAL_GetTick();
}

static void task_10ms(void)
{
    product_inputs_t inputs = {
        .now = HAL_GetTick(),
        .keys = key_take_events(),
        .raw_usb = drv_gpio_usb_in(),
    };

    drv_i2c_task_10ms();
    imu_task_10ms();
    _app_inputs(inputs.raw_usb);
    if (inputs.keys != 0U || key_busy() || drv_gpio_key_down())
    {
        wake_at = inputs.now;
    }
    inputs.usb = usb_present;
    inputs.charge_done = charge_done;
    product_task(&inputs);
    outputs_task_10ms();
    _app_device_status();
    _app_sleep(!product_can_sleep() || key_busy() || drv_gpio_key_down() || inputs.raw_usb || usb_present || proto_online());
}

int main(void)
{
    uint32_t t10;
    uint32_t t30;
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
    battery_init();
    user_data_init();
    _app_device_status();

    t10 = HAL_GetTick();
    t30 = t10;
    t100 = t10;
    t1000 = t10;
    wake_at = t10;

    /* 每一轮按设备固件框架规划第 1 节的顺序检查，到期才做。一轮没有事做就 WFI 等下一个中断 */
    while (1)
    {
        idle = true;

        imu_task();
        if (_app_brush_task())
        {
            idle = false;
        }
        sensor_power_task();
        m68_task(imu_count());
        gt6699_task();
        pcf8563_task();
        drv_adc_task();
        proto_task();
        user_data_task(proto_rtc_pending() || _app_brush_active() || proto_status.phase == PROTO_PHASE_FACTORY,
                       proto_nfc_pending());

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

        /* Request a pressure sample when M68 is enabled. M68_INTERVAL_MS keeps commands 25 ms apart. */
        if (due(&t30, 30U))
        {
            m68_task_30ms();
            idle = false;
        }

        /* Start the next ADC batch and publish the last completed sample. */
        if (due(&t100, 100U))
        {
            drv_adc_request();
            _app_device_status();
            _app_brush_status();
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

#ifndef APP_DISABLE_IDLE_WFI
        if (idle)
        {
            __WFI();
        }
#endif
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
