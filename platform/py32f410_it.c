/**
  ******************************************************************************
  * @file    py32f410_it.c
  * @author  MCU Application Team
  * @brief   Interrupt Service Routines.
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

/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "py32f410_it.h"
#include "drv_gpio.h"
#include "drv_adc.h"
#include "drv_spi_led.h"
#include "drv_voice.h"
#include "drv_i2c.h"
#include "imu.h"
#include "key.h"

/* Private includes ----------------------------------------------------------*/
/* Private typedef -----------------------------------------------------------*/
/* Private define ------------------------------------------------------------*/
/* Private macro -------------------------------------------------------------*/
/* Private variables ---------------------------------------------------------*/
/* Private function prototypes -----------------------------------------------*/
/* Private user code ---------------------------------------------------------*/
/* External variables --------------------------------------------------------*/

/******************************************************************************/
/*          Cortex-M4 Processor Interruption and Exception Handlers           */
/******************************************************************************/
/**
  * @brief   This function handles NMI exception.
  * @param  None
  * @retval None
  */
void NMI_Handler(void)
{
}

/**
  * @brief  This function handles Hard Fault exception.
  * @param  None
  * @retval None
  */
void HardFault_Handler(void)
{
  /* Go to infinite loop when Hard Fault exception occurs */
  while (1)
  {
  }
}

/**
  * @brief  This function handles Memory Manage exception.
  * @param  None
  * @retval None
  */
void MemManage_Handler(void)
{
  /* Go to infinite loop when Memory Manage exception occurs */
  while (1)
  {
  }
}

/**
  * @brief  This function handles Bus Fault exception.
  * @param  None
  * @retval None
  */
void BusFault_Handler(void)
{
  /* Go to infinite loop when Bus Fault exception occurs */
  while (1)
  {
  }
}

/**
  * @brief  This function handles Usage Fault exception.
  * @param  None
  * @retval None
  */
void UsageFault_Handler(void)
{
  /* Go to infinite loop when Usage Fault exception occurs */
  while (1)
  {
  }
}

/**
  * @brief  This function handles SVCall exception.
  * @param  None
  * @retval None
  */
void SVC_Handler(void)
{
}

/**
  * @brief  This function handles Debug Monitor exception.
  * @param  None
  * @retval None
  */
void DebugMon_Handler(void)
{
}

/**
  * @brief  This function handles PendSVC exception.
  * @param  None
  * @retval None
  */
void PendSV_Handler(void)
{
}

/**
  * @brief  This function handles SysTick Handler.
  * @param  None
  * @retval None
  */
void SysTick_Handler(void)
{
  HAL_IncTick();
  key_tick_1ms();
}

/******************************************************************************/
/* PY32F410 Peripheral Interrupt Handlers                                     */
/* Add here the Interrupt Handlers for the used peripherals.                  */
/* For the available peripheral interrupt handler names,                      */
/* please refer to the startup file.                                          */
/******************************************************************************/
/**
  * @brief  PB0 KEY falling edge. Used only to wake STOP2.
  */
void EXTI0_IRQHandler(void)
{
  drv_gpio_wake_isr(DRV_GPIO_WAKE_KEY);
}

/**
  * @brief  PA3 USB_DET falling edge. Used only to wake STOP2.
  */
void EXTI3_IRQHandler(void)
{
  drv_gpio_wake_isr(DRV_GPIO_WAKE_USB);
}

/**
  * @brief  PD9 LSM6DSOE FIFO watermark rising edge. High priority.
  */
void EXTI9_5_IRQHandler(void)
{
  if (drv_gpio_imu_int_take())
  {
    imu_drdy_isr();
  }
}

/**
  * @brief  I2C1 event, error and its receive DMA channel. High priority.
  */
void I2C1_EV_IRQHandler(void)
{
  drv_i2c_ev_isr(DRV_I2C_BUS1);
}

void I2C1_ER_IRQHandler(void)
{
  drv_i2c_er_isr(DRV_I2C_BUS1);
}

void DMA1_Channel1_IRQHandler(void)
{
  drv_i2c_dma_isr(DRV_I2C_BUS1);
}

/**
  * @brief  I2C2 event, error and its receive DMA channel. Low priority.
  */
void I2C2_EV_IRQHandler(void)
{
  drv_i2c_ev_isr(DRV_I2C_BUS2);
}

void I2C2_ER_IRQHandler(void)
{
  drv_i2c_er_isr(DRV_I2C_BUS2);
}

void DMA1_Channel2_IRQHandler(void)
{
  drv_i2c_dma_isr(DRV_I2C_BUS2);
}

/************************ (C) COPYRIGHT Puya *****END OF FILE******************/

void EXTI4_IRQHandler(void)
{
    drv_gpio_nfc_isr();
}

void DMA1_Channel3_IRQHandler(void)
{
    drv_spi_led_dma_isr();
}

void DMA1_Channel4_IRQHandler(void)
{
    drv_adc_dma_isr();
}

void TIM6_IRQHandler(void)
{
    drv_voice_timer_isr();
}
