/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add bounded interrupt-driven single-wire sender.
 */
#include "drv_voice.h"
#include "pqk_runtime.h"
#include "voice_commands.h"
#include <string.h>

#define VOICE_JOB_COUNT 4U
#define VOICE_NO_SLOT   0xFFU
#define VOICE_HEADER_US 6000U
#define VOICE_GAP_MS    17U

static drv_voice_status_t voice = { .playback_state = 0xFFU };
static drv_voice_result_t jobs[VOICE_JOB_COUNT];
static volatile uint8_t active_slot = VOICE_NO_SLOT;
static volatile uint8_t frame_active;
static volatile uint8_t frame_done;
static volatile uint32_t frame_end_tick;
static uint32_t next_ticket;
static uint32_t last_end_tick;
static uint32_t frame_start_tick;
static uint32_t cleanup_generation;
static uint8_t initialized;
static uint8_t gap_required;
static uint8_t cleanup_stop;
static volatile uint8_t current_code;
static volatile uint8_t bit_index;
static volatile uint8_t edge_phase;
static uint8_t release_active;

/**
 * @brief    Check the complete supported command table including STOP.
 */
uint8_t drv_voice_code_valid(uint8_t code)
{
    static const uint8_t codes[] = {
        VOICE_CMD_STOP,
        VOICE_RES_POWER_ON,
        VOICE_RES_02_UNCONFIRMED,
        VOICE_RES_FACTORY_ENTER,
        VOICE_RES_FACTORY_SAVE,
        VOICE_RES_START_GUIDE,
        VOICE_RES_ZONE_1,
        VOICE_RES_ZONE_2,
        VOICE_RES_ZONE_3,
        VOICE_RES_ZONE_4,
        VOICE_RES_ZONE_5,
        VOICE_RES_ZONE_6,
        VOICE_RES_SUPPLEMENT,
        VOICE_RES_FINISH,
        VOICE_RES_LOW_BATTERY,
        VOICE_RES_MUSIC_01,
        VOICE_RES_MUSIC_02,
        VOICE_RES_MUSIC_03,
        VOICE_RES_MUSIC_04,
        VOICE_RES_MUSIC_05,
        VOICE_RES_MUSIC_06,
        VOICE_RES_MUSIC_07,
        VOICE_RES_MUSIC_08,
        VOICE_RES_MUSIC_09,
        VOICE_RES_MUSIC_10,
        VOICE_RES_MUSIC_11,
        VOICE_CMD_SPEED_NEG_12,
        VOICE_CMD_SPEED_NEG_11,
        VOICE_CMD_SPEED_NEG_10,
        VOICE_CMD_SPEED_NEG_09,
        VOICE_CMD_SPEED_NEG_08,
        VOICE_CMD_SPEED_NEG_07,
        VOICE_CMD_SPEED_NEG_06,
        VOICE_CMD_SPEED_NEG_05,
        VOICE_CMD_SPEED_NEG_04,
        VOICE_CMD_SPEED_NEG_03,
        VOICE_CMD_SPEED_NEG_02,
        VOICE_CMD_SPEED_NEG_01,
        VOICE_CMD_SPEED_NORMAL,
        VOICE_CMD_SPEED_POS_01,
        VOICE_CMD_SPEED_POS_02,
        VOICE_CMD_SPEED_POS_03,
        VOICE_CMD_SPEED_POS_04,
        VOICE_CMD_SPEED_POS_05,
        VOICE_CMD_SPEED_POS_06,
        VOICE_CMD_SPEED_POS_07,
        VOICE_CMD_SPEED_POS_08,
        VOICE_CMD_SPEED_POS_09,
        VOICE_CMD_SPEED_POS_10,
        VOICE_CMD_SPEED_POS_11,
        VOICE_CMD_SPEED_POS_12,
        VOICE_CMD_PAUSE,
        VOICE_CMD_RESUME,
        VOICE_CMD_VOLUME_01,
        VOICE_CMD_VOLUME_02,
        VOICE_CMD_VOLUME_03,
        VOICE_CMD_VOLUME_04,
        VOICE_CMD_VOLUME_05,
        VOICE_CMD_VOLUME_06,
        VOICE_CMD_VOLUME_07,
        VOICE_CMD_VOLUME_08,
        VOICE_CMD_VOLUME_09,
        VOICE_CMD_VOLUME_10,
        VOICE_CMD_VOLUME_11,
        VOICE_CMD_VOLUME_12,
        VOICE_CMD_VOLUME_13,
        VOICE_CMD_VOLUME_14,
        VOICE_CMD_VOLUME_15,
    };
    for (uint8_t i = 0U; i < sizeof(codes); i++)
    {
        if (codes[i] == code)
        {
            return 1U;
        }
    }
    return 0U;
}

