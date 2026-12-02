/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-01                  Detect the double knock.
 * 2026-12-02                  A double knock needs the bristles free of pressure.
 * 2026-12-02                  The zones and the speed step are no longer stubs.
 */
#include "algo.h"
#include "algo_speed.h"
#include "algo_zone.h"

#include <string.h>

/* The double knock: the brush, held in the hand, is knocked twice against something.

   A knock is a jump of the acceleration from one sample to the next, with a change of the angular
   rate within a few samples of it. An impact without that change is not a knock and is left out
   altogether. Two knocks make a double knock when the second follows the first after
   TAP_GAP_MIN_MS to TAP_GAP_MAX_MS, points the same way and is of similar strength, and there was
   no knock for TAP_QUIET_MS before the first. A knock right after a double knock is not quiet
   before it, so three knocks in a row give one event.

   Nothing may press on the bristles meanwhile, from TAP_FREE_MS before the first knock until the
   second is confirmed. Brushing knocks too, where a stroke turns, one stroke apart, and for a
   moment the pressure is gone right there: the pressure at the two knocks alone would let such a
   pair through, the time before the first knock does not. The caller reports pressure all the
   time when the pressure sensor has failed, and then there is no double knock.

   The two thresholds are in half counts per sample and hold for 104 Hz, +-8 g and +-1000 dps. They
   and the times come from recordings of 53 double knocks, 1.5 g to 8.5 g each knock, with the pump
   running and without; tools/tap_replay runs this file over such recordings. TAP_FREE_MS is a
   first value, from one recording of brushing at about 3 strokes a second that changed the track. */
#define TAP_ACCEL_MIN  2458  /* 1.2 g: the smallest change of acceleration that starts an impact. */
#define TAP_GYRO_MIN   786   /* 55 dps: the smallest change of angular rate that makes it a knock. */
#define TAP_SHOCK_MS   60U   /* What follows the onset this closely belongs to the same impact. */
#define TAP_GYRO_MS    40U   /* How long after the onset the angular rate may take to change. */
#define TAP_GAP_MIN_MS 120U  /* From the onset of the first knock to the onset of the second. */
#define TAP_GAP_MAX_MS 450U
#define TAP_QUIET_MS   300U
#define TAP_FREE_MS    400U  /* Nothing presses on the bristles for this long before the first knock. */
#define TAP_RATIO_MAX  3U    /* The stronger knock over the weaker one. */
#define TAP_FAR        0xFFFFU

typedef struct
{
    int16_t accel1[3];    /* Acceleration of the sample before this one. */
    int16_t accel2[3];    /* And of the one before that. */
    int16_t gyro1[3];     /* Angular rate of the sample before this one. */
    int16_t base[3];      /* Acceleration two samples before the onset of the impact in progress. */
    int16_t way[3];       /* Where that impact points: its largest departure from base, in quarter counts. */
    int16_t way1[3];      /* The same for the first knock. */
    uint32_t peak;        /* Largest squared change of acceleration of the impact in progress. */
    uint32_t peak1;       /* The same for the first knock. */
    uint32_t turn;        /* Largest squared change of angular rate of the impact in progress. */
    uint16_t count;       /* Sample count of the sample before this one. */
    uint16_t period_us;   /* The period the six times below were worked out for. */
    uint16_t shock;       /* In samples. */
    uint16_t gyro_window;
    uint16_t gap_min;
    uint16_t gap_max;
    uint16_t quiet;
    uint16_t free_window;
    uint16_t since_onset; /* Samples since the onset of the last impact. */
    uint16_t since_knock; /* Samples since the onset of the last knock. */
    uint16_t free;        /* Samples in a row without pressure, this one included. */
    uint8_t history;      /* Samples in a row so far, up to 2. */
    bool impact;          /* An impact is waiting to be judged. */
    bool first;           /* A first knock is waiting for the second. */
} tap_t;

static tap_t tap;

static uint16_t _algo_tap_samples(uint32_t ms, uint16_t period_us)
{
    uint32_t samples = (ms * 1000U + period_us / 2U) / period_us;

    return samples == 0U ? 1U : (uint16_t)samples;
}

