/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-02                  The lamps are at 30% at most, and fade between that and 10%.
 * 2026-12-02                  They fade in after a pause, and fade out from where they stand.
 * 2026-12-02                  The music pauses when the bristles have been lifted for 0.2 s.
 * 2026-12-02                  Unplugging starts no session: after the sample the device goes to standby.
 * 2026-12-02                  The factory menu blinks the count on the lamps and answers every press.
 * 2026-12-02                  Every press in the factory menu starts its five seconds over.
 * 2026-12-02                  While charging, the cell being charged blinks; no lamp runs along the rest.
 * 2026-12-02                  A battery found low is told when the session is over, not by ending it.
 */
#include "product.h"
#include "algo.h"
#include "battery.h"
#include "brush_algo.h"
#include "drv_adc.h"
#include "gt6699.h"
#include "imu.h"
#include "key.h"
#include "m68.h"
#include "outputs.h"
#include "pcf8563.h"
#include "proto.h"
#include "sensor_power.h"
#include "user_data.h"

#define LED_ALL 0x3FU
#define LIGHT_MIN 26U /* 10% */
#define LIGHT_MAX 77U /* 30% */
#define FADE_MS 500U
#define TIMEOUT_MS 10000U
#define BRUSH_DONE_MS 120000U
#define REBRUSH_LIMIT_MS 60000U
#define ZONE_DONE_MS 10000U
#define ZONE_HINT_MS 20000U
#define FACTORY_MS 5000U
#define FACTORY_BLINK_MS 100U /* On for this long and off for this long: 5 Hz. */
#define FACTORY_CONFIRM_MS 1000U
#define CHARGE_MS 1800000U
#define CHARGE_REST_MS 60000U
#define CHARGE_REST_SAMPLES 8U
#define CHARGE_BLINK_MS 500U /* On for this long and off for this long: 1 Hz. */
#define IDLE_SETTLE_MS 100U
#define IDLE_TIMEOUT_MS 2000U
#define LOW_VIBRATION_MS 900U
/* The low-battery hint after a session lasts this long, so that its prompt is over before the
   voice chip is stopped. The length of the prompt has not been measured. */
#define LOW_PROMPT_MS 3000U
#define COMPLETE_HOLD_MS 10000U
#define PREVIEW_MS 3000U
/* Without pressure for this long, the music pauses; it goes on when the pressure is back. Brushing
   has gaps in the pressure, a moment where a stroke turns and longer ones, up to 1.7 s. Replayed,
   the two recordings of 2026-12-02 pause the music 12 and 9 times in their two minutes. */
#define LIFT_PAUSE_MS 200U

enum sample_kind
{
    SAMPLE_NONE,
    SAMPLE_START,
    SAMPLE_CHARGE_BASE,
    SAMPLE_CHARGE_PERIOD,
    SAMPLE_UNPLUG,
    SAMPLE_END
};

enum shutdown_step
{
    SHUTDOWN_LIGHT,
    SHUTDOWN_HISTORY,
    SHUTDOWN_SETTINGS,
    SHUTDOWN_DRAIN,
    SHUTDOWN_SAMPLE
};

static const uint8_t zone_lamp[] = {4U, 6U, 1U, 3U, 2U, 5U};
static enum sample_kind sample_kind;
static enum shutdown_step shutdown_step;
static uint32_t phase_at;
static uint32_t charge_at;
static uint32_t sample_at;
static uint32_t quiet_at;
static uint32_t batch;
static uint32_t sample_sum;
static uint8_t sample_slots;
static uint8_t sample_count;
static bool quiet;
static bool batch_pending;
static bool charge_started;
static uint32_t charge_on_at;
static bool diagnostic_was_active;
static bool usb_was_in;

static uint8_t factory_count;
static bool factory_writing;
static bool factory_confirm;
static uint32_t factory_confirm_at;

static uint32_t last_brush_at;
static uint32_t light_at;
static uint16_t light_pos; /* Where the zone lamps stand: 0 is LIGHT_MIN, FADE_MS is LIGHT_MAX. */
static bool light_up;
static bool startup_voice;
static uint32_t fault_at;
static uint8_t fault_mask;
static bool field_was_in;
static uint32_t rebrush_start;
static uint32_t next_rebrush_light;
static uint8_t rebrush_lit;
static uint32_t next_hint;
static uint8_t next_zone;
static uint8_t resume_phase;
static bool preview;
static uint32_t preview_at;
static bool music_started;
static bool music_paused;
static int8_t music_speed;
static uint32_t pressed_at; /* When the bristles last had pressure on them. */
static uint8_t selected_track;
static bool track_dirty;
static uint8_t finished_zones;
static uint16_t finished_seconds;
static uint32_t finished_at;
static uint32_t stop_delay;
static uint8_t shutdown_colors[OUTPUTS_LED_RGB_BYTES];
static bool history_waiting;
static bool end_sample; /* This power-off ends a session: the level it left is sampled at the end. */
static bool low_pump;
static uint32_t low_ms;

