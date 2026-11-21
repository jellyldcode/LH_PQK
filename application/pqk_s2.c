/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Bind S2 services to S1 observations.
 */
#include "pqk_s2.h"
#include "pqk_board.h"
#include "drv_rtt.h"
#include <string.h>

#ifndef PQK_S2_MEASURE_ENABLE
#define PQK_S2_MEASURE_ENABLE 0
#endif

volatile pqk_s2_metrics_t g_pqk_s2_metrics;
#if PQK_S2_MEASURE_ENABLE
static uint32_t previous_cycle;
static uint8_t cycle_valid;
#endif

static void _s2_i2c_failure(uint8_t *p, const pqk_i2c_failure_record_t *failure)
{
    pqk_put_u32(p, failure->bus.tick);
    pqk_put_u32(p + 4, failure->bus.cause);
    pqk_put_u32(p + 8, failure->transaction);
    pqk_put_u16(p + 12, failure->bus.raw_status);
    p[14] = failure->bus.address;
    p[15] = failure->bus.reg;
    p[16] = failure->bus.read;
    p[17] = failure->bus.bus_phase;
    p[18] = failure->attempt;
    p[19] = failure->device_phase;
    p[20] = failure->result;
    p[21] = failure->final_attempts;
}

/**
 * @brief    Initialize S2 services and the binary RTT adapter.
 */
void pqk_s2_init(void)
{
    pqk_link_init();
    drv_rtt_init();
}

/**
 * @brief    Measure loop progress and process expirations before receive polling.
 */
void pqk_s2_begin(void)
{
#if PQK_S2_MEASURE_ENABLE
    if ((DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) == 0U)
    {
        SET_BIT(CoreDebug->DEMCR, CoreDebug_DEMCR_TRCENA_Msk);
        DWT->CYCCNT = 0U;
        SET_BIT(DWT->CTRL, DWT_CTRL_CYCCNTENA_Msk);
        cycle_valid = 0U;
    }
    uint32_t cycle = DWT->CYCCNT;
    if (cycle_valid != 0U)
    {
        g_pqk_s2_metrics.last_loop_cycles = cycle - previous_cycle;
        if (g_pqk_s2_metrics.last_loop_cycles > g_pqk_s2_metrics.max_loop_cycles)
        {
            g_pqk_s2_metrics.max_loop_cycles = g_pqk_s2_metrics.last_loop_cycles;
        }
    }
    previous_cycle = cycle;
    cycle_valid = 1U;
#endif
    g_pqk_s2_metrics.poll_count++;
    pqk_link_tick(pqk_time_now());
    if (pqk_link_take_rx_reset() != 0U)
    {
        drv_rtt_reset_rx();
    }
    drv_rtt_poll(pqk_time_now(), pqk_link_receive, 0);
    pqk_link_rx_stats(drv_rtt_decoder());
}

/**
 * @brief    Serialize a main-loop owned S1 snapshot without exposing padding.
 */
