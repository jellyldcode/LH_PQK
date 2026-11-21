/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add fixed-state S3 resource and output service.
 */
#include "pqk_s3.h"
#include "pqk_board.h"
#include "drv_battery_adc.h"
#include "drv_led.h"
#include "drv_voice.h"
#include "voice_commands.h"
#include "pqk_output_power.h"
#include <string.h>

#define PQK_S3_CLEANUP_BUDGET_MS 150U
#define PQK_S3_DEFAULT_RAMP_MS   2000U
#define PQK_S3_NORMAL_STOP_MS    200U

static pqk_s3_status_t s3;
static uint32_t cleanup_generation;
static pqk_pump_usage_boundary_t usage_boundary;

/**
 * @brief    Register the volatile pump output-boundary consumer.
 */
void pqk_s3_usage_hook(pqk_pump_usage_boundary_t callback)
{
    usage_boundary = callback;
}

static void _s3_pump_boundary(uint16_t before, uint16_t after, uint32_t now)
{
    if (before == 0U && after != 0U)
    {
        s3.pump_on_tick = now;
        if (usage_boundary != 0)
        {
            usage_boundary(1U, now);
        }
    }
    else if (before != 0U && after == 0U)
    {
        s3.pump_off_tick = now;
        if (usage_boundary != 0)
        {
            usage_boundary(0U, now);
        }
    }
}

static void _s3_context(uint16_t *bits, uint16_t *valid)
{
    const pqk_board_inputs_t *inputs = pqk_board_inputs();
    const drv_led_status_t *led = drv_led_status();
    *bits = (s3.pump_duty_bp != 0U ? 1U : 0U) | (s3.charge_enabled != 0U ? 8U : 0U);
    *valid = 0x000DU;
    if (led->valid != 0U)
    {
        *valid |= 2U;
        for (uint8_t i = 0U; i < 18U; i++)
        {
            if (led->sent_rgb[i] != 0U)
            {
                *bits |= 2U;
            }
        }
    }
    if (drv_voice_frame_active() != 0U)
    {
        *bits |= 4U;
    }
    if (inputs->usb_valid != 0U)
    {
        *valid |= 16U;
        *bits |= inputs->usb_present != 0U ? 16U : 0U;
    }
    if (inputs->charge_full_valid != 0U)
    {
        *valid |= 32U;
        *bits |= inputs->charge_full != 0U ? 32U : 0U;
    }
}

/**
 * @brief    Initialize outputs to their safe state and clear volatile owners.
 */
void pqk_s3_init(void)
{
    memset(&s3, 0, sizeof(s3));
    s3.pump_limit_bp = 10000U;
    s3.pump_state = PQK_PUMP_STATE_STOPPED;
    s3.revoke_generation = 0U;
    cleanup_generation = 0U;
    pqk_board_pump_stop();
    pqk_board_charge_enable(0U);
    drv_led_init();
}

/**
 * @brief    Begin a hardware diagnostic owner only after prior physical cleanup.
 */
