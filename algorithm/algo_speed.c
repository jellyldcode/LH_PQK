/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-12-02                  The first version.
 * 2026-12-02                  The steps run from 1.5 strokes a second to 2.5, evenly spaced.
 * 2026-12-02                  Samples are in body axes: the handle is body X.
 */
#include "algo_speed.h"

#include <string.h>

/* How fast the brush is stroked, as a step for the speed of the music.

   A stroke goes back and forth along the handle, body X: nine tenths of what the accelerometer
   shows while brushing lies on that axis. The acceleration along it, less its slow mean, swings
   through zero twice a stroke. On it sits a ripple of 10 to 25 Hz, as large as the stroke itself
   on some faces, that would be counted as strokes; two running means of SPEED_BOX samples take it
   out. A stroke is counted from one upward crossing to the next, when the swing between them was
   SPEED_SWING or more and it took SPEED_MIN_US to SPEED_MAX_US.

   The step follows the middle one of the last SPEED_KEEP strokes. The steps are evenly spaced in
   strokes a second between two rates the product has set: step 0 is SPEED_RATE_0, one and a half
   strokes a second, and step 12, the top, is SPEED_RATE_12, ten strokes in four seconds. One
   stroke more in four seconds is three steps. Faster than the top is step 12 all the same, and
   slower than step -2 is step -2 as long as strokes are counted at all. The step moves when
   SPEED_AGREE strokes in a row put the rate a whole step away from it, and not more often than
   every SPEED_HOLD_US: the voice chip is sent a command for every move. Lifting the bristles for
   up to SPEED_KEEP_US leaves the step where it was.

   One adult brushed at 2.5 to 2.9 strokes a second in one recording and at 3.5 to 3.9 in the
   next: step 12 for nearly all of both. Nobody has been recorded at the rates of the steps below.
   With strokes of the same length the acceleration falls with the square of the rate: at step 0
   the swing is a third of what the first recording has. SPEED_HYST, SPEED_SWING, SPEED_MAX_US and
   SPEED_PAUSE_US are set with those two recordings slowed down on the computer: down to 1.2
   strokes a second less than a hundredth of the time is taken for a pause. With SPEED_HYST and
   SPEED_SWING twice as high it was a tenth of the time at step 0. The thresholds are in counts
   for +-8 g; the slow mean is over 64 samples and the running means fit 104 Hz. */

#define SPEED_RATE_0   1500L     /* Step 0, in strokes in a thousand seconds. */
#define SPEED_RATE_12  2500L     /* Step 12. */
#define SPEED_BOX      6
#define SPEED_KEEP     5
#define SPEED_AGREE    2U
#define SPEED_BAND     4         /* Quarters of a step the rate has to be away before the step moves. */
#define SPEED_HYST     82        /* 0.02 g either side of zero before a crossing counts. */
#define SPEED_SWING    246       /* 0.06 g from the lowest to the highest point of a stroke. */
#define SPEED_MIN_US   125000UL  /* Eight strokes a second. */
#define SPEED_MAX_US   1500000UL /* Two strokes in three seconds, half the rate of step -2. */
#define SPEED_PAUSE_US 2000000UL /* Pressed on and no stroke for this long: a pause. */
#define SPEED_HOLD_US  1000000UL /* The step stays at least this long. */
#define SPEED_KEEP_US  3000000UL /* A break in the samples up to this long does not forget the step. */
#define SPEED_FAR      0xFFFFU

typedef struct
{
    int32_t mean;             /* Slow mean of the acceleration along the handle, in 1/256 count. */
    int32_t box1[SPEED_BOX];  /* The last samples less the mean, and their sum. */
    int32_t sum1;
    int32_t box2[SPEED_BOX];  /* The last sums, and their sum: SPEED_BOX squared times the smoothed value. */
    int32_t sum2;
    int32_t high;             /* Highest and lowest point since the last upward crossing. */
    int32_t low;
    uint16_t count;
    uint16_t period_us;
    uint16_t since;           /* Samples since the last upward crossing. */
    uint16_t quiet;           /* Samples since the last stroke was counted. */
    uint16_t held;            /* Samples since the step last moved. */
    uint16_t stroke[SPEED_KEEP]; /* The last strokes in samples, newest first. */
    uint8_t strokes;
    uint8_t box_at;
    uint8_t away;             /* Strokes in a row that put the rate a step away. */
    int8_t step;
    bool up;                  /* Above zero since the last upward crossing. */
    bool crossed;             /* There has been an upward crossing. */
    bool started;
} speed_t;

static speed_t speed;

/* The strokes start over: at the beginning, or after samples were missing because the bristles
   were lifted. With keep set, the step and the strokes it came from stay. */
static void _speed_restart(const algo_in_t *in, bool keep, uint16_t missed)
{
    uint16_t stroke[SPEED_KEEP];
    uint32_t held = (uint32_t)speed.held + missed;
    uint8_t strokes = speed.strokes;
    int8_t step = speed.step;

    memcpy(stroke, speed.stroke, sizeof(stroke));
    memset(&speed, 0, sizeof(speed));
    speed.period_us = in->period_us;
    speed.mean = (int32_t)in->sample->ax * 256;
    speed.step = ALGO_SPEED_NONE;
    speed.held = SPEED_FAR;
    speed.started = true;
    if (keep)
    {
        speed.step = step;
        speed.strokes = strokes;
        memcpy(speed.stroke, stroke, sizeof(speed.stroke));
        speed.held = held >= SPEED_FAR ? SPEED_FAR : (uint16_t)held;
    }
}