static uint8_t _voice_group(uint8_t code)
{
    if (code >= VOICE_CMD_SPEED_NEG_12 && code <= VOICE_CMD_SPEED_POS_12)
    {
        return 1U;
    }
    if (code >= VOICE_CMD_VOLUME_01 && code <= VOICE_CMD_VOLUME_15)
    {
        return 2U;
    }
    return 0U;
}

/* TIM6 is a one-shot timer; each ISR schedules exactly one next edge. */
static void _voice_arm(uint16_t microseconds)
{
    TIM6->CR1 = 0U;
    TIM6->ARR = microseconds - 1U;
    TIM6->CNT = 0U;
    TIM6->EGR = TIM_EGR_UG;
    TIM6->SR = 0U;
    TIM6->DIER = TIM_DIER_UIE;
    TIM6->CR1 = TIM_CR1_OPM | TIM_CR1_CEN;
}

/**
 * @brief    Initialize the demand-driven TIM6 edge engine.
 */
void drv_voice_init(void)
{
    if (initialized != 0U)
    {
        return;
    }
    __HAL_RCC_TIM6_CLK_ENABLE();
    TIM6->CR1 = 0U;
    TIM6->DIER = 0U;
    TIM6->PSC = 127U;
    TIM6->SR = 0U;
    GPIO_InitTypeDef gpio = { 0 };
    gpio.Pin = GPIO_PIN_15;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_RESET);
    HAL_GPIO_Init(GPIOA, &gpio);
    HAL_NVIC_SetPriority(TIM6_IRQn, 1U, 0U);
    HAL_NVIC_ClearPendingIRQ(TIM6_IRQn);
    HAL_NVIC_EnableIRQ(TIM6_IRQn);
    initialized = 1U;
}

/**
 * @brief    Reserve a fixed voice job and coalesce matching unsent controls.
 */
uint16_t drv_voice_request(uint8_t command, uint32_t generation, uint32_t *ticket)
{
    if (drv_voice_code_valid(command) == 0U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    if (voice.fault != 0U || next_ticket == UINT32_MAX)
    {
        return PQK_ERR_CAPABILITY_UNAVAILABLE;
    }
    if (cleanup_stop != 0U)
    {
        return PQK_ERR_BUSY;
    }
    uint8_t slot = VOICE_NO_SLOT;
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        if (jobs[i].ticket == 0U)
        {
            slot = i;
            break;
        }
    }
    if (slot == VOICE_NO_SLOT)
    {
        return PQK_ERR_NO_RESOURCE;
    }
    /* Do not merge a started frame, or unrelated pause/resume requests. */
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        if (jobs[i].ticket != 0U && jobs[i].state == PQK_OPERATION_STATE_QUEUED &&
            (command == VOICE_CMD_STOP || (_voice_group(command) != 0U && _voice_group(command) == _voice_group(jobs[i].code))))
        {
            jobs[i].state = PQK_OPERATION_STATE_ABORTED;
            jobs[i].end_tick = pqk_time_now();
        }
    }
    drv_voice_init();
    jobs[slot] = (drv_voice_result_t){ 0 };
    jobs[slot].ticket = ++next_ticket;
    jobs[slot].generation = generation;
    jobs[slot].queued_tick = pqk_time_now();
    jobs[slot].code = command;
    jobs[slot].state = PQK_OPERATION_STATE_QUEUED;
    *ticket = jobs[slot].ticket;
    return 0U;
}

/**
 * @brief    Read the result owned by one transmission ticket.
 */
const drv_voice_result_t *drv_voice_result(uint32_t ticket)
{
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        if (ticket != 0U && jobs[i].ticket == ticket)
        {
            return &jobs[i];
        }
    }
    return 0;
}

/**
 * @brief    Cancel a queued frame before the first output edge.
 */