uint16_t pqk_s3_control_begin(uint64_t owner_session, uint32_t diagnostic_id, uint32_t revoke_generation)
{
    if (SystemCoreClock != 128000000UL || HAL_RCC_GetPCLK1Freq() != 64000000UL || HAL_RCC_GetPCLK2Freq() != 128000000UL)
    {
        return PQK_ERR_CAPABILITY_UNAVAILABLE;
    }
    if (owner_session == 0U || diagnostic_id == 0U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    if (s3.cleanup_pending != 0U || s3.cleanup_timed_out != 0U || (pqk_s3_blockers() & (1UL << 4)) != 0U || s3.owner_active != 0U)
    {
        return PQK_ERR_BUSY;
    }
    s3.owner_session = owner_session;
    s3.diagnostic_id = diagnostic_id;
    s3.revoke_generation = revoke_generation;
    s3.owner_active = 1U;
    return 0U;
}

/**
 * @brief    Validate a diagnostic token before any output service mutation.
 */
uint8_t pqk_s3_control_valid(uint32_t diagnostic_id, uint32_t revoke_generation)
{
    return s3.owner_active != 0U && s3.diagnostic_id == diagnostic_id &&
           s3.revoke_generation == revoke_generation && s3.cleanup_pending == 0U;
}

/**
 * @brief    Revoke the owner before immediately isolating electrical outputs.
 *
 * @return   The new revoke generation.
 */
uint32_t pqk_s3_control_revoke(uint32_t now)
{
    if (s3.owner_active == 0U && s3.cleanup_pending != 0U)
    {
        if (s3.off_normal == 0U)
        {
            _s3_pump_boundary(s3.pump_duty_bp, 0U, now);
            pqk_board_pump_stop();
            pqk_board_charge_enable(0U);
            s3.pump_duty_bp = 0U;
            s3.pump_target_bp = 0U;
            s3.charge_enabled = 0U;
            s3.pump_state = PQK_PUMP_STATE_STOPPED;
            uint32_t urgent_deadline = now + PQK_S3_CLEANUP_BUDGET_MS;
            if ((int32_t)(urgent_deadline - s3.cleanup_deadline) < 0)
            {
                s3.cleanup_deadline = urgent_deadline;
            }
        }
        return s3.revoke_generation;
    }
    s3.revoked_owner_session = s3.owner_session;
    s3.revoked_diagnostic_id = s3.diagnostic_id;
    s3.owner_active = 0U;
    s3.diagnostic_id = 0U;
    if (s3.revoke_generation != UINT32_MAX)
    {
        s3.revoke_generation++;
    }
    cleanup_generation = s3.revoke_generation;
    uint8_t normal = s3.off_requested != 0U && s3.off_normal != 0U;
    s3.cleanup_deadline = now + (normal != 0U ? 10000U : PQK_S3_CLEANUP_BUDGET_MS);
    s3.cleanup_pending = 1U;
    uint16_t previous_duty = s3.pump_duty_bp;
    if (normal == 0U)
    {
        _s3_pump_boundary(s3.pump_duty_bp, 0U, now);
    }
    s3.pump_target_bp = 0U;
    s3.pump_duty_bp = 0U;
    s3.pump_state = PQK_PUMP_STATE_STOPPED;
    if (normal != 0U && previous_duty != 0U)
    {
        s3.pump_duty_bp = previous_duty;
        s3.pump_state = PQK_PUMP_STATE_STOP_PENDING;
        s3.pump_stop_deadline = now + PQK_S3_NORMAL_STOP_MS;
    }
    else
    {
        pqk_board_pump_stop();
    }
    pqk_board_charge_enable(0U);
    s3.charge_enabled = 0U;
    s3.charge_tick = now;
    if (normal == 0U)
    {
        s3.pump_off_tick = now;
    }
    if (s3.led_used != 0U)
    {
        pqk_output_power_acquire(PQK_POWER_OWNER_LED, s3.revoke_generation, now);
        if (pqk_output_power_ready(now) != 0U)
        {
            drv_led_stop(s3.revoke_generation, now);
        }
        else
        {
            /* No frame has been sent on an unstable supply; isolate it. */
            drv_led_init();
            pqk_output_power_release(PQK_POWER_OWNER_LED, s3.revoke_generation);
            s3.led_used = 0U;
        }
    }
    drv_battery_adc_cancel(now);
    s3.adc_pending = 0U;
    s3.adc_started = 0U;
    if (s3.audio_used != 0U && drv_voice_initialized() != 0U)
    {
        drv_voice_revoke(s3.revoke_generation);
    }
    return cleanup_generation;
}

/**
 * @brief    Apply a bounded pump duty transition owned by the current diagnosis.
 */
uint16_t pqk_s3_pump_set(uint32_t diagnostic_id, uint32_t revoke_generation, uint16_t duty_bp, uint8_t mode, uint16_t ramp_ms, uint32_t now)
{
    uint32_t duration;
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (duty_bp == 0U || duty_bp > s3.pump_limit_bp || mode > 1U ||
        (mode == 0U && ramp_ms != 0U) || (mode == 1U && ramp_ms > 10000U))
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    if (s3.pump_fault != 0U)
    {
        return PQK_ERR_CAPABILITY_UNAVAILABLE;
    }
    if (s3.pump_state == PQK_PUMP_STATE_STOP_PENDING)
    {
        return PQK_ERR_BUSY;
    }
    duration = mode == 0U ? 0U : (ramp_ms == 0U ? PQK_S3_DEFAULT_RAMP_MS : ramp_ms);
    if (s3.pump_duty_bp == 0U)
    {
        s3.pump_on_tick = 0U;
    }
    s3.pump_target_bp = duty_bp;
    s3.pump_ramp_from_bp = s3.pump_duty_bp;
    s3.pump_ramp_start = now;
    s3.pump_ramp_duration = duration;
    s3.pump_action_deadline = now + duration + 150U;
    s3.pump_state = duration == 0U ? PQK_PUMP_STATE_RUNNING : PQK_PUMP_STATE_RAMPING;
    if (duration == 0U)
    {
        if (SystemCoreClock != 128000000UL || pqk_board_pump_pwm_set(duty_bp) == 0U)
        {
            s3.pump_state = PQK_PUMP_STATE_FAULT;
            s3.pump_fault = 1U;
            s3.blocker_fault = 1U;
            pqk_board_pump_stop();
            _s3_pump_boundary(s3.pump_duty_bp, 0U, now);
            s3.pump_duty_bp = 0U;
            s3.pump_target_bp = 0U;
            return PQK_ERR_CAPABILITY_UNAVAILABLE;
        }
        _s3_pump_boundary(s3.pump_duty_bp, duty_bp, now);
        s3.pump_duty_bp = duty_bp;
        s3.effective_tick = now;
        if (s3.pump_on_tick == 0U)
        {
            s3.pump_on_tick = now;
        }
    }
    return 0U;
}

/**
 * @brief    Stop the pump immediately or freeze the current duty for 200 ms.
 */
uint16_t pqk_s3_pump_stop(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t immediate, uint32_t now)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (immediate > 1U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    if (immediate == 0U && s3.pump_state == PQK_PUMP_STATE_STOP_PENDING)
    {
        return PQK_ERR_BUSY;
    }
    s3.pump_target_bp = 0U;
    s3.pump_ramp_duration = 0U;
    if (immediate != 0U || s3.pump_duty_bp == 0U)
    {
        pqk_board_pump_stop();
        _s3_pump_boundary(s3.pump_duty_bp, 0U, now);
        s3.pump_duty_bp = 0U;
        s3.pump_state = PQK_PUMP_STATE_STOPPED;
        s3.pump_off_tick = now;
        s3.pump_on_tick = 0U;
        s3.effective_tick = now;
        return 0U;
    }
    s3.pump_state = PQK_PUMP_STATE_STOP_PENDING;
    s3.pump_stop_deadline = now + PQK_S3_NORMAL_STOP_MS;
    return 0U;
}

/**
 * @brief    Apply the volatile pump limit without starting or persisting output.
 */
uint16_t pqk_s3_pump_limit(uint32_t diagnostic_id, uint32_t revoke_generation, uint16_t limit_bp, uint32_t now)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (limit_bp < 2000U || limit_bp > 10000U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    s3.pump_limit_bp = limit_bp;
    s3.effective_tick = now;
    if (s3.pump_target_bp > limit_bp)
    {
        s3.pump_target_bp = limit_bp;
    }
    if (s3.pump_duty_bp > limit_bp)
    {
        if (pqk_board_pump_pwm_set(limit_bp) == 0U)
        {
            _s3_pump_boundary(s3.pump_duty_bp, 0U, now);
            pqk_board_pump_stop();
            s3.pump_duty_bp = 0U;
            s3.pump_target_bp = 0U;
            s3.pump_state = PQK_PUMP_STATE_FAULT;
            s3.pump_fault = 1U;
            s3.blocker_fault = 1U;
            return PQK_ERR_CAPABILITY_UNAVAILABLE;
        }
        s3.pump_duty_bp = limit_bp;
    }
    if (s3.pump_state == PQK_PUMP_STATE_RAMPING)
    {
        uint32_t elapsed = now - s3.pump_ramp_start;
        s3.pump_ramp_duration = elapsed < s3.pump_ramp_duration ? s3.pump_ramp_duration - elapsed : 0U;
        s3.pump_ramp_start = now;
        s3.pump_ramp_from_bp = s3.pump_duty_bp;
    }
    return 0U;
}

/**
 * @brief    Apply the independent active-high charge enable.
 */
uint16_t pqk_s3_charge_set(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t enable, uint32_t now)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (enable > 1U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    pqk_board_charge_enable(enable);
    s3.charge_enabled = enable;
    s3.charge_tick = now;
    return 0U;
}

/**
 * @brief    Start one battery sample and snapshot only currently known context.
 */
uint16_t pqk_s3_adc_start(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t channel, uint32_t now)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (channel != 1U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    if (s3.adc_pending != 0U)
    {
        return PQK_ERR_BUSY;
    }
    if (drv_battery_adc_initialized() == 0U)
    {
        drv_battery_adc_init(now);
        s3.adc_pending = 1U;
        s3.adc_started = 0U;
    }
    else if (drv_battery_adc_faulted() != 0U)
    {
        return PQK_ERR_CAPABILITY_UNAVAILABLE;
    }
    else if (drv_battery_adc_ready(now) != 0U && drv_battery_adc_start(now) != 0U)
    {
        s3.adc_pending = 1U;
        s3.adc_started = 1U;
    }
    else
    {
        return PQK_ERR_BUSY;
    }
    _s3_context(&s3.adc_context_bits, &s3.adc_context_valid);
    s3.adc_valid = 0U;
    s3.adc_request_tick = now;
    s3.adc_sample_tick = now;
    return 0U;
}

/**
 * @brief    Queue one supported voice byte under the active diagnostic token.
 */
uint16_t pqk_s3_audio_send(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t command, uint32_t *ticket)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (command == VOICE_CMD_STOP || drv_voice_code_valid(command) == 0U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    uint16_t error = drv_voice_request(command, revoke_generation, ticket);
    if (error != 0U)
    {
        return error;
    }
    s3.audio_used = 1U;
    return 0U;
}

/**
 * @brief    Preempt unsent voice work with the STOP command.
 */
uint16_t pqk_s3_audio_stop(uint32_t diagnostic_id, uint32_t revoke_generation, uint32_t *ticket)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    uint16_t error = drv_voice_request(VOICE_CMD_STOP, revoke_generation, ticket);
    if (error != 0U)
    {
        return error;
    }
    s3.audio_used = 1U;
    return 0U;
}

