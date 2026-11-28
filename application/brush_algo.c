/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-11-27                  Align sample counts with 0x72 and queue zone records locally.
 * 2026-11-28                  Move to application/; the algorithm directory no longer pulls in imu.h.
 */
#include "brush_algo.h"
#include "algo.h"
#include "imu.h"
#include <string.h>

#define BRUSH_ALGO_BATCH 8U
#define ZONE_QUEUE_LEN 8U
#define US_PER_MS 1000U
#define MS_PER_SECOND 1000U

static brush_algo_status_t brush = {.speed = ALGO_SPEED_NONE};
static uint16_t reader;
static uint16_t fraction_us;
static uint32_t last_at;
static bool active;
static bool tap_pending;
static bool bias_pending;
static bool imu_was_valid;
static bool counted_last;

/* 分区记录队列。协议层在每帧 0x70 之前取走 */
static brush_zone_record_t zone_queue[ZONE_QUEUE_LEN];
static uint8_t zone_read;
static uint8_t zone_count;
static uint8_t zone_drops;

static void _brush_algo_clear_status(void)
{
    memset(&brush, 0, sizeof(brush));
    brush.speed = ALGO_SPEED_NONE;
}

static void _brush_algo_zone_push(uint8_t start, uint8_t length, uint8_t zone)
{
    brush_zone_record_t *record;

    if (zone_count == ZONE_QUEUE_LEN)
    {
        zone_drops++;
        return;
    }
    record = &zone_queue[(zone_read + zone_count) % ZONE_QUEUE_LEN];
    record->start = start;
    record->length = length;
    record->zone = zone;
    zone_count++;
}

static void _brush_algo_start(uint32_t now)
{
    _brush_algo_clear_status();
    reader = imu_count();
    fraction_us = 0U;
    last_at = now;
    tap_pending = false;
    bias_pending = true;
    imu_was_valid = false;
    counted_last = false;
    brush_algo_zone_clear();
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
    brush.zone = out->zone;
    if (out->zone != 0U)
    {
        brush.zone_ms[out->zone - 1U] += out->len_ms;
    }
    end_ms = out->start_ms + out->len_ms;
    start = out->start_ms / MS_PER_SECOND;
    end = end_ms / MS_PER_SECOND;
    if (end > 255U)
    {
        end = 255U;
    }
    if (start < end)
    {
        _brush_algo_zone_push((uint8_t)start, (uint8_t)(end - start), out->zone);
    }
}

/* 暂停、补刷等待时不调分区和刷速；没有压力时不调刷速；压感异常时两者都不调 */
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
    if (pressure_ok && count_brush && brush.pressed)
    {
        brush.speed = algo_speed_feed(in);
    }
    else
    {
        brush.speed = ALGO_SPEED_NONE;
    }
    if (algo_tap_feed(in) && count_brush && brush.brush_ms != 0U && !brush.brushing)
    {
        tap_pending = true;
    }
}

bool brush_algo_task(const brush_algo_input_t *input)
{
    const imu_sample_t *first;
    const imu_sample_t *second;
    uint16_t first_count;
    uint16_t second_count;
    uint16_t samples;
    uint16_t start;
    uint16_t i;
    uint32_t elapsed;
    bool count_brush;
    algo_in_t in;

    if (!input->active)
    {
        if (input->diagnostic && (active || bias_pending || brush.brush_ms != 0U))
        {
            bias_pending = false;
            _brush_algo_clear_status();
        }
        active = false;
        tap_pending = false;
        brush.brushing = false;
        return false;
    }
    if (!active)
    {
        _brush_algo_start(input->now);
        active = true;
    }
    elapsed = input->now - last_at;
    last_at = input->now;
    count_brush = input->counting;
    if (!count_brush || !counted_last)
    {
        elapsed = 0U;
        if (count_brush != counted_last)
        {
            reader = imu_count();
        }
    }
    counted_last = count_brush;
    brush.pressed = input->pressed;
    if (!imu_valid())
    {
        /* 六轴无效时按非静止。压感也异常时一直算真刷，由 120 秒完成条件收尾 */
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
    if (!count_brush || !input->pressure_ok || !brush.pressed)
    {
        brush.zone = 0U;
        brush.speed = ALGO_SPEED_NONE;
    }
    brush.brushing = count_brush && brush.pressed && !brush.still;
    samples = imu_ring_read(&reader, BRUSH_ALGO_BATCH, &first, &first_count, &second, &second_count);
    /* 第 i 点的采样计数等于 0x72 首点计数加 i */
    start = (uint16_t)(reader - samples);
    in.period_us = imu_period_us();
    in.pressed = brush.pressed;
    in.brush_ms = brush.brush_ms;
    for (i = 0U; i < samples; i++)
    {
        in.sample = i < first_count ? first + i : second + i - first_count;
        in.count = (uint16_t)(start + i);
        _brush_algo_feed(&in, input->pressure_ok, count_brush);
    }
    return samples != 0U;
}

const brush_algo_status_t *brush_algo_status(void)
{
    return &brush;
}

bool brush_algo_take_tap(void)
{
    bool event = tap_pending && !brush.brushing;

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
    _brush_algo_clear_status();
    brush_algo_zone_clear();
}

bool brush_algo_zone_take(brush_zone_record_t *record)
{
    if (zone_count == 0U)
    {
        return false;
    }
    *record = zone_queue[zone_read];
    zone_read = (uint8_t)((zone_read + 1U) % ZONE_QUEUE_LEN);
    zone_count--;
    return true;
}

uint8_t brush_algo_zone_drops(void)
{
    uint8_t drops = zone_drops;

    zone_drops = 0U;
    return drops;
}

void brush_algo_zone_clear(void)
{
    zone_read = 0U;
    zone_count = 0U;
    zone_drops = 0U;
}