static void _product_phase(uint8_t phase, uint32_t now)
{
    proto_status.phase = phase;
    phase_at = now;
}

static void _product_hint(uint8_t command, bool factory)
{
    user_settings_t settings = user_data_settings();

    if (factory || settings.mute == 0U)
    {
        (void)outputs_voice((uint8_t)(command + (settings.language == 1U ? 0x4FU : 0U)));
    }
}

static void _product_light(uint8_t mask, uint8_t red, uint8_t green, uint8_t blue)
{
    const uint8_t color[3] = {red, green, blue};

    outputs_led_set(mask, color);
}

/* The brightness so far along the way from LIGHT_MIN to LIGHT_MAX, the way taking FADE_MS. */
static uint8_t _product_fade_light(uint32_t pos)
{
    if (pos > FADE_MS)
    {
        pos = FADE_MS;
    }
    return (uint8_t)(LIGHT_MIN + (LIGHT_MAX - LIGHT_MIN) * pos / FADE_MS);
}

/* The brightness so long into the fade-out at power-off: down from where the lamps stood, as fast
   as they go from LIGHT_MAX to LIGHT_MIN in FADE_MS, and on below LIGHT_MIN until they are dark.
   From LIGHT_MAX that is LIGHT_MIN when FADE_MS is over; from LIGHT_MIN they are dark half way. */
static uint8_t _product_fade_out(uint32_t elapsed)
{
    uint32_t below;

    if (elapsed <= light_pos)
    {
        return _product_fade_light(light_pos - elapsed);
    }
    below = (LIGHT_MAX - LIGHT_MIN) * (elapsed - light_pos) / FADE_MS;
    return below >= LIGHT_MIN ? 0U : (uint8_t)(LIGHT_MIN - below);
}

static void _product_zone_lights(uint8_t done, uint8_t brightness, uint8_t blue_mask, bool blue_on)
{
    uint8_t i;
    uint8_t lamp;

    for (i = 0U; i < 6U; i++)
    {
        lamp = (uint8_t)(1U << (zone_lamp[i] - 1U));
        if ((blue_mask & lamp) != 0U)
        {
            _product_light(lamp, 0U, 0U, blue_on ? LIGHT_MAX : 0U);
        }
        else
        {
            _product_light(lamp, brightness, brightness, (done & (1U << i)) != 0U ? brightness : 0U);
        }
    }
}

static void _product_battery_lights(bool charging, uint32_t elapsed)
{
    uint8_t level = battery_level();
    uint8_t bars;
    uint8_t mask;
    uint8_t red;

    if (!charging && (level < BATTERY_LEVEL_1 || level == BATTERY_LEVEL_INVALID))
    {
        red = (level != BATTERY_LEVEL_INVALID && elapsed % 1000U < 500U) ? LIGHT_MAX : 0U;
        _product_light(LED_ALL & ~1U, 0U, 0U, 0U);
        _product_light(1U, red, 0U, 0U);
        return;
    }
    bars = level >= BATTERY_LEVEL_6 && level != BATTERY_LEVEL_INVALID ? 6U : 1U;
    if (level >= BATTERY_LEVEL_1 && level < BATTERY_LEVEL_6)
    {
        bars = (uint8_t)(level - BATTERY_LEVEL_1 + 1U);
    }
    mask = (uint8_t)((1U << bars) - 1U);
    /* While charging, the cell being charged blinks: the lamp after those of the level reached. At
       six cells there is none left, and the lamps look as they do when the battery is full. */
    if (charging && bars < 6U && elapsed % (2U * CHARGE_BLINK_MS) < CHARGE_BLINK_MS)
    {
        mask |= (uint8_t)(1U << bars);
    }
    _product_light((uint8_t)(LED_ALL & ~mask), 0U, 0U, 0U);
    _product_light(mask, LIGHT_MAX, LIGHT_MAX, LIGHT_MAX);
}

static void _product_charge_enable(bool on, uint32_t now)
{
    if (on && !outputs_charge_on())
    {
        charge_on_at = now;
    }
    if (outputs_charge_on() != on)
    {
        outputs_charge(on);
    }
}

static void _product_sample_stop(void)
{
    sample_kind = SAMPLE_NONE;
    imu_suspend_sampling(IMU_HOLD_PRODUCT, false);
}

static void _product_sample_start(enum sample_kind kind, uint32_t now)
{
    _product_charge_enable(false, now);
    outputs_boost(false);
    _product_light(LED_ALL, 0U, 0U, 0U);
    outputs_pump(0U, false);
    imu_suspend_sampling(IMU_HOLD_PRODUCT, true);
    sample_kind = kind;
    sample_at = now;
    quiet = false;
    batch_pending = false;
    sample_sum = 0U;
    sample_slots = 0U;
    sample_count = 0U;
}

