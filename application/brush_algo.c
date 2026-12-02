/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-02                  The zone being brushed is taken from time credited up to the present only.
 * 2026-12-02                  After a session the stillness call is fed for as long as the sensor stays on.
 */
#include "brush_algo.h"
#include "algo.h"
#include "imu.h"
#include "m68.h"
#include "proto.h"
#include <string.h>

#define BRUSH_ALGO_BATCH 8U
#define US_PER_MS 1000U
#define MS_PER_SECOND 1000U
/* The zone algorithm credits time late as well as now. Only a stretch that ends within this of the
   present says which zone is being brushed, and it says so for this long. */
#define ZONE_NOW_MS 2000U

static brush_algo_status_t brush = {.speed = ALGO_SPEED_NONE};
static uint32_t zone_until;
static uint16_t reader;
static uint16_t fraction_us;
static uint32_t last_at;
static bool active;
static bool after; /* The session is over and its samples still go to the stillness call. */
static bool tap_pending;
static bool bias_pending;
static bool imu_was_valid;
static bool counted_last;

static bool _brush_algo_phase(uint8_t phase)
{
    return phase >= PROTO_PHASE_POWER_ON && phase <= PROTO_PHASE_REBRUSH;
}

static void _brush_algo_start(uint32_t now)
{
    memset(&brush, 0, sizeof(brush));
    brush.speed = ALGO_SPEED_NONE;
    zone_until = 0U;
    reader = imu_count();
    fraction_us = 0U;
    last_at = now;
    tap_pending = false;
    bias_pending = true;
    imu_was_valid = false;
    counted_last = false;
    proto_zone_reset();
    algo_reset();
}

static void _brush_algo_add_us(uint32_t elapsed_us)
{
    elapsed_us += fraction_us;
    brush.brush_ms += elapsed_us / US_PER_MS;
    fraction_us = elapsed_us % US_PER_MS;
}

static void _brush_algo_zone(const zone_out_t *out)
{
    uint32_t end_ms;
    uint32_t start;
    uint32_t end;

    if (out->zone > 6U || out->len_ms == 0U || out->start_ms > brush.brush_ms || out->len_ms > brush.brush_ms - out->start_ms)
    {
        return;
    }
    if (out->zone != 0U)
    {
        brush.zone_ms[out->zone - 1U] += out->len_ms;
    }
    end_ms = out->start_ms + out->len_ms;
    if (brush.brush_ms - end_ms <= ZONE_NOW_MS)
    {
        brush.zone = out->zone;
        zone_until = end_ms;
    }
    start = out->start_ms / MS_PER_SECOND;
    end = end_ms / MS_PER_SECOND;
    if (end > 255U)
    {
        end = 255U;
    }
    if (start < end)
    {
        proto_zone_record((uint8_t)start, (uint8_t)(end - start), out->zone);
    }
}

static void _brush_algo_feed(algo_in_t *in, bool pressure_ok, bool count_brush)
{
    zone_out_t output;

    brush.still = algo_still_feed(in);
    in->still = brush.still;
    brush.brushing = count_brush && brush.pressed && !brush.still;
    if (brush.brushing)
    {
        _brush_algo_add_us(in->period_us);
    }
    in->brush_ms = brush.brush_ms;
    if (pressure_ok && count_brush && algo_zone_feed(in, &output))
    {
        _brush_algo_zone(&output);
    }
    if (brush.zone != 0U && brush.brush_ms - zone_until > ZONE_NOW_MS)
    {
        brush.zone = 0U;
    }
    if (pressure_ok && count_brush && brush.pressed)
    {
        brush.speed = algo_speed_feed(in);
    }
    else
    {
        brush.speed = ALGO_SPEED_NONE;
    }
    /* A double knock counts from power-on. Not while paused. The detector wants the bristles free of
       pressure; with a failed pressure sensor in->pressed stays set and there is none. */
    if (algo_tap_feed(in) && count_brush)
    {
        tap_pending = true;
    }
}

/* The session has just ended and the sensor is still sampling: while the lamps hold the result of
   a finished session, and for the half second they fade. That is when the brush is put down, and
   the attitude behind the stillness call learns the gyro bias from a brush that lies still. So
   that call goes on getting every sample. Nothing else is fed, and no brushing time is counted. */
