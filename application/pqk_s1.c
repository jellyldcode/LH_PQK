/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Add the minimal cooperative S1 application.
 */
#include "pqk_s1.h"
#include "pqk_board.h"
#include "pqk_clock.h"
#include "pqk_stop.h"
#include "pqk_s2.h"
#include "pqk_s3.h"

volatile uint32_t g_pqk_s1_calendar_confirmed;
volatile pqk_s1_status_t g_pqk_s1_status;
volatile uint32_t g_pqk_s1_snapshot_sequence;

/**
 * @brief    Run the minimal platform with safe outputs and no product session.
 */
void pqk_s1_run(void)
{
    uint32_t boot_tick;
    uint32_t released_tick;
    uint32_t events;
    uint32_t seen_confirmation = 0U;
    uint32_t raw_interaction = 0U;
    uint32_t interaction_tick = 0U;
    uint32_t current_interaction;
    uint8_t rtc_service_pending = 0U;
    uint8_t released = 0U;
    uint8_t boot_window_done = 0U;
    uint8_t control_allowed = 1U;
    pqk_s1_status_t snapshot = { 0 };
    pqk_activity_t activity = { 0 };
    const pqk_devices_status_t *devices;

    /* Board safety precedes HAL, PLL and I2C initialization. */
    pqk_board_init();
    snapshot.reset_flags = RCC->CSR;
    __HAL_RCC_CLEAR_RESET_FLAGS();
    HAL_Init();
    pqk_clock_run();
    pqk_event_post_isr(PQK_WAKE_RESET);
    boot_tick = pqk_time_now();
    released_tick = boot_tick;
    pqk_devices_start(1U, 0U);
    pqk_s3_init();
    pqk_s2_init();

    while (1)
    {
        pqk_s2_begin();
        pqk_board_inputs_poll();
        pqk_s3_poll(pqk_time_now());
        events = pqk_event_take();
        if (events != 0U)
        {
            snapshot.last_sources = events;
            snapshot.all_sources |= events;
        }
        if ((events & PQK_EVENT_INTERACTION) != 0U)
        {
            rtc_service_pending = 1U;
            released = 0U;
            control_allowed = 1U;
        }
        if ((events & PQK_WAKE_RTC) != 0U && pqk_devices_status()->rtc_armed != 0U)
        {
            rtc_service_pending = 1U;
        }
        if (seen_confirmation != g_pqk_s1_calendar_confirmed)
        {
            seen_confirmation = g_pqk_s1_calendar_confirmed;
            rtc_service_pending = 1U;
        }
        pqk_devices_poll();
        devices = pqk_devices_status();
        if (devices->busy == 0U && devices->calendar_valid == 0U)
        {
            /* Invalid or unreadable time revokes the S1 trust confirmation. */
            g_pqk_s1_calendar_confirmed = 0U;
            seen_confirmation = 0U;
        }
        if (devices->busy == 0U && rtc_service_pending != 0U)
        {
            rtc_service_pending = 0U;
            pqk_devices_start(0U, seen_confirmation != 0U);
        }
        current_interaction = pqk_board_interaction();
        if (current_interaction != raw_interaction)
        {
            raw_interaction = current_interaction;
            interaction_tick = pqk_time_now();
        }
        if (pqk_time_elapsed(interaction_tick, 20U) != 0U)
        {
            snapshot.stable_interaction = raw_interaction;
        }
        if (current_interaction != 0U)
        {
            released = 0U;
        }
        else if (released == 0U)
        {
            released = 1U;
            released_tick = pqk_time_now();
        }
        activity.diagnostic_active = (pqk_link_blockers() & (1UL << 2)) != 0U;
        if (devices->busy == 0U && devices->pending_date != 0U &&
            snapshot.save_attempted_date != devices->pending_date &&
            released != 0U && pqk_time_elapsed(released_tick, 20U) != 0U)
        {
            snapshot.save_result = pqk_maintenance_request(PQK_SAVE_DAILY, &activity);
            /* An attempted date is not a persisted date; the pending fact remains. */
            snapshot.save_attempted_date = devices->pending_date;
        }
        if (boot_window_done == 0U && pqk_time_elapsed(boot_tick, 3000U) != 0U)
        {
            boot_window_done = 1U;
        }
        snapshot.tick = pqk_time_now();
        snapshot.devices = *devices;
        pqk_runtime_snapshot(&snapshot.runtime);
        snapshot.hclk_hz = SystemCoreClock;
        snapshot.pclk1_hz = HAL_RCC_GetPCLK1Freq();
        snapshot.pclk2_hz = HAL_RCC_GetPCLK2Freq();
        snapshot.flash_latency = __HAL_FLASH_GET_LATENCY();
        snapshot.systick_reload = SysTick->LOAD;
        snapshot.clock_configured = snapshot.hclk_hz == 128000000UL && snapshot.pclk1_hz == 64000000UL && snapshot.pclk2_hz == 128000000UL && snapshot.flash_latency == FLASH_LATENCY_6 && snapshot.systick_reload == 127999UL;
        snapshot.degraded = devices->degraded != 0U || snapshot.clock_configured == 0U || snapshot.save_result == PQK_SAVE_UNAVAILABLE;
        g_pqk_s1_snapshot_sequence++;
        __DMB();
        g_pqk_s1_status = snapshot;
        __DMB();
        g_pqk_s1_snapshot_sequence++;
        pqk_s2_poll(&snapshot, g_pqk_s1_snapshot_sequence, control_allowed);
        if (devices->busy == 0U &&
            ((released != 0U && pqk_time_elapsed(released_tick, 20U) != 0U && boot_window_done != 0U) ||
             pqk_s3_status()->off_requested != 0U) &&
            pqk_maintenance_can_stop() != 0U &&
            pqk_s3_blockers() == 0U &&
            pqk_link_blockers() == 0U)
        {
            pqk_s2_prepare_stop(control_allowed != 0U ? 1U : 4U);
            if (pqk_stop_enter() != 0U)
            {
                snapshot.stop_count++;
                pqk_s3_wake();
                pqk_link_tick(pqk_time_now());
                control_allowed = (pqk_event_pending() & PQK_EVENT_INTERACTION) != 0U;
                pqk_link_wake(control_allowed);
                rtc_service_pending = 1U;
            }
            else
            {
                snapshot.stop_canceled++;
                pqk_s3_wake();
            }
            released = 0U;
        }
    }
}
