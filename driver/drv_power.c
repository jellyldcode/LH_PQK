#include "drv_power.h"
#include "drv_gpio.h"
#include "py32f4xx_hal.h"

/* 内部 HSI 和 PLL 配不上没有别的补救办法。整机电池常供电、没有硬关机，
   停在死循环会一直耗电到电池放空，所以复位重来。 */
static void clock_fault(void)
{
    NVIC_SystemReset();
}

/* HSI 16 MHz 经 PLL 8 倍频到 128 MHz。PCLK1 二分频，PCLK2 不分频。上电和 STOP2 唤醒后调用 */
static void clock_run(void)
{
    RCC_OscInitTypeDef osc = { 0 };
    RCC_ClkInitTypeDef clk = { 0 };

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE | RCC_OSCILLATORTYPE_HSI | RCC_OSCILLATORTYPE_LSE | RCC_OSCILLATORTYPE_LSI;
    osc.HSEState = RCC_HSE_OFF;
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_16MHz;
    osc.LSEState = RCC_LSE_OFF;
    osc.LSIState = RCC_LSI_OFF;
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    osc.PLL.PLLMUL = 8U;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
    {
        clock_fault();
    }

    clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV2;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_6) != HAL_OK)
    {
        clock_fault();
    }
}

/* 进 STOP2 之前：系统时钟切到 HSI 16 MHz，全部不分频，等待周期 0，然后关 PLL。
   HAL 用 HAL_GetTick() 等待切换，调用时 SysTick 必须在走 */
static void clock_hsi(void)
{
    RCC_OscInitTypeDef osc = { 0 };
    RCC_ClkInitTypeDef clk = { 0 };

    clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV1;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0) != HAL_OK)
    {
        clock_fault();
    }

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_16MHz;
    osc.PLL.PLLState = RCC_PLL_OFF;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
    {
        clock_fault();
    }
}

/* 清掉下载或调试会话留下的调试保持。DBG_STOP 留着时 STOP2 里调试域约多 400uA */
static void debug_hold_release(void)
{
    CLEAR_BIT(DBGMCU->CR1, DBGMCU_CR1_DBG_SLEEP | DBGMCU_CR1_DBG_STOP | DBGMCU_CR1_DBG_STDBY);
    CoreDebug->DEMCR &= ~CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL &= ~DWT_CTRL_CYCCNTENA_Msk;
    /* C_DEBUGEN 归调试器所有，这次写入可能被忽略；上电复位会清掉它 */
    CoreDebug->DHCSR = 0xA05F0000U;
    __DSB();
    __ISB();
}

void drv_power_init(void)
{
    debug_hold_release();
    clock_run();
}

uint8_t drv_power_stop2(void)
{
    clock_hsi();

    /* SysTick 的 pending 留着时 WFI 会立刻返回 */
    HAL_SuspendTick();
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;

    debug_hold_release();
    drv_gpio_stop2_enter();

    /* 关着中断做最后一次检查再睡，下降沿不会漏在检查和 WFI 之间：
       清 pending 之前就已经拉低的脚由电平查出，之后到来的沿由唤醒记录查出，
       关中断之后到来的沿留在 pending 里，WFI 会被它唤醒。 */
    __disable_irq();
    if (drv_gpio_wake_source() == 0U && !drv_gpio_key_down() && !drv_gpio_usb_in())
    {
        HAL_PWREx_EnterSTOP2Mode(PWR_STOPENTRY_WFI);
    }
    __enable_irq();

    /* Resume the HSI-based tick before the PLL waits use HAL_GetTick. */
    HAL_ResumeTick();
    clock_run();
    drv_gpio_stop2_exit();

    return drv_gpio_wake_source();
}

#define BATTERY_BACKUP_MAGIC 0x504B4201UL

struct backup_access
{
    bool clock_enabled;
    bool write_enabled;
};

static struct backup_access _power_backup_open(void)
{
    struct backup_access saved;

    __HAL_RCC_PWR_CLK_ENABLE();
    saved.clock_enabled = (RCC->BDCR & RCC_BDCR_RTCEN) != 0U;
    saved.write_enabled = (PWR->CR1 & PWR_CR1_DBP) != 0U;
    HAL_PWR_EnableBkUpAccess();
    __HAL_RCC_RTC_ENABLE();
    (void)RCC->BDCR;
    return saved;
}

static void _power_backup_close(struct backup_access saved)
{
    if (!saved.clock_enabled)
    {
        __HAL_RCC_RTC_DISABLE();
    }
    if (!saved.write_enabled)
    {
        HAL_PWR_DisableBkUpAccess();
    }
}

bool drv_power_battery_load(uint8_t *level, uint16_t *millivolts, uint32_t *seconds)
{
    struct backup_access saved = _power_backup_open();
    uint32_t packed = RTC->BKPDR1;
    uint32_t time = RTC->BKPDR2;
    bool valid = RTC->BKPDR0 == BATTERY_BACKUP_MAGIC && RTC->BKPDR3 == ~(BATTERY_BACKUP_MAGIC ^ packed ^ time);

    _power_backup_close(saved);
    if (valid)
    {
        *level = (uint8_t)(packed >> 16U);
        *millivolts = (uint16_t)packed;
        *seconds = time;
    }
    return valid;
}

void drv_power_battery_save(uint8_t level, uint16_t millivolts, uint32_t seconds)
{
    struct backup_access saved = _power_backup_open();
    uint32_t packed = ((uint32_t)level << 16U) | millivolts;

    RTC->BKPDR0 = 0U;
    RTC->BKPDR1 = packed;
    RTC->BKPDR2 = seconds;
    RTC->BKPDR3 = ~(BATTERY_BACKUP_MAGIC ^ packed ^ seconds);
    RTC->BKPDR0 = BATTERY_BACKUP_MAGIC;
    _power_backup_close(saved);
}