static bool _product_sample_quiet(uint32_t now)
{
    if (!outputs_idle() || !imu_is_off() || !sensor_power_off() || user_data_busy())
    {
        quiet = false;
        return false;
    }
    if (!quiet)
    {
        quiet = true;
        quiet_at = now;
    }
    return now - quiet_at >= IDLE_SETTLE_MS;
}

static bool _product_sample_task(uint32_t now, bool *valid)
{
    bool periodic = sample_kind == SAMPLE_CHARGE_PERIOD;
    uint8_t slots = periodic ? CHARGE_REST_SAMPLES : 1U;
    uint32_t interval = CHARGE_REST_MS / CHARGE_REST_SAMPLES;
    uint32_t elapsed = now - sample_at;
    uint16_t millivolts;
    uint32_t seconds;

    *valid = false;
    if ((periodic && elapsed >= CHARGE_REST_MS) || (!periodic && elapsed >= IDLE_TIMEOUT_MS))
    {
        if (periodic && sample_count == slots)
        {
            seconds = pcf8563_calendar_fault() == PCF8563_TIME_OK ? pcf8563_seconds() : UINT32_MAX;
            *valid = battery_update_idle((uint16_t)((sample_sum + slots / 2U) / slots), seconds, true);
        }
        return true;
    }
    if (!_product_sample_quiet(now))
    {
        batch_pending = false;
        sample_count = 0U;
        sample_sum = 0U;
        return false;
    }
    if (batch_pending && drv_adc_batch_result(batch, &millivolts))
    {
        batch_pending = false;
        if (!periodic)
        {
            seconds = pcf8563_calendar_fault() == PCF8563_TIME_OK ? pcf8563_seconds() : UINT32_MAX;
            *valid = battery_update_idle(millivolts, seconds, sample_kind == SAMPLE_CHARGE_BASE);
            return true;
        }
        if (millivolts != UINT16_MAX)
        {
            sample_sum += millivolts;
            sample_count++;
        }
    }
    if (!batch_pending && sample_slots < slots && (!periodic || elapsed >= sample_slots * interval + interval / 2U))
    {
        batch = drv_adc_request_fresh();
        batch_pending = true;
        sample_slots++;
    }
    return false;
}

static void _product_enter_charge(uint32_t now)
{
    _product_sample_stop();
    outputs_pump(0U, false);
    _product_phase(PROTO_PHASE_CHARGE, now);
    charge_started = false;
    if (battery_level() == BATTERY_LEVEL_INVALID)
    {
        _product_sample_start(SAMPLE_CHARGE_BASE, now);
    }
}

static void _product_enter_unplug(uint32_t now)
{
    battery_end_charge();
    factory_count = 0U;
    factory_confirm = false;
    factory_writing = false;
    _product_phase(PROTO_PHASE_UNPLUG, now);
    _product_sample_start(SAMPLE_UNPLUG, now);
}

static void _product_release_brush(void)
{
    imu_request(IMU_USER_PRODUCT, false);
    m68_enable(false);
    gt6699_probe(false);
}

static void _product_start_brush(uint32_t now)
{
    imu_request(IMU_USER_PRODUCT, true);
    m68_enable(true);
    gt6699_probe(true);
    outputs_boost(true);
    outputs_pump(user_data_settings().pump, true);
    selected_track = user_data_settings().track;
    track_dirty = false;
    music_started = false;
    music_paused = false;
    music_speed = ALGO_SPEED_NONE;
    pressed_at = now;
    preview = false;
    history_waiting = false;
    fault_mask = 0U;
    field_was_in = false;
    startup_voice = true;
    light_up = true;
    light_pos = 0U;
    light_at = now;
    _product_light(LED_ALL, LIGHT_MIN, LIGHT_MIN, 0U);
    last_brush_at = now;
    next_hint = ZONE_HINT_MS;
    next_zone = 1U;
    finished_seconds = 0U;
    finished_zones = 0U;
    _product_phase(PROTO_PHASE_POWER_ON, now);
}

static uint8_t _product_done_zones(const brush_algo_status_t *brush)
{
    uint8_t mask = 0U;
    uint8_t i;

    for (i = 0U; i < 6U; i++)
    {
        if (brush->zone_ms[i] >= ZONE_DONE_MS)
        {
            mask |= (uint8_t)(1U << i);
        }
    }
    return mask;
}