static void _brush_algo_after(void)
{
    const imu_sample_t *first;
    const imu_sample_t *second;
    uint16_t first_count;
    uint16_t second_count;
    uint16_t samples;
    uint16_t i;
    algo_in_t in;

    samples = imu_ring_read(&reader, BRUSH_ALGO_BATCH, &first, &first_count, &second, &second_count);
    in.count = (uint16_t)(reader - samples);
    in.period_us = imu_period_us();
    in.brush_ms = brush.brush_ms;
    in.pressed = 0U;
    in.still = 0U;
    for (i = 0U; i < samples; i++)
    {
        in.sample = i < first_count ? first + i : second + i - first_count;
        in.count++;
        brush.still = algo_still_feed(&in);
    }
}

bool brush_algo_task(uint8_t phase, bool diagnostic, uint32_t now)
{
    const imu_sample_t *first;
    const imu_sample_t *second;
    uint16_t first_count;
    uint16_t second_count;
    uint16_t samples;
    uint16_t i;
    uint32_t elapsed;
    uint8_t pressure[2];
    bool pressure_ok;
    bool count_brush;
    algo_in_t in;

    if (diagnostic || !_brush_algo_phase(phase))
    {
        if (diagnostic && (active || bias_pending || brush.brush_ms != 0U))
        {
            bias_pending = false;
            memset(&brush, 0, sizeof(brush));
            brush.speed = ALGO_SPEED_NONE;
        }
        /* Power-off straight from a session, until the sensor is shut down or its data stop. */
        after = !diagnostic && phase == PROTO_PHASE_POWER_OFF && (active || after) && imu_valid();
        if (after)
        {
            _brush_algo_after();
        }
        active = false;
        tap_pending = false;
        brush.brushing = false;
        return false;
    }
    if (!active)
    {
        _brush_algo_start(now);
        active = true;
    }
    elapsed = now - last_at;
    last_at = now;
    count_brush = phase != PROTO_PHASE_PAUSE;
    if (!count_brush || !counted_last)
    {
        elapsed = 0U;
        if (count_brush != counted_last)
        {
            reader = imu_count();
        }
    }
    counted_last = count_brush;
    pressure_ok = m68_pressure(pressure) && !m68_bad_state() && !m68_no_ack();
    brush.pressed = pressure_ok ? m68_is_pressed(pressure[1]) : m68_uncalibrated() || m68_no_ack() || m68_bad_state();
    if (!imu_valid())
    {
        reader = imu_count();
        brush.still = false;
        brush.zone = 0U;
        brush.speed = ALGO_SPEED_NONE;
        brush.brushing = count_brush && brush.pressed;
        if (brush.brushing && !imu_was_valid)
        {
            brush.brush_ms += elapsed;
        }
        imu_was_valid = false;
        return false;
    }
    imu_was_valid = true;
    if (!count_brush || !pressure_ok || !brush.pressed)
    {
        brush.zone = 0U;
        brush.speed = ALGO_SPEED_NONE;
    }
    brush.brushing = count_brush && brush.pressed && !brush.still;
    samples = imu_ring_read(&reader, BRUSH_ALGO_BATCH, &first, &first_count, &second, &second_count);
    in.count = (uint16_t)(reader - samples);
    in.period_us = imu_period_us();
    in.pressed = brush.pressed;
    in.brush_ms = brush.brush_ms;
    for (i = 0U; i < samples; i++)
    {
        in.sample = i < first_count ? first + i : second + i - first_count;
        in.count++;
        _brush_algo_feed(&in, pressure_ok, count_brush);
    }
    return samples != 0U;
}

const brush_algo_status_t *brush_algo_status(void)
{
    return &brush;
}

bool brush_algo_take_tap(void)
{
    bool event = tap_pending;

    tap_pending = false;
    return event;
}

bool brush_algo_save_bias(void)
{
    bool save = bias_pending && brush.still;

    bias_pending = false;
    return save && algo_bias_save(true);
}

void brush_algo_discard(void)
{
    active = false;
    bias_pending = false;
    tap_pending = false;
    memset(&brush, 0, sizeof(brush));
    brush.speed = ALGO_SPEED_NONE;
    proto_zone_reset();
}