/**
 * @brief    Update one or all RGB targets through the shared LED service.
 */
uint16_t pqk_s3_led_set(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t led_id, const uint8_t rgb[3], uint8_t brightness, uint16_t transition_ms, uint32_t now)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (led_id > 6U || brightness > 100U || transition_ms > 10000U)
    {
        return PQK_ERR_BAD_PARAMETER;
    }
    uint16_t error = drv_led_set(led_id, rgb, brightness, transition_ms, revoke_generation, now);
    if (error == 0U)
    {
        uint32_t supply_wait = pqk_output_power_ready(now) != 0U ? 0U : PQK_POWER_STABLE_MS;
        pqk_output_power_acquire(PQK_POWER_OWNER_LED, revoke_generation, now);
        drv_led_deadline(now + supply_wait + transition_ms + 150U);
        s3.led_used = 1U;
    }
    return error;
}

/**
 * @brief    Queue a complete black frame for an explicit LED stop.
 */
uint16_t pqk_s3_led_stop(uint32_t diagnostic_id, uint32_t revoke_generation, uint32_t now)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (drv_led_status()->fault != 0U)
    {
        return PQK_ERR_CAPABILITY_UNAVAILABLE;
    }
    uint32_t supply_wait = pqk_output_power_ready(now) != 0U ? 0U : PQK_POWER_STABLE_MS;
    pqk_output_power_acquire(PQK_POWER_OWNER_LED, revoke_generation, now);
    drv_led_stop(revoke_generation, now);
    drv_led_deadline(now + supply_wait + 150U);
    s3.led_used = 1U;
    return 0U;
}