static void _product_begin_shutdown(uint32_t now, bool complete)
{
    uint8_t phase = proto_status.phase;
    uint8_t light;

    /* The fade-out starts from where the lamps stand. Only a session follows that; whatever is lit
       outside one is at LIGHT_MAX. */
    if (phase != PROTO_PHASE_POWER_ON && phase != PROTO_PHASE_BRUSH && phase != PROTO_PHASE_REBRUSH)
    {
        light_pos = FADE_MS;
    }
    if (complete)
    {
        /* White at the brightness the lamps have right now; it rises from there while they are held. */
        light = _product_fade_light(light_pos);
        _product_light(LED_ALL, light, light, light);
    }
    else if (phase == PROTO_PHASE_LOW_BATT)
    {
        _product_light(1U, LIGHT_MAX, 0U, 0U);
    }
    outputs_led_get(shutdown_colors);
    _product_sample_stop();
    _product_charge_enable(false, now);
    if (complete)
    {
        outputs_pump(0U, false);
    }
    else
    {
        (void)outputs_voice(0U);
    }
    shutdown_step = SHUTDOWN_LIGHT;
    stop_delay = complete ? COMPLETE_HOLD_MS : 0U;
    end_sample = false;
    _product_phase(PROTO_PHASE_POWER_OFF, now);
}

/* The low-battery hint: lamp 1 red at 1 Hz and two short runs of the pump, then power-off. It lasts
   LOW_VIBRATION_MS, or LOW_PROMPT_MS where a prompt goes with it. */
static void _product_low_start(uint32_t now, uint32_t duration)
{
    low_pump = true;
    low_ms = duration;
    outputs_boost(true);
    outputs_pump(user_data_settings().pump, false);
    _product_phase(PROTO_PHASE_LOW_BATT, now);
}

/* The level a session has left, sampled when its power-off was done and the loads were off. A
   battery that has become low is told now: brushing is not cut short for it. One that is down to
   protection gets the lamp and the pump without the prompt, as it does when that ends a session. */
static void _product_after_end_sample(uint32_t now, bool valid)
{
    uint8_t level = battery_level();

    if (valid && level == BATTERY_LEVEL_LOW)
    {
        _product_hint(0x0EU, false);
        _product_low_start(now, LOW_PROMPT_MS);
    }
    else if (valid && level == BATTERY_LEVEL_PROTECT)
    {
        _product_low_start(now, LOW_VIBRATION_MS);
    }
    else
    {
        _product_phase(PROTO_PHASE_STANDBY, now);
    }
}

static void _product_pause_music(void)
{
    (void)outputs_voice(0xE0U);
    music_paused = true;
    preview = false;
}

static void _product_end_brush(uint32_t now, uint8_t zones, bool completed, bool protect)
{
    const brush_algo_status_t *brush = brush_algo_status();
    uint32_t seconds = brush->brush_ms / 1000U;

    finished_seconds = seconds > UINT16_MAX ? UINT16_MAX : (uint16_t)seconds;
    finished_zones = zones;
    finished_at = pcf8563_calendar_fault() == PCF8563_TIME_OK ? pcf8563_seconds() : UINT32_MAX;
    history_waiting = finished_seconds >= 30U;
    if (completed)
    {
        /* The white lamps stay for COMPLETE_HOLD_MS. Only the closing prompt is heard meanwhile. */
        _product_pause_music();
        _product_hint(0x0DU, false);
    }
    if (protect)
    {
        /* The session is cut short. The lamp and the pump say so, without a prompt. */
        _product_release_brush();
        _product_low_start(now, LOW_VIBRATION_MS);
    }
    else
    {
        _product_begin_shutdown(now, completed);
        end_sample = true;
    }
}

static void _product_shutdown_lights(uint8_t brightness)
{
    uint8_t i;
    const uint8_t *color;

    for (i = 0U; i < 6U; i++)
    {
        color = &shutdown_colors[3U * i];
        _product_light((uint8_t)(1U << i), color[0] != 0U ? brightness : 0U,
                       color[1] != 0U ? brightness : 0U, color[2] != 0U ? brightness : 0U);
    }
}