/* Forget everything. The first knock after this has to wait out the quiet time like any other, and
   the time without pressure starts again. */
static void _algo_tap_restart(uint16_t period_us)
{
    memset(&tap, 0, sizeof(tap));
    tap.period_us = period_us;
    tap.since_onset = TAP_FAR;
    if (period_us != 0U)
    {
        tap.shock = _algo_tap_samples(TAP_SHOCK_MS, period_us);
        tap.gyro_window = _algo_tap_samples(TAP_GYRO_MS, period_us);
        tap.gap_min = _algo_tap_samples(TAP_GAP_MIN_MS, period_us);
        tap.gap_max = _algo_tap_samples(TAP_GAP_MAX_MS, period_us);
        tap.quiet = _algo_tap_samples(TAP_QUIET_MS, period_us);
        tap.free_window = _algo_tap_samples(TAP_FREE_MS, period_us);
    }
}

/* Halved, so that the three squares of a full-scale jump still add up in 32 bits. */
static uint32_t _algo_tap_change(const int16_t *now, const int16_t *before)
{
    uint32_t sum = 0U;
    int32_t d;
    uint8_t i;

    for (i = 0U; i < 3U; i++)
    {
        d = ((int32_t)now[i] - before[i]) / 2;
        sum += (uint32_t)(d * d);
    }
    return sum;
}

static uint32_t _algo_tap_size(const int16_t *v)
{
    return (uint32_t)((int32_t)v[0] * v[0] + (int32_t)v[1] * v[1] + (int32_t)v[2] * v[2]);
}

/* Take this sample as where the impact points if it lies further from base than what is kept. The
   pulse of a knock is shorter than a sample and may sit in one sample or be split over two, and the
   threshold may catch its first sample or its second: the largest of three samples holds for all. */
static void _algo_tap_way(const int16_t *accel)
{
    int16_t v[3];
    uint8_t i;

    for (i = 0U; i < 3U; i++)
    {
        v[i] = (int16_t)(((int32_t)accel[i] - tap.base[i]) / 4);
    }
    if (_algo_tap_size(v) > _algo_tap_size(tap.way))
    {
        memcpy(tap.way, v, sizeof(tap.way));
    }
}

/* The second knock points the same way as the first, within 60 degrees, and neither is more than
   TAP_RATIO_MAX times the other. */
static bool _algo_tap_alike(void)
{
    int32_t dot = (int32_t)tap.way1[0] * tap.way[0] + (int32_t)tap.way1[1] * tap.way[1] + (int32_t)tap.way1[2] * tap.way[2];
    uint32_t strong = tap.peak > tap.peak1 ? tap.peak : tap.peak1;
    uint32_t weak = tap.peak > tap.peak1 ? tap.peak1 : tap.peak;

    if (dot <= 0 || 4U * (uint64_t)dot * (uint64_t)dot < (uint64_t)_algo_tap_size(tap.way1) * _algo_tap_size(tap.way))
    {
        return false;
    }
    return strong / (TAP_RATIO_MAX * TAP_RATIO_MAX) <= weak;
}

/* Nothing has pressed on the bristles since TAP_FREE_MS before the onset of the first knock, which
   was since_first samples ago. tap.free counts this sample too: what it has over since_first is the
   run of samples without pressure that ended with that onset. */
static bool _algo_tap_free(uint16_t since_first)
{
    return (uint32_t)tap.free > (uint32_t)since_first + tap.free_window;
}