/**
 * @brief    Cancel one still-owned S3 operation at its device boundary.
 */
uint16_t pqk_s3_cancel(uint16_t command, uint32_t ticket, uint32_t diagnostic_id, uint32_t revoke_generation, uint32_t now)
{
    if (pqk_s3_control_valid(diagnostic_id, revoke_generation) == 0U)
    {
        return PQK_ERR_DENIED;
    }
    if (command == PQK_CMD_SET_DUTY)
    {
        return pqk_s3_pump_stop(diagnostic_id, revoke_generation, 1U, now);
    }
    if (command == PQK_CMD_SET_LED)
    {
        drv_led_cancel(now);
        return 0U;
    }
    if (command == PQK_CMD_SEND_AUDIO)
    {
        return drv_voice_cancel(ticket);
    }
    if (command == PQK_CMD_SAMPLE_ADC)
    {
        drv_battery_adc_cancel(now);
        s3.adc_pending = 0U;
        s3.adc_started = 0U;
        s3.adc_valid = 0U;
        return 0U;
    }
    if (command == PQK_CMD_STOP_PUMP || command == PQK_CMD_APPLY_LIMIT || command == PQK_CMD_STOP_LED ||
        command == PQK_CMD_STOP_AUDIO || command == PQK_CMD_SET_CHARGE)
    {
        return PQK_ERR_TOO_LATE;
    }
    return PQK_ERR_COMMAND_UNSUPPORTED;
}