uint16_t drv_voice_cancel(uint32_t ticket)
{
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        if (ticket != 0U && jobs[i].ticket == ticket)
        {
            if (jobs[i].state == PQK_OPERATION_STATE_QUEUED)
            {
                jobs[i].state = PQK_OPERATION_STATE_CANCELLED;
                jobs[i].end_tick = pqk_time_now();
                return 0U;
            }
            return PQK_ERR_TOO_LATE;
        }
    }
    return PQK_ERR_RESULT_UNAVAILABLE;
}

/**
 * @brief    Release a sealed transmission ticket at its safe boundary.
 */
void drv_voice_release(uint32_t ticket)
{
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        if (ticket != 0U && jobs[i].ticket == ticket)
        {
            if (active_slot == i)
            {
                release_active = 1U;
            }
            else
            {
                jobs[i].ticket = 0U;
            }
            return;
        }
    }
}

/**
 * @brief    Invalidate all unsent work and schedule an internal STOP.
 */
void drv_voice_revoke(uint32_t generation)
{
    if (initialized == 0U)
    {
        return;
    }
    cleanup_generation = generation;
    cleanup_stop = 1U;
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        if (jobs[i].ticket != 0U && jobs[i].state == PQK_OPERATION_STATE_QUEUED)
        {
            jobs[i].state = PQK_OPERATION_STATE_ABORTED;
            jobs[i].end_tick = pqk_time_now();
        }
    }
}

/* The active frame alone may finish after revocation. No queued old frame starts. */
/**
 * @brief    Advance one physical edge of the active frame only.
 */
void drv_voice_irq(void)
{
    if ((TIM6->SR & TIM_SR_UIF) == 0U)
    {
        return;
    }
    TIM6->SR = 0U;
    if (frame_active == 0U)
    {
        TIM6->DIER = 0U;
        return;
    }
    if (edge_phase == 0U || edge_phase == 2U)
    {
        if (edge_phase == 2U)
        {
            bit_index++;
        }
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_RESET);
        if (bit_index >= 8U)
        {
            TIM6->DIER = 0U;
            frame_end_tick = pqk_time_now();
            frame_active = 0U;
            frame_done = 1U;
            return;
        }
        edge_phase = 1U;
        _voice_arm((current_code & (1U << bit_index)) != 0U ? 1500U : 3500U);
    }
    else
    {
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_SET);
        edge_phase = 2U;
        _voice_arm((current_code & (1U << bit_index)) != 0U ? 3500U : 1500U);
    }
}

/**
 * @brief    Publish completed frames and start the next eligible bounded job.
 */