static void _product_shutdown(const product_inputs_t *in)
{
    uint32_t elapsed = in->now - phase_at;
    uint8_t result;
    bool cut;
    bool valid;
    user_settings_t settings;

    switch (shutdown_step)
    {
    case SHUTDOWN_LIGHT:
        if (stop_delay != 0U)
        {
            cut = in->usb || (in->keys & (KEY_EVT_SHORT | KEY_EVT_LONG_3S)) != 0U;
            if (elapsed < stop_delay && !cut)
            {
                _product_shutdown_lights(_product_fade_light(light_pos + elapsed));
                return;
            }
            if (cut)
            {
                /* Dark at once. The half second of the fade still passes before the IMU is shut down
                   and Flash is written, as it does when a pause runs out. */
                _product_light(LED_ALL, 0U, 0U, 0U);
                outputs_led_get(shutdown_colors);
            }
            (void)outputs_voice(0U);
            phase_at = in->now;
            elapsed = 0U;
            stop_delay = 0U;
            /* Held, the lamps have long reached LIGHT_MAX. */
            light_pos = FADE_MS;
        }
        if (outputs_boost_on() && elapsed < FADE_MS)
        {
            _product_shutdown_lights(_product_fade_out(elapsed));
            return;
        }
        _product_light(LED_ALL, 0U, 0U, 0U);
        outputs_pump(0U, false);
        imu_request(IMU_USER_PRODUCT, false);
        imu_suspend_sampling(IMU_HOLD_PRODUCT, true);
        shutdown_step = SHUTDOWN_HISTORY;
        break;
    case SHUTDOWN_HISTORY:
        if (!imu_is_off() || user_data_busy())
        {
            return;
        }
        if (history_waiting)
        {
            result = user_data_record(finished_at, finished_seconds, finished_zones);
            if (result == USER_BUSY)
            {
                return;
            }
            history_waiting = false;
        }
        shutdown_step = SHUTDOWN_SETTINGS;
        break;
    case SHUTDOWN_SETTINGS:
        if (user_data_busy())
        {
            return;
        }
        if (track_dirty)
        {
            settings = user_data_settings();
            settings.track = selected_track;
            if (user_data_save_settings(&settings) == USER_BUSY)
            {
                return;
            }
            track_dirty = false;
        }
        shutdown_step = SHUTDOWN_DRAIN;
        break;
    case SHUTDOWN_DRAIN:
        if (user_data_busy())
        {
            return;
        }
        (void)brush_algo_save_bias();
        _product_release_brush();
        outputs_boost(false);
        if (outputs_idle() && sensor_power_off())
        {
            imu_suspend_sampling(IMU_HOLD_PRODUCT, false);
            if (in->usb && in->raw_usb)
            {
                _product_enter_charge(in->now);
            }
            else if (end_sample && !in->usb && !in->raw_usb)
            {
                /* A session is over and its loads are off: the only time the level it left can
                   be sampled. Not with the charger there, which samples in its own time. */
                end_sample = false;
                _product_sample_start(SAMPLE_END, in->now);
                shutdown_step = SHUTDOWN_SAMPLE;
            }
            else
            {
                _product_phase(PROTO_PHASE_STANDBY, in->now);
            }
        }
        break;
    case SHUTDOWN_SAMPLE:
        if (in->usb || in->raw_usb)
        {
            /* The charger has come. Standby sends the device on to charging. */
            _product_sample_stop();
            _product_phase(PROTO_PHASE_STANDBY, in->now);
        }
        else if (_product_sample_task(in->now, &valid))
        {
            _product_sample_stop();
            _product_after_end_sample(in->now, valid);
        }
        break;
    default:
        break;
    }
}

static void _product_music(const brush_algo_status_t *brush, uint32_t now)
{
    if (brush->pressed)
    {
        pressed_at = now;
    }
    if (brush_algo_take_tap())
    {
        selected_track = selected_track >= 0x3AU ? 0x30U : selected_track + 1U;
        track_dirty = true;
        (void)outputs_voice(selected_track);
        (void)outputs_voice(0xCCU);
        preview_at = now;
        preview = true;
        music_started = true;
        music_paused = false;
        music_speed = 0;
    }
    if (preview && brush->brushing)
    {
        preview = false;
        music_speed = ALGO_SPEED_NONE;
    }
    if (preview)
    {
        if (now - preview_at >= PREVIEW_MS)
        {
            _product_pause_music();
        }
        return;
    }
    if (brush->speed == ALGO_SPEED_PAUSE)
    {
        if (music_started && !music_paused)
        {
            _product_pause_music();
        }
        return;
    }
    if (!brush->pressed || brush->speed < -2 || brush->speed > 12)
    {
        /* No speed step to follow: a track left paused goes on once the brushing is real. One that
           plays is paused when the bristles have been lifted for LIFT_PAUSE_MS; a preview is over
           by now, it runs its own time. */
        if (music_started && music_paused && brush->brushing)
        {
            (void)outputs_voice(0xE1U);
            music_paused = false;
            music_speed = ALGO_SPEED_NONE;
        }
        else if (music_started && !music_paused && now - pressed_at >= LIFT_PAUSE_MS)
        {
            _product_pause_music();
        }
        return;
    }
    if (!music_started)
    {
        (void)outputs_voice(selected_track);
        music_started = true;
        music_paused = false;
        music_speed = ALGO_SPEED_NONE;
    }
    else if (music_paused)
    {
        (void)outputs_voice(0xE1U);
        music_paused = false;
        music_speed = ALGO_SPEED_NONE;
    }
    if (music_speed != brush->speed)
    {
        (void)outputs_voice((uint8_t)(0xCC + brush->speed));
        music_speed = brush->speed;
    }
}

static void _product_zone_hint(uint32_t brush_ms, uint8_t done)
{
    uint8_t i;
    uint8_t zone;

    if (brush_ms < next_hint)
    {
        return;
    }
    next_hint += ZONE_HINT_MS;
    for (i = 0U; i < 6U; i++)
    {
        zone = next_zone;
        next_zone = (next_zone + 1U) % 6U;
        if ((done & (1U << zone)) == 0U)
        {
            _product_hint((uint8_t)(0x06U + zone), false);
            return;
        }
    }
}