/**
 * @brief    Progress ramp and stop deadlines without blocking the main loop.
 */
void pqk_s3_poll(uint32_t now)
{
    uint32_t elapsed;
    uint32_t duty;
    uint16_t raw;
    uint16_t millivolt;
    drv_battery_adc_result_t adc_result;
    if (s3.adc_pending != 0U && (uint32_t)(now - s3.adc_request_tick) >= PQK_MS_S3_ADC_TIMEOUT)
    {
        drv_battery_adc_cancel(now);
        s3.adc_pending = 0U;
        s3.adc_started = 0U;
        s3.adc_valid = 0U;
    }
    drv_battery_adc_ready(now);
    if (drv_voice_initialized() != 0U)
    {
        drv_voice_poll(now);
        if (s3.owner_active == 0U && drv_voice_active() == 0U)
        {
            drv_voice_shutdown();
            s3.audio_used = 0U;
        }
    }
    if (pqk_output_power_ready(now) != 0U)
    {
        drv_led_poll(now);
    }
    else if (s3.led_used != 0U)
    {
        drv_led_wait_power(now);
    }
    const drv_led_status_t *led = drv_led_status();
    if (s3.led_used != 0U && led->fault != 0U)
    {
        drv_led_isolate_fault(now);
        pqk_output_power_release(PQK_POWER_OWNER_LED, s3.revoke_generation);
        s3.led_used = 0U;
    }
    uint8_t black = 1U;
    for (uint8_t i = 0U; i < 18U; i++)
    {
        black &= led->sent_rgb[i] == 0U && led->target_rgb[i] == 0U;
    }
    if (s3.led_used != 0U && led->valid != 0U && black != 0U && drv_led_active() == 0U)
    {
        drv_led_shutdown();
        pqk_output_power_release(PQK_POWER_OWNER_LED, s3.revoke_generation);
        s3.led_used = 0U;
    }
    if (s3.adc_pending != 0U && s3.adc_started == 0U)
    {
        if (drv_battery_adc_ready(now) != 0U && drv_battery_adc_start(now) != 0U)
        {
            s3.adc_started = 1U;
            s3.adc_sample_tick = now;
            _s3_context(&s3.adc_context_bits, &s3.adc_context_valid);
        }
        else if (drv_battery_adc_faulted() != 0U)
        {
            s3.adc_valid = 0U;
            s3.adc_pending = 0U;
            s3.blocker_fault = 1U;
        }
    }
    else if (s3.adc_pending != 0U)
    {
        adc_result = drv_battery_adc_poll(now, &raw, &millivolt);
        if (adc_result == DRV_BATTERY_ADC_COMPLETE)
        {
            s3.adc_sample_id++;
            s3.adc_completed_tick = now;
            s3.adc_raw = raw;
            s3.adc_millivolt = millivolt;
            uint16_t bits;
            uint16_t valid;
            _s3_context(&bits, &valid);
            s3.adc_context_valid &= valid & (uint16_t)~(bits ^ s3.adc_context_bits);
            s3.adc_valid = 1U;
            s3.adc_pending = 0U;
            s3.adc_started = 0U;
        }
        else if (adc_result == DRV_BATTERY_ADC_TIMEOUT || adc_result == DRV_BATTERY_ADC_FAULT)
        {
            s3.adc_valid = 0U;
            s3.adc_pending = 0U;
            s3.adc_started = 0U;
        }
    }
    if (s3.cleanup_pending != 0U && (int32_t)(now - s3.cleanup_deadline) >= 0)
    {
        s3.cleanup_timed_out = 1U;
        s3.blocker_fault = 1U;
    }
    if (s3.cleanup_pending != 0U && s3.cleanup_timed_out == 0U && (pqk_s3_blockers() & (1UL << 4)) == 0U && drv_led_active() == 0U && s3.audio_used == 0U &&
        s3.pump_duty_bp == 0U && s3.charge_enabled == 0U && s3.adc_pending == 0U &&
        drv_battery_adc_shutdown_pending() == 0U)
    {
        s3.cleanup_pending = 0U;
    }
    if (s3.pump_state == PQK_PUMP_STATE_STOP_PENDING && (int32_t)(now - s3.pump_stop_deadline) >= 0)
    {
        pqk_board_pump_stop();
        _s3_pump_boundary(s3.pump_duty_bp, 0U, now);
        s3.pump_duty_bp = 0U;
        s3.pump_state = PQK_PUMP_STATE_STOPPED;
        s3.pump_off_tick = now;
        s3.pump_on_tick = 0U;
        s3.effective_tick = now;
    }
    if (s3.owner_active == 0U || s3.pump_state != PQK_PUMP_STATE_RAMPING)
    {
        return;
    }
    if ((int32_t)(now - s3.pump_action_deadline) >= 0)
    {
        pqk_board_pump_stop();
        _s3_pump_boundary(s3.pump_duty_bp, 0U, now);
        s3.pump_duty_bp = 0U;
        s3.pump_target_bp = 0U;
        s3.pump_state = PQK_PUMP_STATE_STOPPED;
        s3.effective_tick = now;
        return;
    }
    elapsed = now - s3.pump_ramp_start;
    if (elapsed >= s3.pump_ramp_duration)
    {
        duty = s3.pump_target_bp;
        s3.pump_state = PQK_PUMP_STATE_RUNNING;
        s3.effective_tick = now;
    }
    else
    {
        int32_t delta = (int32_t)s3.pump_target_bp - s3.pump_ramp_from_bp;
        duty = (uint32_t)((int32_t)s3.pump_ramp_from_bp + (delta * (int32_t)elapsed) / (int32_t)s3.pump_ramp_duration);
    }
    if (duty != s3.pump_duty_bp && duty != 0U)
    {
        if (pqk_s3_control_valid(s3.diagnostic_id, s3.revoke_generation) == 0U || pqk_board_pump_pwm_set((uint16_t)duty) == 0U)
        {
            s3.pump_state = PQK_PUMP_STATE_FAULT;
            s3.pump_fault = 1U;
            s3.blocker_fault = 1U;
            s3.pump_target_bp = 0U;
            pqk_board_pump_stop();
            _s3_pump_boundary(s3.pump_duty_bp, 0U, now);
            s3.pump_duty_bp = 0U;
            s3.pump_off_tick = now;
            return;
        }
        _s3_pump_boundary(s3.pump_duty_bp, (uint16_t)duty, now);
        s3.pump_duty_bp = (uint16_t)duty;
        if (s3.pump_on_tick == 0U)
        {
            s3.pump_on_tick = now;
        }
        if (s3.pump_state == PQK_PUMP_STATE_RUNNING)
        {
            s3.effective_tick = now;
        }
    }
}