void drv_voice_poll(uint32_t now)
{
    if (initialized == 0U)
    {
        return;
    }
    if (frame_done != 0U)
    {
        frame_done = 0U;
        last_end_tick = frame_end_tick;
        gap_required = 1U;
        voice.last_end_tick = last_end_tick;
        voice.last_result = PQK_AUDIO_TX_RESULT_SENT;
        if (active_slot != VOICE_NO_SLOT)
        {
            jobs[active_slot].end_tick = last_end_tick;
            jobs[active_slot].state = PQK_OPERATION_STATE_SUCCEEDED;
            if (release_active != 0U)
            {
                jobs[active_slot].ticket = 0U;
                release_active = 0U;
            }
        }
        active_slot = VOICE_NO_SLOT;
    }
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        if (jobs[i].ticket != 0U && jobs[i].state == PQK_OPERATION_STATE_QUEUED &&
            (uint32_t)(now - jobs[i].queued_tick) >= PQK_MS_S3_AUDIO_TIMEOUT)
        {
            jobs[i].state = PQK_OPERATION_STATE_TIMED_OUT;
            jobs[i].end_tick = now;
        }
    }
    voice.pending_count = cleanup_stop != 0U;
    uint8_t stop_waiting = cleanup_stop;
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        voice.pending_count += jobs[i].ticket != 0U && jobs[i].state == PQK_OPERATION_STATE_QUEUED;
        stop_waiting |= jobs[i].ticket != 0U && jobs[i].state == PQK_OPERATION_STATE_QUEUED && jobs[i].code == VOICE_CMD_STOP;
    }
    if (frame_active != 0U)
    {
        voice.state = stop_waiting != 0U ? PQK_AUDIO_TX_STATE_STOP_PENDING : PQK_AUDIO_TX_STATE_FRAME_ACTIVE;
        if ((uint32_t)(now - frame_start_tick) >= 100U)
        {
            uint32_t key = pqk_irq_lock();
            TIM6->CR1 = 0U;
            TIM6->DIER = 0U;
            HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_RESET);
            frame_active = 0U;
            pqk_irq_unlock(key);
            voice.fault = 1U;
            voice.last_result = PQK_AUDIO_TX_RESULT_TIMEOUT;
            if (active_slot != VOICE_NO_SLOT)
            {
                jobs[active_slot].state = PQK_OPERATION_STATE_TIMED_OUT;
            }
            active_slot = VOICE_NO_SLOT;
            voice.state = PQK_AUDIO_TX_STATE_FAULT;
        }
        return;
    }
    if (gap_required != 0U && (uint32_t)(now - last_end_tick) < VOICE_GAP_MS)
    {
        voice.state = stop_waiting != 0U ? PQK_AUDIO_TX_STATE_STOP_PENDING : PQK_AUDIO_TX_STATE_INTERFRAME;
        return;
    }
    voice.state = voice.fault != 0U ? PQK_AUDIO_TX_STATE_FAULT : PQK_AUDIO_TX_STATE_IDLE;
    if (voice.fault != 0U)
    {
        return;
    }
    uint8_t code = VOICE_CMD_STOP;
    uint32_t generation = cleanup_generation;
    uint8_t slot = VOICE_NO_SLOT;
    if (cleanup_stop != 0U)
    {
        cleanup_stop = 0U;
    }
    else
    {
        for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
        {
            if (jobs[i].ticket != 0U && jobs[i].state == PQK_OPERATION_STATE_QUEUED &&
                (slot == VOICE_NO_SLOT || jobs[i].code == VOICE_CMD_STOP || jobs[i].ticket < jobs[slot].ticket))
            {
                slot = i;
                if (jobs[i].code == VOICE_CMD_STOP)
                {
                    break;
                }
            }
        }
        if (slot == VOICE_NO_SLOT)
        {
            return;
        }
        code = jobs[slot].code;
        generation = jobs[slot].generation;
        jobs[slot].start_tick = now;
        jobs[slot].state = PQK_OPERATION_STATE_RUNNING;
    }
    active_slot = slot;
    current_code = code;
    frame_start_tick = now;
    bit_index = 0U;
    edge_phase = 0U;
    voice.last_code = code;
    voice.generation = generation;
    voice.last_start_tick = now;
    voice.last_result = 0xFFU;
    voice.state = PQK_AUDIO_TX_STATE_FRAME_ACTIVE;
    frame_active = 1U;
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_SET);
    _voice_arm(VOICE_HEADER_US);
}

/**
 * @brief    Read whether TIM6 has been initialized.
 */
uint8_t drv_voice_initialized(void)
{
    return initialized;
}

/**
 * @brief    Read whether frame, gap, queue, or STOP work is pending.
 */
uint8_t drv_voice_active(void)
{
    if (frame_active != 0U || frame_done != 0U || cleanup_stop != 0U ||
        (gap_required != 0U && (uint32_t)(pqk_time_now() - last_end_tick) < VOICE_GAP_MS))
    {
        return 1U;
    }
    for (uint8_t i = 0U; i < VOICE_JOB_COUNT; i++)
    {
        if (jobs[i].ticket != 0U && jobs[i].state < PQK_OPERATION_STATE_SUCCEEDED)
        {
            return 1U;
        }
    }
    return 0U;
}

/**
 * @brief    Disable TIM6 only after physical sending reaches idle.
 */
void drv_voice_shutdown(void)
{
    if (initialized != 0U && drv_voice_active() == 0U)
    {
        HAL_NVIC_DisableIRQ(TIM6_IRQn);
        TIM6->DIER = 0U;
        TIM6->CR1 = 0U;
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_15, GPIO_PIN_RESET);
        __HAL_RCC_TIM6_CLK_DISABLE();
        initialized = 0U;
        voice.state = voice.fault != 0U ? PQK_AUDIO_TX_STATE_FAULT : PQK_AUDIO_TX_STATE_IDLE;
        voice.pending_count = 0U;
    }
}

/**
 * @brief    Read transmit facts without inferring audio playback.
 */
const drv_voice_status_t *drv_voice_status(void)
{
    return &voice;
}

/**
 * @brief    Read the hardware frame boundary without counting queued work or gaps.
 */
uint8_t drv_voice_frame_active(void)
{
    return frame_active;
}