static void _product_brush_lights(const brush_algo_status_t *brush, uint8_t zones, uint32_t now)
{
    uint8_t current_faults = 0U;
    uint8_t new_faults;
    uint8_t light;
    uint32_t elapsed = now - light_at;
    bool field = gt6699_field();

    if (startup_voice)
    {
        _product_hint(0x05U, false);
        startup_voice = false;
    }
    if (field && !field_was_in)
    {
        _product_hint(0x02U, false);
    }
    field_was_in = field;
    if (m68_uncalibrated() || m68_no_ack() || m68_bad_state())
    {
        current_faults |= 1U;
    }
    if (imu_failed())
    {
        current_faults |= 2U;
    }
    if (pcf8563_failed())
    {
        current_faults |= 4U;
    }
    if (gt6699_failed() || user_data_nfc_error())
    {
        current_faults |= 8U;
    }
    if (outputs_boost_ready())
    {
        new_faults = (uint8_t)(current_faults & ~fault_mask);
        if (new_faults != 0U)
        {
            fault_at = now;
            fault_mask |= new_faults;
        }
        /* LIGHT_MIN while the brushing is real, LIGHT_MAX otherwise. The lamps take FADE_MS from one
           to the other and turn back from wherever they are when the brushing changes on the way.
           After power-on they rise all the way first. After a pause they start from LIGHT_MIN. */
        if (light_up || !brush->brushing)
        {
            light_pos = elapsed >= FADE_MS - light_pos ? FADE_MS : (uint16_t)(light_pos + elapsed);
            light_up = light_up && light_pos != FADE_MS;
        }
        else
        {
            light_pos = elapsed >= light_pos ? 0U : (uint16_t)(light_pos - elapsed);
        }
    }
    light_at = now;
    light = _product_fade_light(light_pos);
    _product_zone_lights(zones, light, now - fault_at < 3000U ? fault_mask : 0U, (now - fault_at) % 1000U < 500U);
}

static void _product_brush(const product_inputs_t *in)
{
    const brush_algo_status_t *brush = brush_algo_status();
    uint8_t phase = proto_status.phase;
    uint8_t zones = _product_done_zones(brush);
    uint32_t elapsed = in->now - phase_at;
    uint8_t level = battery_level();

    if (in->usb || (in->keys & KEY_EVT_LONG_3S) != 0U)
    {
        _product_end_brush(in->now, zones, false, false);
        return;
    }
    /* Only a battery down to protection ends the session. One that is merely low is told when the
       session is over. So far nothing samples the level while a session runs. */
    if (level == BATTERY_LEVEL_PROTECT)
    {
        _product_end_brush(in->now, zones, false, true);
        return;
    }
    if (phase == PROTO_PHASE_PAUSE)
    {
        /* The pump is off and the lamps are dark. Only the key continues the session. */
        if (elapsed >= TIMEOUT_MS)
        {
            _product_end_brush(in->now, zones, false, false);
        }
        else if ((in->keys & KEY_EVT_SHORT) != 0U)
        {
            /* The music stays paused: _product_music() resumes it once the brushing is real. The
               lamps come back at LIGHT_MIN, as at power-on, and go from there to where they belong. */
            outputs_pump(user_data_settings().pump, true);
            last_brush_at = in->now;
            light_pos = 0U;
            light_at = in->now;
            _product_phase(resume_phase, in->now);
        }
        return;
    }
    if (in->now - last_brush_at >= TIMEOUT_MS)
    {
        _product_end_brush(in->now, zones, false, false);
        return;
    }
    if (brush->brushing)
    {
        last_brush_at = in->now;
        if (phase == PROTO_PHASE_POWER_ON)
        {
            _product_phase(PROTO_PHASE_BRUSH, in->now);
            phase = PROTO_PHASE_BRUSH;
        }
    }
    if ((in->keys & KEY_EVT_SHORT) != 0U)
    {
        resume_phase = phase;
        outputs_pump(0U, false);
        _product_light(LED_ALL, 0U, 0U, 0U);
        _product_pause_music();
        _product_phase(PROTO_PHASE_PAUSE, in->now);
        return;
    }
    if (phase == PROTO_PHASE_BRUSH && brush->brush_ms >= BRUSH_DONE_MS)
    {
        if (zones == LED_ALL)
        {
            _product_end_brush(in->now, zones, true, false);
            return;
        }
        /* The rebrush starts here without a stop: the pump and the music go on. */
        _product_hint(0x0CU, false);
        rebrush_start = brush->brush_ms;
        next_rebrush_light = rebrush_start + ZONE_DONE_MS;
        rebrush_lit = zones;
        _product_phase(PROTO_PHASE_REBRUSH, in->now);
    }
    else if (phase == PROTO_PHASE_REBRUSH && (zones == LED_ALL || brush->brush_ms - rebrush_start >= REBRUSH_LIMIT_MS))
    {
        _product_end_brush(in->now, zones, true, false);
        return;
    }
    else
    {
        if (phase != PROTO_PHASE_REBRUSH)
        {
            _product_zone_hint(brush->brush_ms, zones);
        }
        _product_music(brush, in->now);
    }
    if (proto_status.phase == PROTO_PHASE_REBRUSH)
    {
        if (brush->brush_ms >= next_rebrush_light)
        {
            next_rebrush_light += ZONE_DONE_MS;
            rebrush_lit = zones;
        }
        zones = rebrush_lit;
    }
    _product_brush_lights(brush, zones, in->now);
}