/* The impact has had its time to show a change of angular rate. Returns true for a double knock. */
static bool _algo_tap_judge(void)
{
    uint16_t gap = TAP_FAR;
    uint16_t since_first = tap.since_knock;

    if (tap.turn < (uint32_t)TAP_GYRO_MIN * TAP_GYRO_MIN)
    {
        return false;
    }
    if (tap.since_knock < TAP_FAR)
    {
        gap = tap.since_knock > tap.since_onset ? (uint16_t)(tap.since_knock - tap.since_onset) : 0U;
    }
    tap.since_knock = tap.since_onset;
    if (tap.first && gap >= tap.gap_min && gap <= tap.gap_max && _algo_tap_alike() && _algo_tap_free(since_first))
    {
        tap.first = false;
        return true;
    }
    /* Not a second knock. It is a first one if it was quiet before it. */
    tap.first = gap >= tap.quiet;
    if (tap.first)
    {
        memcpy(tap.way1, tap.way, sizeof(tap.way1));
        tap.peak1 = tap.peak;
    }
    return false;
}

void algo_reset(void)
{
    _algo_tap_restart(0U);
    algo_zone_reset();
    algo_speed_reset();
}

/* Stillness itself is not judged yet: never still, so that true brushing is pressure alone, as
   before. This call is the one that sees every sample, paused or not, pressed or not, so the
   attitude the zones go by is followed here. */
bool algo_still_feed(const algo_in_t *in)
{
    algo_zone_track(in);
    return false;
}

bool algo_zone_feed(const algo_in_t *in, zone_out_t *out)
{
    return algo_zone_judge(in, out);
}

int8_t algo_speed_feed(const algo_in_t *in)
{
    return algo_speed_step(in);
}

bool algo_tap_feed(const algo_in_t *in)
{
    const int16_t accel[3] = {in->sample->ax, in->sample->ay, in->sample->az};
    const int16_t gyro[3] = {in->sample->gx, in->sample->gy, in->sample->gz};
    uint32_t change;
    uint32_t turn;
    bool event = false;

    if (in->period_us == 0U)
    {
        return false;
    }
    /* Samples were skipped, or the period is another one: what is kept no longer fits. */
    if (in->period_us != tap.period_us || (tap.history != 0U && (uint16_t)(in->count - tap.count) != 1U))
    {
        _algo_tap_restart(in->period_us);
    }
    tap.count = in->count;
    if (in->pressed != 0U)
    {
        tap.free = 0U;
    }
    else if (tap.free < TAP_FAR)
    {
        tap.free++;
    }
    if (tap.since_knock < TAP_FAR)
    {
        tap.since_knock++;
    }
    if (tap.history < 2U)
    {
        /* An onset needs the two samples before it. */
        memcpy(tap.accel2, tap.history == 0U ? accel : tap.accel1, sizeof(tap.accel2));
        memcpy(tap.accel1, accel, sizeof(tap.accel1));
        memcpy(tap.gyro1, gyro, sizeof(tap.gyro1));
        tap.history++;
        return false;
    }
    change = _algo_tap_change(accel, tap.accel1);
    turn = _algo_tap_change(gyro, tap.gyro1);
    if (tap.since_onset < TAP_FAR)
    {
        tap.since_onset++;
    }
    if (tap.impact)
    {
        if (change > tap.peak)
        {
            tap.peak = change;
        }
        if (turn > tap.turn)
        {
            tap.turn = turn;
        }
        if (tap.since_onset == 1U)
        {
            _algo_tap_way(accel);
        }
        if (tap.since_onset >= tap.gyro_window)
        {
            tap.impact = false;
            event = _algo_tap_judge();
        }
    }
    else if (tap.since_onset > tap.shock && change >= (uint32_t)TAP_ACCEL_MIN * TAP_ACCEL_MIN)
    {
        tap.impact = true;
        tap.since_onset = 0U;
        tap.peak = change;
        tap.turn = turn;
        memcpy(tap.base, tap.accel2, sizeof(tap.base));
        memset(tap.way, 0, sizeof(tap.way));
        _algo_tap_way(tap.accel1);
        _algo_tap_way(accel);
    }
    memcpy(tap.accel2, tap.accel1, sizeof(tap.accel2));
    memcpy(tap.accel1, accel, sizeof(tap.accel1));
    memcpy(tap.gyro1, gyro, sizeof(tap.gyro1));
    return event;
}

bool algo_bias_save(bool still)
{
    (void)still;
    return false;
}
