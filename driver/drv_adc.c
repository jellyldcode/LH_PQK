/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "drv_adc.h"
#include "drv_irq.h"

#define ADC_BATCH_SIZE 8U
#define ADC_VDDA_MV 3300U
#define ADC_FULL_SCALE 4095U
#define ADC_INVALID UINT16_MAX
#define ADC_DMA_SHIFT 12U
#define ADC_CAL_TIMEOUT_MS 1000U
#define ADC_TIMEOUT_MS 5U

enum adc_step
{
    ADC_OFF,
    ADC_CALIBRATING,
    ADC_CAL_GAP,
    ADC_ENABLING,
    ADC_IDLE,
    ADC_CONVERTING,
    ADC_STOPPING,
    ADC_FAILED
};

static enum adc_step step;
static uint32_t step_at;
static bool requested;
static volatile uint8_t dma_result;
static uint16_t samples[ADC_BATCH_SIZE];
static uint16_t raw = ADC_INVALID;
static uint32_t started_batch;
static uint32_t finished_batch;

void drv_adc_open(void)
{
    __HAL_RCC_ADC_CONFIG(RCC_ADCCLKSOURCE_HSI);
    __HAL_RCC_ADC1_CLK_ENABLE();
    __HAL_RCC_ADC1_FORCE_RESET();
    __HAL_RCC_ADC1_RELEASE_RESET();
    __HAL_RCC_DMA1_CLK_ENABLE();
    MODIFY_REG(SYSCFG->CFGR[2], 0x7FUL << 24U, (uint32_t)DMA_CHANNEL_MAP_ADC1 << 24U);
    DMA1_Channel4->CCR = 0U;
    DMA1_Channel4->CNBTR = 0U;
    DMA1->IFCR = 0xFUL << ADC_DMA_SHIFT;
    NVIC_ClearPendingIRQ(DMA1_Channel4_IRQn);
    NVIC_SetPriority(DMA1_Channel4_IRQn, DRV_IRQ_PRIO_LOW);
    NVIC_EnableIRQ(DMA1_Channel4_IRQn);

    ADC_COMMON->CCR = ADC_CCR_PRESC_2;
    ADC1->SMPR1 = ADC_SMPR1_SMP1_2 | ADC_SMPR1_SMP1_1; /* 247.5 ADC clocks. */
    ADC1->SQR1 = 1UL << ADC_SQR1_SQ1_Pos;
    ADC1->CFGR = ADC_CFGR_CONT | ADC_CFGR_DMAEN | ADC_CFGR_DMACFG;
    ADC1->ISR = ADC_ISR_EOCAL;
    ADC1->CR = ADC_CR_ADCAL;
    step_at = HAL_GetTick();
    step = ADC_CALIBRATING;
    requested = true;
}

void drv_adc_close(void)
{
    NVIC_DisableIRQ(DMA1_Channel4_IRQn);
    DMA1_Channel4->CCR = 0U;
    DMA1->IFCR = 0xFUL << ADC_DMA_SHIFT;
    NVIC_ClearPendingIRQ(DMA1_Channel4_IRQn);
    __HAL_RCC_ADC1_FORCE_RESET();
    __HAL_RCC_ADC1_RELEASE_RESET();
    __HAL_RCC_ADC1_CLK_DISABLE();
    step = ADC_OFF;
    raw = ADC_INVALID;
}

void drv_adc_request(void)
{
    requested = true;
}

static void _adc_start(uint32_t now)
{
    ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR;
    DMA1->IFCR = 0xFUL << ADC_DMA_SHIFT;
    DMA1_Channel4->CPAR = (uint32_t)&ADC1->DR;
    DMA1_Channel4->CMAR = (uint32_t)samples;
    DMA1_Channel4->CNDTR = ADC_BATCH_SIZE;
    dma_result = 0U;
    DMA1_Channel4->CCR = DMA_CCR_MINC_0 | DMA_CCR_MSIZE_0 | DMA_CCR_PSIZE_0 | DMA_CCR_TCIE | DMA_CCR_TEIE | DMA_CCR_EN;
    ADC1->CR |= ADC_CR_ADSTART;
    step_at = now;
    step = ADC_CONVERTING;
    requested = false;
    started_batch++;
}

