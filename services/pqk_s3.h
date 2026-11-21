/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add fixed-state S3 resource and output service.
 */
#ifndef __PQK_S3_H__
#define __PQK_S3_H__

#include "pqk_defs.h"
#include <stdint.h>

typedef void (*pqk_pump_usage_boundary_t)(uint8_t active, uint32_t tick);

typedef struct
{
    uint64_t owner_session;
    uint64_t revoked_owner_session;
    uint32_t revoked_diagnostic_id;
    uint32_t diagnostic_id;
    uint32_t revoke_generation;
    uint32_t effective_tick;
    uint32_t pump_on_tick;
    uint32_t pump_off_tick;
    uint32_t charge_tick;
    uint32_t pump_ramp_start;
    uint32_t pump_ramp_duration;
    uint32_t pump_action_deadline;
    uint32_t pump_stop_deadline;
    uint32_t cleanup_deadline;
    uint32_t adc_sample_tick;
    uint32_t adc_completed_tick;
    uint32_t adc_request_tick;
    uint32_t adc_sample_id;
    uint16_t adc_raw;
    uint16_t adc_millivolt;
    uint16_t adc_context_bits;
    uint16_t adc_context_valid;
    uint16_t pump_duty_bp;
    uint16_t pump_target_bp;
    uint16_t pump_ramp_from_bp;
    uint16_t pump_limit_bp;
    uint8_t pump_state;
    uint8_t pump_fault;
    uint8_t charge_enabled;
    uint8_t owner_active;
    uint8_t cleanup_pending;
    uint8_t cleanup_timed_out;
    uint8_t blocker_fault;
    uint8_t adc_valid;
    uint8_t adc_pending;
    uint8_t adc_started;
    uint8_t audio_used;
    uint8_t led_used;
    uint8_t off_requested;
    uint8_t off_normal;
    uint32_t off_tick;
} pqk_s3_status_t;

void pqk_s3_init(void);
void pqk_s3_usage_hook(pqk_pump_usage_boundary_t callback);
uint16_t pqk_s3_control_begin(uint64_t owner_session, uint32_t diagnostic_id, uint32_t revoke_generation);
uint32_t pqk_s3_control_revoke(uint32_t now);
uint8_t pqk_s3_control_valid(uint32_t diagnostic_id, uint32_t revoke_generation);
uint16_t pqk_s3_pump_set(uint32_t diagnostic_id, uint32_t revoke_generation, uint16_t duty_bp, uint8_t mode, uint16_t ramp_ms, uint32_t now);
uint16_t pqk_s3_pump_stop(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t immediate, uint32_t now);
uint16_t pqk_s3_pump_limit(uint32_t diagnostic_id, uint32_t revoke_generation, uint16_t limit_bp, uint32_t now);
uint16_t pqk_s3_charge_set(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t enable, uint32_t now);
uint16_t pqk_s3_adc_start(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t channel, uint32_t now);
uint16_t pqk_s3_audio_send(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t command, uint32_t *ticket);
uint16_t pqk_s3_audio_stop(uint32_t diagnostic_id, uint32_t revoke_generation, uint32_t *ticket);
uint16_t pqk_s3_led_set(uint32_t diagnostic_id, uint32_t revoke_generation, uint8_t led_id, const uint8_t rgb[3], uint8_t brightness, uint16_t transition_ms, uint32_t now);
uint16_t pqk_s3_led_stop(uint32_t diagnostic_id, uint32_t revoke_generation, uint32_t now);
uint16_t pqk_s3_cancel(uint16_t command, uint32_t ticket, uint32_t diagnostic_id, uint32_t revoke_generation, uint32_t now);
void pqk_s3_poll(uint32_t now);
void pqk_s3_request_off(uint8_t normal, uint32_t now);
void pqk_s3_wake(void);
uint32_t pqk_s3_interaction(void);
const pqk_s3_status_t *pqk_s3_status(void);
uint32_t pqk_s3_blockers(void);
void pqk_s3_cleanup_timeout(void);

#endif