/**
 * @brief    Read service state without changing ownership or output.
 *
 * @return   A pointer to the fixed S3 service snapshot.
 */
const pqk_s3_status_t *pqk_s3_status(void)
{
    return &s3;
}

/**
 * @brief    Report S3 conditions that prevent normal low-power admission.
 *
 * @return   S3 blocker bits in the POWER.GET_POWER layout.
 */
uint32_t pqk_s3_blockers(void)
{
    uint32_t blockers = 0U;
    if (s3.pump_duty_bp != 0U || s3.charge_enabled != 0U || s3.cleanup_pending != 0U ||
        s3.pump_state == PQK_PUMP_STATE_STOP_PENDING || drv_voice_active() != 0U || drv_led_active() != 0U)
    {
        blockers |= 1UL << 0;
    }
    if (s3.owner_active != 0U)
    {
        blockers |= 1UL << 2;
    }
    if (s3.adc_pending != 0U || drv_battery_adc_shutdown_pending() != 0U)
    {
        blockers |= 1UL << 1;
    }
    if (s3.cleanup_timed_out != 0U || s3.blocker_fault != 0U || drv_led_status()->fault != 0U ||
        drv_voice_status()->fault != 0U || drv_battery_adc_faulted() != 0U)
    {
        blockers |= 1UL << 4;
    }
    return blockers;
}

/**
 * @brief    Latch a physical cleanup timeout and permanently block new control.
 */
void pqk_s3_cleanup_timeout(void)
{
    s3.owner_active = 0U;
    s3.diagnostic_id = 0U;
    s3.cleanup_timed_out = 1U;
    s3.blocker_fault = 1U;
}

/**
 * @brief    Record a diagnostic shutdown request without claiming STOP2 entry.
 */
void pqk_s3_request_off(uint8_t normal, uint32_t now)
{
    s3.off_requested = 1U;
    s3.off_normal = normal;
    s3.off_tick = now;
}

/**
 * @brief    Restore the safe runtime after a completed or canceled STOP2 boundary.
 */
void pqk_s3_wake(void)
{
    s3.off_requested = 0U;
    s3.off_normal = 0U;
    s3.pump_state = PQK_PUMP_STATE_STOPPED;
    s3.pump_target_bp = 0U;
    s3.pump_duty_bp = 0U;
    s3.charge_enabled = 0U;
}

/**
 * @brief    Read raw interactive shutdown guards without changing input facts.
 */
uint32_t pqk_s3_interaction(void)
{
    return pqk_board_interaction();
}