/* The step a stroke of this length stands for, in quarters, rounded down: -8 to 48. */
static int8_t _speed_quarters(uint32_t stroke_us)
{
    int32_t span = SPEED_RATE_12 - SPEED_RATE_0;
    int32_t above;

    /* As short as the stroke of step 12 or shorter. What is left below is longer than nothing
       and its rate is a small number. */
    if (stroke_us <= 1000000000UL / SPEED_RATE_12)
    {
        return 48;
    }
    /* The rate is in strokes in a thousand seconds, rounded. */
    above = 48 * ((int32_t)((1000000000UL + stroke_us / 2U) / stroke_us) - SPEED_RATE_0);
    if (above >= 48 * span)
    {
        return 48;
    }
    if (above >= 0)
    {
        return (int8_t)(above / span);
    }
    return above <= -8 * span ? -8 : (int8_t)(-((span - 1 - above) / span));
}

/* The middle one of the strokes kept; of two, their mean. */
static uint16_t _speed_middle(void)
{
    uint16_t sorted[SPEED_KEEP];
    uint16_t value;
    uint8_t i;
    uint8_t k;

    if (speed.strokes == 2U)
    {
        return (uint16_t)(((uint32_t)speed.stroke[0] + speed.stroke[1]) / 2U);
    }
    for (i = 0U; i < speed.strokes; i++)
    {
        value = speed.stroke[i];
        for (k = i; k > 0U && sorted[k - 1U] > value; k--)
        {
            sorted[k] = sorted[k - 1U];
        }
        sorted[k] = value;
    }
    return sorted[speed.strokes / 2U];
}

/* A stroke of so many samples has been counted. */
static void _speed_stroke(uint16_t samples)
{
    int32_t quarters;
    int32_t off;
    uint8_t i;

    for (i = SPEED_KEEP - 1U; i > 0U; i--)
    {
        speed.stroke[i] = speed.stroke[i - 1U];
    }
    speed.stroke[0] = samples;
    if (speed.strokes < SPEED_KEEP)
    {
        speed.strokes++;
    }
    if (speed.strokes < 2U)
    {
        return;
    }
    quarters = _speed_quarters((uint32_t)_speed_middle() * speed.period_us);
    if (speed.step == ALGO_SPEED_NONE)
    {
        speed.step = (int8_t)((quarters + 10) / 4 - 2);
        speed.held = 0U;
        return;
    }
    off = quarters - 4 * speed.step;
    if (off < SPEED_BAND && off > -SPEED_BAND)
    {
        speed.away = 0U;
        return;
    }
    if (++speed.away >= SPEED_AGREE && (uint32_t)speed.held * speed.period_us >= SPEED_HOLD_US)
    {
        speed.step = (int8_t)((quarters + 10) / 4 - 2);
        speed.held = 0U;
        speed.away = 0U;
    }
}

void algo_speed_reset(void)
{
    memset(&speed, 0, sizeof(speed));
}

int8_t algo_speed_step(const algo_in_t *in)
{
    int32_t along;
    int32_t now;
    uint32_t stroke_us;
    uint16_t missed;

    if (in->period_us == 0U)
    {
        return ALGO_SPEED_NONE;
    }
    missed = (uint16_t)((uint32_t)in->count - speed.count - 1U);
    if (!speed.started || in->period_us != speed.period_us)
    {
        _speed_restart(in, false, 0U);
    }
    else if (missed != 0U)
    {
        _speed_restart(in, (uint32_t)missed * in->period_us <= SPEED_KEEP_US, missed);
    }
    speed.count = in->count;

    speed.mean += ((int32_t)in->sample->ax * 256 - speed.mean) / 64;
    along = in->sample->ax - speed.mean / 256;
    speed.sum1 += along - speed.box1[speed.box_at];
    speed.box1[speed.box_at] = along;
    speed.sum2 += speed.sum1 - speed.box2[speed.box_at];
    speed.box2[speed.box_at] = speed.sum1;
    speed.box_at = (uint8_t)((speed.box_at + 1U) % SPEED_BOX);
    now = speed.sum2 / (SPEED_BOX * SPEED_BOX);

    if (now > speed.high)
    {
        speed.high = now;
    }
    if (now < speed.low)
    {
        speed.low = now;
    }
    if (speed.since < SPEED_FAR)
    {
        speed.since++;
    }
    if (speed.quiet < SPEED_FAR)
    {
        speed.quiet++;
    }
    if (speed.held < SPEED_FAR)
    {
        speed.held++;
    }
    if (!speed.up && now > SPEED_HYST)
    {
        stroke_us = (uint32_t)speed.since * speed.period_us;
        if (speed.crossed && speed.high - speed.low >= SPEED_SWING && stroke_us >= SPEED_MIN_US && stroke_us <= SPEED_MAX_US)
        {
            speed.quiet = 0U;
            _speed_stroke(speed.since);
        }
        speed.up = true;
        speed.crossed = true;
        speed.since = 0U;
        speed.high = now;
        speed.low = now;
    }
    else if (speed.up && now < -SPEED_HYST)
    {
        speed.up = false;
    }
    if ((uint32_t)speed.quiet * speed.period_us > SPEED_PAUSE_US)
    {
        speed.strokes = 0U;
        speed.away = 0U;
        return ALGO_SPEED_PAUSE;
    }
    return speed.step;
}