static void _adc_stop(uint32_t now)
{
    uint32_t primask = __get_PRIMASK();

    __disable_irq();
    DMA1_Channel4->CCR = 0U;
    DMA1->IFCR = 0xFUL << ADC_DMA_SHIFT;
    if ((ADC1->CR & ADC_CR_ADSTART) != 0U)
    {
        ADC1->CR |= ADC_CR_ADSTP;
    }
    __set_PRIMASK(primask);
    step_at = now;
    step = ADC_STOPPING;
}

static uint16_t _adc_average(void)
{
    uint32_t sum = 0U;
    uint8_t i;

    for (i = 0U; i < ADC_BATCH_SIZE; i++)
    {
        sum += samples[i];
    }
    return (uint16_t)((sum + ADC_BATCH_SIZE / 2U) / ADC_BATCH_SIZE);
}

void drv_adc_task(void)
{
    uint32_t now = HAL_GetTick();
    uint32_t elapsed = now - step_at;
    uint8_t result;

    switch (step)
    {
    case ADC_CALIBRATING:
        if ((ADC1->ISR & ADC_ISR_EOCAL) != 0U)
        {
            ADC1->ISR = ADC_ISR_EOCAL | ADC_ISR_ADRDY;
            step_at = now;
            step = ADC_CAL_GAP;
        }
        else if (elapsed >= ADC_CAL_TIMEOUT_MS)
        {
            step = ADC_FAILED;
        }
        break;
    case ADC_CAL_GAP:
        if (elapsed >= 1U)
        {
            ADC1->CR |= ADC_CR_ADEN;
            step_at = now;
            step = ADC_ENABLING;
        }
        break;
    case ADC_ENABLING:
        if ((ADC1->ISR & ADC_ISR_ADRDY) != 0U && elapsed >= 1U)
        {
            step = ADC_IDLE;
        }
        else if (elapsed >= ADC_TIMEOUT_MS)
        {
            step = ADC_FAILED;
        }
        break;
    case ADC_IDLE:
        if (requested)
        {
            _adc_start(now);
        }
        break;
    case ADC_CONVERTING:
        result = dma_result;
        if (result != 0U || elapsed >= ADC_TIMEOUT_MS)
        {
            _adc_stop(now);
            raw = result == 1U ? _adc_average() : ADC_INVALID;
            finished_batch = started_batch;
        }
        break;
    case ADC_STOPPING:
        if ((ADC1->CR & (ADC_CR_ADSTART | ADC_CR_ADSTP)) == 0U)
        {
            step = ADC_IDLE;
        }
        else if (elapsed >= ADC_TIMEOUT_MS)
        {
            raw = ADC_INVALID;
            step = ADC_FAILED;
        }
        break;
    default:
        break;
    }
}

uint32_t drv_adc_request_fresh(void)
{
    drv_adc_request();
    return started_batch + 1U;
}

bool drv_adc_batch_result(uint32_t batch, uint16_t *millivolts)
{
    if (batch != finished_batch)
    {
        return false;
    }
    *millivolts = drv_adc_battery_mv();
    return true;
}

uint16_t drv_adc_battery_raw(void)
{
    return raw;
}

uint16_t drv_adc_battery_mv(void)
{
    return raw == ADC_INVALID ? ADC_INVALID : (uint16_t)(((uint32_t)raw * 3U * ADC_VDDA_MV + ADC_FULL_SCALE / 2U) / ADC_FULL_SCALE);
}

void drv_adc_dma_isr(void)
{
    uint32_t flags = (DMA1->ISR >> ADC_DMA_SHIFT) & 0xFU;

    DMA1->IFCR = 0xFUL << ADC_DMA_SHIFT;
    if ((flags & (DMA_FLAG_TC1 | DMA_FLAG_TE1)) != 0U)
    {
        DMA1_Channel4->CCR = 0U;
        if ((ADC1->CR & ADC_CR_ADSTART) != 0U)
        {
            ADC1->CR |= ADC_CR_ADSTP;
        }
        dma_result = (flags & DMA_FLAG_TE1) == 0U ? 1U : 2U;
    }
}