void pqk_s2_poll(const pqk_s1_status_t *snapshot, uint32_t generation, uint8_t control_allowed)
{
#if PQK_S2_MEASURE_ENABLE
    uint32_t service_cycle = DWT->CYCCNT;
#endif
    static const uint16_t codes[7] = { 0x0101U, 0x0201U, 0x0401U, 0x0601U, 0x0602U, 0x0603U, 0x0F02U };
    pqk_link_observation_t observation = { 0 };
    uint8_t *p = observation.status;
    observation.control_allowed = control_allowed;
    observation.maintenance_busy = pqk_maintenance_can_stop() == 0U;
    pqk_put_u32(p + PQK_OFF_STATUS_RESPONSE_SNAPSHOT_GENERATION, generation);
    pqk_put_u16(p + 16, 3U);
    pqk_put_u16(p + 18, (uint16_t)(snapshot->stable_interaction & 3U));
    p[21] = snapshot->degraded;
    p[22] = pqk_board_sensor_is_on();
    p[23] = pqk_board_sensor_ready();
    pqk_put_u32(p + 40, (snapshot->devices.busy != 0U ? 1UL << 4 : 0U) | (snapshot->stable_interaction != 0U ? 1UL << 6 : 0U) | (snapshot->clock_configured == 0U ? 1UL << 7 : 0U));
    pqk_put_u32(p + 44, snapshot->last_sources);
    pqk_put_u32(p + 48, snapshot->save_attempted_date);
    p[52] = (uint8_t)snapshot->save_result;
    p[53] = snapshot->devices.rtc_available | (snapshot->devices.calendar_valid << 1) | (snapshot->devices.calendar_confirmed << 2) | (snapshot->devices.rtc_armed << 3);
    p[54] = snapshot->devices.busy | (snapshot->devices.imu_powerdown_configured << 1) | (snapshot->devices.degraded << 2);
    p = observation.clock;
    pqk_put_u32(p + 4, snapshot->hclk_hz);
    pqk_put_u32(p + 8, snapshot->pclk1_hz);
    pqk_put_u32(p + 12, snapshot->pclk2_hz);
    pqk_put_u32(p + 16, snapshot->flash_latency);
    pqk_put_u32(p + 20, snapshot->systick_reload);
    pqk_put_u32(p + 24, snapshot->reset_flags);
    pqk_put_u32(p + 28, snapshot->stop_count);
    pqk_put_u32(p + 32, snapshot->stop_canceled);
    pqk_put_u32(p + 36, snapshot->all_sources);
    p = observation.devices;
    p[0] = 1U;
    pqk_put_u32(p + 4, snapshot->devices.pending_date);
    pqk_put_u32(p + 8, snapshot->devices.alarm_count);
    pqk_put_u32(p + 12, snapshot->devices.timer_count);
    pqk_put_u32(p + 16, snapshot->devices.generation);
    for (uint8_t i = 0U; i < 3U; i++)
    {
        pqk_put_u32(p + 20U + i * 4U, snapshot->runtime.wake_count[i]);
    }
    pqk_put_u32(p + 32, snapshot->runtime.pending);
    for (uint8_t i = 0U; i < 7U; i++)
    {
        const pqk_error_record_t *error = &snapshot->runtime.errors[i];
        p = observation.errors[i];
        pqk_put_u16(p, codes[i]);
        pqk_put_u32(p + 4, error->count);
        pqk_put_u32(p + 8, error->timeouts);
        pqk_put_u32(p + 12, error->last_tick);
        pqk_put_u32(p + 16, error->detail);
        pqk_put_u32(p + 20, error->attempts);
        pqk_put_u32(p + 24, error->retries);
    }
    const pqk_i2c_diagnostics_t *diagnostics = pqk_devices_i2c_diagnostics();
    p = observation.i2c_diagnostics;
    p[0] = 3U;
    p[1] = diagnostics->first_valid;
    p[2] = diagnostics->last_valid;
    p[3] = diagnostics->result;
    pqk_put_u32(p + 4, diagnostics->transaction);
    pqk_put_u32(p + 8, diagnostics->completed_tick);
    p[12] = diagnostics->address;
    p[13] = diagnostics->reg;
    p[14] = diagnostics->read;
    p[15] = diagnostics->attempts;
    p[16] = diagnostics->device_phase;
    p[17] = diagnostics->selected_imu_address;
    p[18] = PQK_RTC_FLAGS_POLICY;
    p[19] = diagnostics->calendar_reason;
    _s2_i2c_failure(p + 20, &diagnostics->first);
    _s2_i2c_failure(p + 44, &diagnostics->last);
    /* Recheck lease deadlines after platform work and before any side effect. */
    pqk_link_tick(pqk_time_now());
    pqk_link_observe(&observation);
    pqk_link_poll(drv_rtt_submit);
#if PQK_S2_MEASURE_ENABLE
    service_cycle = DWT->CYCCNT - service_cycle;
    if (service_cycle > g_pqk_s2_metrics.max_service_cycles)
    {
        g_pqk_s2_metrics.max_service_cycles = service_cycle;
    }
#endif
    if (pqk_link_take_rx_reset() != 0U)
    {
        drv_rtt_reset_rx();
    }
}

/**
 * @brief    Close the protocol scope before the atomic STOP2 boundary.
 */
void pqk_s2_prepare_stop(uint16_t reason)
{
#if PQK_S2_MEASURE_ENABLE
    cycle_valid = 0U;
#endif
    pqk_link_prepare_stop(reason, drv_rtt_submit);
    if (pqk_link_take_rx_reset() != 0U)
    {
        drv_rtt_reset_rx();
    }
}