static void _product_enter_factory(uint32_t now)
{
    factory_count = 0U;
    factory_writing = false;
    factory_confirm = false;
    _product_phase(PROTO_PHASE_FACTORY, now);
    _product_hint(0x03U, true);
}

static uint8_t _product_factory_save(uint8_t choice)
{
    user_settings_t settings = user_data_settings();

    switch (choice)
    {
    case 1U:
    case 2U:
        settings.language = choice - 1U;
        settings.mute = 0U;
        break;
    case 3U:
    case 4U:
        settings.mute = 1U;
        break;
    case 5U:
        settings.pump = 40U;
        break;
    case 6U:
        settings.pump = 80U;
        break;
    case 7U:
        return user_data_restore();
    default:
        return USER_PARAM;
    }
    return user_data_save_settings(&settings);
}

/* The presses counted so far, on lamps that blink at 5 Hz: none yet is all six lamps green, one to
   six is the lamp of that number green, seven is lamp 1 purple. */
static void _product_factory_lights(uint32_t elapsed)
{
    uint8_t light = elapsed % (2U * FACTORY_BLINK_MS) < FACTORY_BLINK_MS ? LIGHT_MAX : 0U;
    uint8_t mask = factory_count == 0U ? LED_ALL : (uint8_t)(1U << ((factory_count - 1U) % 6U));
    bool purple = factory_count > 6U;

    _product_light((uint8_t)(LED_ALL & ~mask), 0U, 0U, 0U);
    _product_light(mask, purple ? light : 0U, purple ? 0U : light, purple ? light : 0U);
}

static void _product_factory(const product_inputs_t *in)
{
    uint8_t result;

    if (factory_confirm)
    {
        if (in->now - factory_confirm_at >= FACTORY_CONFIRM_MS)
        {
            _product_phase(PROTO_PHASE_CHARGE, in->now);
            return;
        }
        _product_light(LED_ALL, 0U, LIGHT_MAX, 0U);
        return;
    }
    /* The lamps go on showing the count until it has been saved. */
    _product_factory_lights(in->now - phase_at);
    if (factory_writing)
    {
        result = user_data_result();
        if (result == USER_PENDING)
        {
            return;
        }
        if (result == USER_OK)
        {
            _product_hint(0x04U, true);
            factory_confirm = true;
            factory_confirm_at = in->now;
        }
        else
        {
            _product_phase(PROTO_PHASE_CHARGE, in->now);
        }
        return;
    }
    /* The count is settled once the key has been left alone for FACTORY_MS. A press that is still
       being made when they run out counts as well: it is taken when the key comes up. */
    if (in->now - phase_at < FACTORY_MS || key_is_down() || (in->keys & KEY_EVT_SHORT) != 0U)
    {
        if ((in->keys & KEY_EVT_SHORT) != 0U)
        {
            if (factory_count == 7U)
            {
                /* An eighth press is one too many: out at once, with nothing saved. */
                _product_phase(PROTO_PHASE_CHARGE, in->now);
                return;
            }
            factory_count++;
            /* Every press starts the time over, and the blinking with it, so that the lamp of the
               new count lights at once. */
            phase_at = in->now;
            _product_hint(0x03U, true);
        }
        return;
    }
    result = _product_factory_save(factory_count);
    if (result == USER_PENDING)
    {
        factory_writing = true;
    }
    else if (result != USER_BUSY)
    {
        _product_phase(PROTO_PHASE_CHARGE, in->now);
    }
}

static void _product_after_idle_sample(uint32_t now, bool valid)
{
    uint8_t level = battery_level();

    if (!valid || level == BATTERY_LEVEL_PROTECT)
    {
        _product_begin_shutdown(now, false);
    }
    else if (level == BATTERY_LEVEL_LOW)
    {
        _product_low_start(now, LOW_VIBRATION_MS);
    }
    else
    {
        _product_start_brush(now);
    }
}

static void _product_charging(const product_inputs_t *in)
{
    bool valid;

    if (!in->raw_usb || !in->usb)
    {
        _product_charge_enable(false, in->now);
        if (!in->usb)
        {
            _product_enter_unplug(in->now);
        }
        else if (sample_kind != SAMPLE_NONE)
        {
            _product_sample_start(sample_kind, in->now);
        }
        else
        {
            /* Raw USB lost while debounce still holds: stop frozen charge LEDs. */
            outputs_boost(false);
            _product_light(LED_ALL, 0U, 0U, 0U);
        }
        return;
    }
    if (proto_status.phase == PROTO_PHASE_CHARGE && (in->keys & KEY_EVT_LONG_5S) != 0U)
    {
        _product_sample_stop();
        _product_enter_factory(in->now);
    }
    if (sample_kind != SAMPLE_NONE && _product_sample_task(in->now, &valid))
    {
        _product_sample_stop();
        charge_started = false;
    }
    if (sample_kind == SAMPLE_NONE)
    {
        if (!charge_started)
        {
            charge_at = in->now;
            charge_started = true;
        }
        if (in->now - charge_at >= CHARGE_MS && proto_status.phase == PROTO_PHASE_CHARGE)
        {
            _product_sample_start(SAMPLE_CHARGE_PERIOD, in->now);
        }
        else
        {
            _product_charge_enable(true, in->now);
            outputs_boost(true);
            if (in->now - charge_on_at >= IDLE_SETTLE_MS && in->charge_done)
            {
                battery_mark_full();
            }
        }
    }
    if (proto_status.phase == PROTO_PHASE_FACTORY)
    {
        _product_factory(in);
    }
    else if (sample_kind == SAMPLE_NONE)
    {
        _product_battery_lights(true, in->now - charge_at);
    }
}

static void _product_low(const product_inputs_t *in)
{
    uint32_t elapsed = in->now - phase_at;
    bool on = elapsed < 200U || (elapsed >= 700U && elapsed < LOW_VIBRATION_MS);

    if (in->usb || elapsed >= low_ms)
    {
        outputs_pump(0U, false);
        _product_begin_shutdown(in->now, false);
        return;
    }
    if (on != low_pump)
    {
        outputs_pump(on ? user_data_settings().pump : 0U, false);
        low_pump = on;
    }
    _product_battery_lights(false, elapsed);
}

static void _product_start_sample(const product_inputs_t *in)
{
    bool valid;

    if ((in->keys & KEY_EVT_LONG_3S) != 0U)
    {
        _product_begin_shutdown(in->now, false);
        return;
    }
    if (_product_sample_task(in->now, &valid))
    {
        _product_sample_stop();
        _product_after_idle_sample(in->now, valid);
    }
}

void product_enter_diagnostic(void)
{
    diagnostic_was_active = true;
    _product_sample_stop();
    _product_release_brush();
    brush_algo_discard();
    outputs_stop();
    track_dirty = false;
    history_waiting = false;
    _product_phase(PROTO_PHASE_STANDBY, 0U);
}

void product_task(const product_inputs_t *in)
{
    bool valid;

    if (usb_was_in && !in->usb)
    {
        battery_end_charge();
    }
    usb_was_in = in->usb;
    if (proto_diagnostic())
    {
        return;
    }
    if (diagnostic_was_active)
    {
        diagnostic_was_active = false;
        if (in->usb && in->raw_usb)
        {
            _product_enter_charge(in->now);
        }
        else
        {
            _product_begin_shutdown(in->now, false);
        }
        return;
    }
    switch (proto_status.phase)
    {
    case PROTO_PHASE_STANDBY:
        if (in->usb && in->raw_usb)
        {
            _product_enter_charge(in->now);
        }
        else if (!in->raw_usb && (in->keys & KEY_EVT_SHORT) != 0U && sample_kind == SAMPLE_NONE)
        {
            _product_sample_start(SAMPLE_START, in->now);
        }
        else if (!in->raw_usb && sample_kind == SAMPLE_START)
        {
            _product_start_sample(in);
        }
        break;
    case PROTO_PHASE_POWER_ON:
    case PROTO_PHASE_BRUSH:
    case PROTO_PHASE_PAUSE:
    case PROTO_PHASE_REBRUSH:
        _product_brush(in);
        break;
    case PROTO_PHASE_LOW_BATT:
        _product_low(in);
        break;
    case PROTO_PHASE_CHARGE:
    case PROTO_PHASE_FACTORY:
        _product_charging(in);
        break;
    case PROTO_PHASE_UNPLUG:
        if (in->usb && in->raw_usb)
        {
            _product_enter_charge(in->now);
        }
        else if (!in->raw_usb && sample_kind != SAMPLE_NONE && _product_sample_task(in->now, &valid))
        {
            /* The sample only settles the level. Unplugging starts no session and shows nothing,
               whatever the level: no power-on, no battery screen, no low-battery hint. */
            _product_begin_shutdown(in->now, false);
        }
        break;
    case PROTO_PHASE_POWER_OFF:
        _product_shutdown(in);
        break;
    default:
        break;
    }
}

bool product_can_sleep(void)
{
    return proto_status.phase == PROTO_PHASE_STANDBY && sample_kind == SAMPLE_NONE && !diagnostic_was_active;
}

uint8_t product_track(void)
{
    return track_dirty ? selected_track : user_data_settings().track;
}
