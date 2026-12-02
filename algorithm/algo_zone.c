/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-12-02                  The first version.
 * 2026-12-02                  Samples are in body axes: the handle is body X.
 */
#include "algo_zone.h"

#include <string.h>

/* Which zone the brush is in, from its attitude. A first version: the templates are those of one
   person, and nothing here has seen anybody else.

   Attitude. A quaternion, body to world, world Z up, is turned by the gyro every sample and pulled
   towards the accelerometer slowly, so that the tilt is true in the long run and the heading is
   only what the gyro says: zero where the session started, drifting with whatever bias is left.
   The bias is learned when the brush lies at rest for a second, and kept over sessions.

   Segments. Every quarter second the mean attitude is taken. Where the attitude has settled a
   segment starts; it ends when the attitude is 20 degrees from where it started, or the pressure
   is gone for half a second. A segment is one face of one zone.

   Facing angle. A template gives the tilt of a face and the heading of the handle against the way
   the user faces, which is not known. So every segment votes: for each template its tilt fits, for
   the facing angle at which its heading would fit as well. The angle with the most votes is taken.
   It is found again every second, from all the segments of the session so far: it is one angle
   for the session, and a heading that drifts by more than a few degrees a minute blurs it.

   Zones. With the facing angle a segment has a distance to every template. It is given to the zone
   of the nearest one when the facing angle is clear, the template is near and the nearest template
   of any other zone is clearly further. From then on its time is credited, and never taken back.
   What is still open at ZONE_SETTLE_MS of brushing, or when the pressure has been gone for
   ZONE_IDLE_TICKS, is given with lower demands; what does not pass even those is credited to no
   zone. Being unsure costs time credited, not a wrong zone lit.

   Numbers are integers throughout. The tilt gain and the rest thresholds hold for 104 Hz, +-8 g
   and +-1000 dps; the times are worked out from the sample period. */

#define ONE30 1073741824L /* 1.0 as Q30 */
#define ONE14 16384L      /* 1.0 as Q14 */

#define ZONE_TICK_US     250000UL
#define ZONE_FAST_US     500000UL   /* After a start the tilt is pulled in this long, 32 times as hard. */
#define ZONE_GAP_MAX     5U         /* Samples that may be missing; more, and the attitude starts over. */
#define ZONE_REST_GYRO   40         /* 1.4 dps: the most the gyro may span over a second at rest. */
#define ZONE_REST_ACCEL  300        /* 0.073 g: the same for the accelerometer. */
#define ZONE_CALM_DOT    266839966L /* cos 6.25 deg as Q28: less than 12.5 degrees turned in half a second. */
#define ZONE_AWAY_DOT    264357318L /* cos 10 deg as Q28: 20 degrees from where the segment started. */
#define ZONE_CALM_TICKS  2U
#define ZONE_GONE_TICKS  2U         /* Ticks without pressure that end a segment. */
#define ZONE_IDLE_TICKS  32U        /* Eight seconds without pressure: settle what is open. */
#define ZONE_JUDGE_TICKS 4U
#define ZONE_SEGS        24U
#define ZONE_BINS        120        /* Facing angle in steps of 3 degrees. */
#define ZONE_KERNEL      10         /* Bins either side a vote reaches. */
#define ZONE_FAR_BINS    7          /* 20 degrees: a second peak has to be this far from the first. */
#define ZONE_MIN_MS      1500U      /* A segment shorter than this says nothing. */
#define ZONE_SURE_MS     2000U      /* And this long before it is given to a zone. */
#define ZONE_WEIGHT_MS   8000U      /* A longer segment votes no harder than this. */
#define ZONE_VOTE_MIN    250U       /* Four seconds of a perfect fit: 62.5 a second. */
#define ZONE_NEAR        1536U      /* Squared distance 6.0 as Q8: the nearest template is at most this far. */
#define ZONE_MARGIN      512U       /* 2.0: another zone is at least this much further. */
#define ZONE_NEAR_LOW    2304U      /* 9.0 and 0.5: the same when settling. */
#define ZONE_MARGIN_LOW  128U
#define ZONE_SETTLE_MS   118000UL
#define ZONE_LEN_MAX     60000U
#define ZONE_SEND_GAP    2U         /* A stretch every other sample at most: the device queues 8 in 100 ms. */
#define ZONE_UP_SCALE    29881L     /* 1 - cos of the tilt difference as Q14, to its squared distance as Q8 << 16: sigma 15 degrees. */
#define ZONE_HEAD_SCALE  1296UL     /* Heading difference in 16/65536 turn, squared, to Q8 << 16: sigma 10 degrees. */
#define ZONE_HEAD_MAX    1024       /* A quarter turn in 16/65536 turn: further off counts the same. */

typedef struct
{
    uint8_t zone; /* 1 to 6 */
    int8_t up[3]; /* World up seen from the body, in 1/127. */
    int16_t head; /* Heading of the handle against the facing angle, in 1/65536 turn. */
} zone_template_t;

#include "algo_zone_templates.h"

#define ZONE_TEMPLATES ((uint8_t)(sizeof(zone_templates) / sizeof(zone_templates[0])))

enum
{
    SEG_FREE,
    SEG_RUNNING,
    SEG_CLOSED
};

typedef struct
{
    uint32_t start_ms; /* On the true-brushing time axis. */
    uint32_t end_ms;
    uint32_t sent_ms;  /* Credited up to here. */
    int16_t up[3];     /* Q14 */
    uint16_t head;     /* 1/65536 turn */
    uint8_t zone;      /* 0 while open */
    uint8_t state;
} zone_seg_t;

typedef struct
{
    int32_t q[4];         /* Attitude, Q30. */
    int32_t half;         /* Half the angle one count turns in one sample, Q30. */
    int32_t pull;         /* Gain of the pull towards the accelerometer. */
    int32_t tick_sum[4];  /* Attitude summed over the tick in progress, Q24. */
    int32_t up_sum[3];    /* World up and the handle, summed over the running segment. */
    int32_t head_sum[2];
    int32_t rest_sum[3];  /* Gyro summed over the second in progress. */
    int16_t tick[4][4];   /* The last four tick attitudes, Q14. */
    int16_t ref[4];       /* The attitude the running segment started from. */
    int16_t rest_min[6];  /* Gyro then accelerometer. */
    int16_t rest_max[6];
    uint16_t count;
    uint16_t period_us;
    uint16_t tick_n;      /* Samples in a tick. */
    uint16_t in_tick;
    uint16_t pressed_in_tick;
    uint16_t rest_n;
    uint16_t fast;        /* Samples the fast pull still runs. */
    uint8_t ticks;        /* Tick attitudes there are, up to 4. */
    uint8_t tick_at;      /* The newest one. */
    uint8_t tick_seq;     /* Counts the ticks. */
    uint8_t judged_seq;   /* The tick algo_zone_judge() has seen last. */
    uint8_t calm;
    uint8_t gone;         /* Ticks without pressure, up to 255. */
    uint8_t since_judge;
    uint8_t since_sent;   /* Calls since a stretch was last given out, up to ZONE_SEND_GAP. */
    uint8_t running;      /* Index of the running segment, ZONE_SEGS for none. */
    bool started;
    bool tick_pressed;    /* The newest tick had pressure for half of it or more. */
    bool settle;
    bool send;            /* A segment may have time to credit. */
} zone_t;

/* exp(-d2 / 2) times 256 for the squared distance d2 in steps of 0.25. Beyond the table it is 0. */
static const uint16_t zone_fit_table[] = {256, 226, 199, 176, 155, 137, 121, 107, 94, 83, 73, 65, 57, 50, 44, 39, 35,
                                          31,  27,  24,  21,  19,  16,  14,  13,  11, 10, 9,  8,  7,  6,  5,  5,  4,
                                          4,   3,   3,   3,   2,   2,   2,   2,   1,  1,  1,  1,  1,  1,  1,  1};
/* The same over the heading, 3 degrees a step, sigma 10 degrees. */
static const uint16_t zone_kernel[ZONE_KERNEL + 1] = {256, 245, 214, 171, 125, 83, 51, 28, 14, 7, 3};

static zone_t zone;
static zone_seg_t zone_seg[ZONE_SEGS];
static uint16_t zone_votes[ZONE_BINS]; /* Of the segments that have ended. */
static uint16_t zone_fit[ZONE_BINS];   /* Of one segment: scratch. */
static int32_t zone_bias[3];           /* Gyro bias in 1/256 count. Outlives the session. */

/* In the attitude arithmetic a negative number is shifted right, here and where the gyro and the
   accelerometer come in: both compilers this is built with keep the sign, and a division would
   cost a library call in every one of those lines. */

/* a b of Q30 numbers. */
static int32_t _zone_mul(int32_t a, int32_t b)
{
    return (int32_t)(((int64_t)a * b) >> 30);
}

/* a b + c d of Q30 numbers, twice that as Q14. */
static int32_t _zone_pair(int32_t a, int32_t b, int32_t c, int32_t d)
{
    int64_t sum = (int64_t)a * b;

    sum += (int64_t)c * d;
    return (int32_t)(sum >> 45);
}

/* The squares of n numbers added up, Q30 in and out. */
static int64_t _zone_square(const int32_t *v, uint8_t n)
{
    int64_t sum = 0;
    uint8_t i;

    for (i = 0U; i < n; i++)
    {
        sum += (int64_t)v[i] * v[i];
    }
    return sum >> 30;
}

static uint32_t _zone_sqrt(uint32_t v)
{
    uint32_t root = 0U;
    uint32_t bit = 1UL << 30;

    while (bit > v)
    {
        bit >>= 2;
    }
    while (bit != 0U)
    {
        if (v >= root + bit)
        {
            v -= root + bit;
            root = (root >> 1) + bit;
        }
        else
        {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

/* The vector of n components, at most 4, brought to length 1.0 as Q14. All zero stays all zero. */
static void _zone_unit(const int32_t *in, int16_t *out, uint8_t n)
{
    int32_t v[4];
    int32_t big = 0;
    int32_t size;
    uint32_t sum = 0U;
    uint32_t length;
    uint8_t i;

    for (i = 0U; i < n; i++)
    {
        v[i] = in[i];
        size = v[i] < 0 ? -v[i] : v[i];
        if (size > big)
        {
            big = size;
        }
    }
    /* Into 13 to 14 bits: the squares add up in 32, and little is lost. */
    while (big >= ONE14)
    {
        for (i = 0U; i < n; i++)
        {
            v[i] /= 2;
        }
        big /= 2;
    }
    while (big != 0 && big < ONE14 / 2)
    {
        for (i = 0U; i < n; i++)
        {
            v[i] *= 2;
        }
        big *= 2;
    }
    for (i = 0U; i < n; i++)
    {
        sum += (uint32_t)(v[i] * v[i]);
    }
    length = _zone_sqrt(sum);
    for (i = 0U; i < n; i++)
    {
        out[i] = length == 0U ? 0 : (int16_t)(v[i] * ONE14 / (int32_t)length);
    }
}

/* The angle of (x, y) in 1/65536 turn, within a tenth of a degree. */
static uint16_t _zone_angle(int32_t y, int32_t x)
{
    int32_t ax = x < 0 ? -x : x;
    int32_t ay = y < 0 ? -y : y;
    int32_t low = ax < ay ? ax : ay;
    int32_t high = ax < ay ? ay : ax;
    int32_t z;
    int32_t a;

    if (high == 0)
    {
        return 0U;
    }
    while (high >= 65536L)
    {
        high /= 2;
        low /= 2;
    }
    z = low * 32768L / high; /* The tangent, Q15, 0 to 1. */
    a = (8192L * z) / 32768L + (z * (32768L - z) / 32768L) * (2552L + 692L * z / 32768L) / 32768L;
    if (ay > ax)
    {
        a = 16384L - a;
    }
    if (x < 0)
    {
        a = 32768L - a;
    }
    if (y < 0)
    {
        a = -a;
    }
    return (uint16_t)a;
}

static int32_t _zone_dot(const int16_t *a, const int16_t *b)
{
    return (int32_t)a[0] * b[0] + (int32_t)a[1] * b[1] + (int32_t)a[2] * b[2] + (int32_t)a[3] * b[3];
}

/* How far two attitudes are apart, as the cosine of half the angle between them, Q28. */
static int32_t _zone_alike(const int16_t *a, const int16_t *b)
{
    int32_t dot = _zone_dot(a, b);

    return dot < 0 ? -dot : dot;
}

/* The attitude midway between two tick attitudes. */
static void _zone_between(const int16_t *a, const int16_t *b, int16_t *out)
{
    int32_t sum[4];
    int32_t sign = _zone_dot(a, b) < 0 ? -1 : 1;
    uint8_t i;

    for (i = 0U; i < 4U; i++)
    {
        sum[i] = (int32_t)a[i] + sign * b[i];
    }
    _zone_unit(sum, out, 4U);
}

/* World up seen from the body, and where the handle (body X) points on the ground, both Q14. */
static void _zone_axes(const int16_t *q, int32_t *up, int32_t *head)
{
    int32_t w = q[0];
    int32_t x = q[1];
    int32_t y = q[2];
    int32_t z = q[3];

    up[0] = (x * z - w * y) / 8192L;
    up[1] = (y * z + w * x) / 8192L;
    up[2] = ONE14 - (x * x + y * y) / 8192L;
    head[0] = ONE14 - (y * y + z * z) / 8192L;
    head[1] = (x * y + w * z) / 8192L;
}

/* The tick attitude so many ticks back, 0 for the newest. */
static const int16_t *_zone_tick_back(uint8_t back)
{
    return zone.tick[(uint8_t)(zone.tick_at + 4U - back) % 4U];
}

/* The squared distance of a tilt to the tilt of a template, Q8. */
static uint32_t _zone_tilt(const int16_t *up, const zone_template_t *t)
{
    int32_t cosine = ((int32_t)up[0] * t->up[0] + (int32_t)up[1] * t->up[1] + (int32_t)up[2] * t->up[2]) / 127;
    int32_t off = ONE14 - cosine;

    return off <= 0 ? 0U : (uint32_t)(off * ZONE_UP_SCALE) >> 16;
}

/* The squared distance of a segment to a template at a facing angle, Q8. */
static uint32_t _zone_distance(const zone_seg_t *p, uint16_t facing, const zone_template_t *t)
{
    int32_t turn = (int16_t)(uint16_t)(p->head - facing - (uint16_t)t->head) / 16;

    if (turn > ZONE_HEAD_MAX)
    {
        turn = ZONE_HEAD_MAX;
    }
    else if (turn < -ZONE_HEAD_MAX)
    {
        turn = -ZONE_HEAD_MAX;
    }
    return _zone_tilt(p->up, t) + (((uint32_t)(turn * turn) * ZONE_HEAD_SCALE) >> 16);
}

/* Per facing angle, how well the segment fits its best template there, weighted by its length. */
static void _zone_vote(const zone_seg_t *p, uint16_t *out)
{
    uint32_t length = p->end_ms - p->start_ms;
    uint32_t d2;
    uint32_t fit;
    uint32_t value;
    int32_t bin;
    int32_t at;
    int32_t d;
    uint8_t k;

    memset(out, 0, ZONE_BINS * sizeof(*out));
    if (length > ZONE_WEIGHT_MS)
    {
        length = ZONE_WEIGHT_MS;
    }
    for (k = 0U; k < ZONE_TEMPLATES; k++)
    {
        d2 = _zone_tilt(p->up, &zone_templates[k]) >> 6;
        if (d2 >= sizeof(zone_fit_table) / sizeof(zone_fit_table[0]))
        {
            continue;
        }
        fit = zone_fit_table[d2];
        bin = (int32_t)((((uint32_t)(uint16_t)(p->head - (uint16_t)zone_templates[k].head) * ZONE_BINS + 32768UL) >> 16) % ZONE_BINS);
        for (d = -ZONE_KERNEL; d <= ZONE_KERNEL; d++)
        {
            at = (bin + ZONE_BINS + d) % ZONE_BINS;
            value = (fit * zone_kernel[d < 0 ? -d : d]) >> 8;
            if (value > out[at])
            {
                out[at] = (uint16_t)value;
            }
        }
    }
    for (at = 0; at < ZONE_BINS; at++)
    {
        out[at] = (uint16_t)(((uint32_t)out[at] * length) >> 12);
    }
}

/* Tilt and heading of the running segment from what has been summed so far. */
static void _zone_feature(zone_seg_t *p)
{
    _zone_unit(zone.up_sum, p->up, 3U);
    p->head = _zone_angle(zone.head_sum[1], zone.head_sum[0]);
}

static void _zone_close(uint8_t index)
{
    zone_seg_t *p = &zone_seg[index];
    uint16_t at;

    if (index == zone.running)
    {
        _zone_feature(p);
        zone.running = ZONE_SEGS;
    }
    if (p->end_ms - p->start_ms < ZONE_MIN_MS)
    {
        p->state = SEG_FREE;
        return;
    }
    p->state = SEG_CLOSED;
    _zone_vote(p, zone_fit);
    for (at = 0U; at < ZONE_BINS; at++)
    {
        zone_votes[at] = (uint16_t)(zone_votes[at] + zone_fit[at]);
    }
    if (p->zone != 0U && p->sent_ms == p->end_ms)
    {
        /* It has voted and is credited to its end: nothing is left of it to keep. */
        p->state = SEG_FREE;
    }
}

/* A free segment. When there is none, the oldest one that has ended without a zone gives way;
   ZONE_SEGS when even that fails. */
static uint8_t _zone_free(void)
{
    uint8_t oldest = ZONE_SEGS;
    uint8_t i;

    for (i = 0U; i < ZONE_SEGS; i++)
    {
        if (zone_seg[i].state == SEG_FREE)
        {
            return i;
        }
        if (zone_seg[i].state == SEG_CLOSED && zone_seg[i].zone == 0U &&
            (oldest == ZONE_SEGS || zone_seg[i].start_ms < zone_seg[oldest].start_ms))
        {
            oldest = i;
        }
    }
    return oldest;
}

/* The facing angle with the most votes, in 1/65536 turn. *best is its votes, *second the most
   votes anywhere ZONE_FAR_BINS or more away from it. With add set, zone_fit holds the votes of
   the running segment and they count as well. */
static uint16_t _zone_facing(bool add, uint32_t *best, uint32_t *second)
{
    uint32_t value;
    int32_t left;
    int32_t right;
    int32_t bend;
    int32_t angle;
    int32_t away;
    int32_t at;
    int32_t top = 0;

    *best = 0U;
    for (at = 0; at < ZONE_BINS; at++)
    {
        value = (uint32_t)zone_votes[at] + (add ? zone_fit[at] : 0U);
        if (value > *best)
        {
            *best = value;
            top = at;
        }
    }
    *second = 0U;
    for (at = 0; at < ZONE_BINS; at++)
    {
        away = at > top ? at - top : top - at;
        if (away > ZONE_BINS / 2)
        {
            away = ZONE_BINS - away;
        }
        value = (uint32_t)zone_votes[at] + (add ? zone_fit[at] : 0U);
        if (away >= ZONE_FAR_BINS && value > *second)
        {
            *second = value;
        }
    }
    /* Between the bins: the top of the parabola through the peak and its two neighbours. */
    at = (top + ZONE_BINS - 1) % ZONE_BINS;
    left = (int32_t)zone_votes[at] + (add ? zone_fit[at] : 0);
    at = (top + 1) % ZONE_BINS;
    right = (int32_t)zone_votes[at] + (add ? zone_fit[at] : 0);
    bend = left - 2 * (int32_t)*best + right;
    angle = top * 65536L / ZONE_BINS;
    if (bend < 0)
    {
        angle += (left - right) * (65536L / (2 * ZONE_BINS)) / bend;
    }
    return (uint16_t)angle;
}

/* The zone of the template nearest to the segment at this facing angle. *own is its squared
   distance, *next that of the nearest template of any other zone, both Q8. */
static uint8_t _zone_nearest(const zone_seg_t *p, uint16_t facing, uint32_t *own, uint32_t *next)
{
    uint32_t d2;
    uint8_t first = 0U;
    uint8_t k;

    *own = UINT32_MAX;
    for (k = 0U; k < ZONE_TEMPLATES; k++)
    {
        d2 = _zone_distance(p, facing, &zone_templates[k]);
        if (d2 < *own)
        {
            *own = d2;
            first = k;
        }
    }
    *next = UINT32_MAX;
    for (k = 0U; k < ZONE_TEMPLATES; k++)
    {
        if (zone_templates[k].zone != zone_templates[first].zone)
        {
            d2 = _zone_distance(p, facing, &zone_templates[k]);
            if (d2 < *next)
            {
                *next = d2;
            }
        }
    }
    return zone_templates[first].zone;
}

/* Give the open segments to zones where that can be done. */
static void _zone_decide(void)
{
    zone_seg_t *run = zone.running < ZONE_SEGS ? &zone_seg[zone.running] : NULL;
    bool add = false;
    bool clear;
    uint32_t best;
    uint32_t second;
    uint32_t own;
    uint32_t next;
    uint16_t facing;
    zone_seg_t *p;
    uint8_t found;
    uint8_t i;

    if (run != NULL)
    {
        _zone_feature(run);
        if (run->end_ms - run->start_ms >= ZONE_MIN_MS)
        {
            _zone_vote(run, zone_fit);
            add = true;
        }
    }
    facing = _zone_facing(add, &best, &second);
    clear = best >= ZONE_VOTE_MIN && second * 4U <= best * 3U;
    for (i = 0U; i < ZONE_SEGS; i++)
    {
        p = &zone_seg[i];
        if (p->state == SEG_FREE)
        {
            continue;
        }
        if (p->zone == 0U && p->end_ms - p->start_ms >= (zone.settle ? ZONE_MIN_MS : ZONE_SURE_MS))
        {
            found = _zone_nearest(p, facing, &own, &next);
            if (zone.settle ? (own <= ZONE_NEAR_LOW && next - own >= ZONE_MARGIN_LOW)
                            : (clear && own <= ZONE_NEAR && next - own >= ZONE_MARGIN))
            {
                p->zone = found;
            }
        }
        if (p->zone != 0U && p->end_ms > p->sent_ms)
        {
            zone.send = true;
        }
    }
}

/* One tick: a segment ends, goes on or starts, and once a second the segments are judged. */
static void _zone_tick(uint32_t brush_ms, bool skipped)
{
    int16_t now[4];
    int16_t before[4];
    int32_t up[3];
    int32_t head[2];
    zone_seg_t *p;
    uint8_t i;

    if (skipped)
    {
        /* Ticks went by unseen, as in a pause: what was running is over. */
        if (zone.running < ZONE_SEGS)
        {
            _zone_close(zone.running);
        }
        zone.calm = 0U;
    }
    if (zone.ticks < 4U)
    {
        return;
    }
    _zone_between(_zone_tick_back(0U), _zone_tick_back(1U), now);
    _zone_between(_zone_tick_back(2U), _zone_tick_back(3U), before);
    if (_zone_alike(before, now) < ZONE_CALM_DOT)
    {
        zone.calm = 0U;
    }
    else if (zone.calm < 255U)
    {
        zone.calm++;
    }
    if (zone.tick_pressed)
    {
        zone.gone = 0U;
    }
    else if (zone.gone < 255U)
    {
        zone.gone++;
    }
    _zone_axes(now, up, head);
    if (zone.running < ZONE_SEGS)
    {
        if (_zone_alike(zone.ref, now) < ZONE_AWAY_DOT || zone.gone >= ZONE_GONE_TICKS)
        {
            _zone_close(zone.running);
        }
        else if (zone.tick_pressed)
        {
            for (i = 0U; i < 3U; i++)
            {
                zone.up_sum[i] += up[i];
            }
            zone.head_sum[0] += head[0];
            zone.head_sum[1] += head[1];
            zone_seg[zone.running].end_ms = brush_ms;
        }
    }
    if (zone.running == ZONE_SEGS && zone.tick_pressed && zone.calm >= ZONE_CALM_TICKS)
    {
        i = _zone_free();
        if (i < ZONE_SEGS)
        {
            p = &zone_seg[i];
            memset(p, 0, sizeof(*p));
            p->state = SEG_RUNNING;
            p->start_ms = brush_ms;
            p->end_ms = brush_ms;
            p->sent_ms = brush_ms;
            zone.running = i;
            memcpy(zone.ref, now, sizeof(zone.ref));
            for (i = 0U; i < 3U; i++)
            {
                zone.up_sum[i] = up[i];
            }
            zone.head_sum[0] = head[0];
            zone.head_sum[1] = head[1];
        }
    }
    if (!zone.settle && (brush_ms >= ZONE_SETTLE_MS || zone.gone == ZONE_IDLE_TICKS))
    {
        /* From the settling time on the lower demands stay: what follows is the rebrush. An idle
           brush settles once and is back to the full demands when brushing resumes. */
        zone.settle = true;
        _zone_decide();
        zone.settle = brush_ms >= ZONE_SETTLE_MS;
        zone.since_judge = 0U;
    }
    else if (++zone.since_judge >= ZONE_JUDGE_TICKS)
    {
        zone.since_judge = 0U;
        _zone_decide();
    }
}

/* The next stretch of a segment that has a zone and time not yet credited. */
static bool _zone_send(zone_out_t *out)
{
    zone_seg_t *p;
    uint32_t length;
    uint8_t i;

    for (i = 0U; i < ZONE_SEGS; i++)
    {
        p = &zone_seg[i];
        if (p->state != SEG_FREE && p->zone != 0U && p->end_ms > p->sent_ms)
        {
            length = p->end_ms - p->sent_ms;
            if (length > ZONE_LEN_MAX)
            {
                length = ZONE_LEN_MAX;
            }
            out->zone = p->zone;
            out->start_ms = p->sent_ms;
            out->len_ms = (uint16_t)length;
            p->sent_ms += length;
            if (p->state == SEG_CLOSED && p->sent_ms == p->end_ms)
            {
                p->state = SEG_FREE;
            }
            return true;
        }
    }
    zone.send = false;
    return false;
}

/* The attitude starts over: upright as the accelerometer says, heading zero. Segments and votes
   belong to the heading that was, and go; time that has a zone but is not credited yet stays. */
static void _zone_start(const algo_in_t *in)
{
    static const int32_t upright[6][4] = {
        {759250125L, 0, -759250125L, 0}, /* +X up */
        {759250125L, 0, 759250125L, 0},  /* -X up */
        {759250125L, 759250125L, 0, 0},  /* +Y up */
        {759250125L, -759250125L, 0, 0}, /* -Y up */
        {ONE30, 0, 0, 0},                /* +Z up */
        {0, ONE30, 0, 0},                /* -Z up */
    };
    const int16_t accel[3] = {in->sample->ax, in->sample->ay, in->sample->az};
    int32_t size;
    int32_t big = -1;
    uint8_t axis = 4U;
    uint8_t i;

    memset(&zone, 0, sizeof(zone));
    memset(zone_votes, 0, sizeof(zone_votes));
    for (i = 0U; i < ZONE_SEGS; i++)
    {
        if (zone_seg[i].state != SEG_FREE && zone_seg[i].zone != 0U && zone_seg[i].end_ms > zone_seg[i].sent_ms)
        {
            zone_seg[i].state = SEG_CLOSED;
            zone.send = true;
        }
        else
        {
            zone_seg[i].state = SEG_FREE;
        }
    }
    for (i = 0U; i < 3U; i++)
    {
        size = accel[i] < 0 ? -(int32_t)accel[i] : accel[i];
        if (size > big)
        {
            big = size;
            axis = (uint8_t)(2U * i + (accel[i] < 0 ? 1U : 0U));
        }
    }
    memcpy(zone.q, upright[axis], sizeof(zone.q));
    zone.period_us = in->period_us;
    zone.half = (int32_t)(((uint32_t)in->period_us * 21493UL) >> 16);
    zone.pull = (int32_t)(((uint32_t)in->period_us * 17180UL) >> 16);
    zone.tick_n = (uint16_t)((ZONE_TICK_US + in->period_us / 2U) / in->period_us);
    zone.fast = (uint16_t)(ZONE_FAST_US / in->period_us);
    zone.running = ZONE_SEGS;
    zone.started = true;
}

void algo_zone_reset(void)
{
    memset(&zone, 0, sizeof(zone));
    memset(zone_seg, 0, sizeof(zone_seg));
    memset(zone_votes, 0, sizeof(zone_votes));
    zone.running = ZONE_SEGS;
}

void algo_zone_bias(int32_t bias[3])
{
    memcpy(bias, zone_bias, sizeof(zone_bias));
}

/* The steps of algo_zone_track() are functions of their own, and so are the sums above that take
   64 bits, so that their working variables are not all on the stack at once. */

/* Half the turn of this sample, Q30, from the gyro less its bias. A few samples missing are taken
   at this sample's rate. */
static void _zone_turn(const int16_t *gyro, uint16_t steps, int32_t *h)
{
    uint8_t i;

    for (i = 0U; i < 3U; i++)
    {
        h[i] = (int32_t)((((int64_t)gyro[i] * 256 - zone_bias[i]) * zone.half * steps) >> 8);
    }
}

/* The pull is added to the turn: towards the accelerometer, about the axis that is across it and
   the up the attitude has. */
static void _zone_pull(const int16_t *accel, int32_t *h)
{
    int32_t up[3];
    int32_t e[3];
    int32_t pull = zone.pull;
    uint8_t i;

    up[0] = _zone_pair(zone.q[1], zone.q[3], -zone.q[0], zone.q[2]);
    up[1] = _zone_pair(zone.q[2], zone.q[3], zone.q[0], zone.q[1]);
    up[2] = ONE14 - _zone_pair(zone.q[1], zone.q[1], zone.q[2], zone.q[2]);
    e[0] = accel[1] * up[2] - accel[2] * up[1];
    e[1] = accel[2] * up[0] - accel[0] * up[2];
    e[2] = accel[0] * up[1] - accel[1] * up[0];
    if (zone.fast != 0U)
    {
        zone.fast--;
        pull *= 32;
    }
    for (i = 0U; i < 3U; i++)
    {
        h[i] += (int32_t)(((int64_t)e[i] * pull) >> 16);
    }
}

/* The attitude times the small turn (1 - |h|^2 / 2, h (1 - |h|^2 / 6)), then back to length one. */
static void _zone_rotate(const int32_t *h)
{
    /* The product of two quaternions: component k is the sum over i of q[i] times the component
       of the turn named here, 1 to 4, taken negative where the number is. */
    static const int8_t with[4][4] = {{1, -2, -3, -4}, {2, 1, 4, -3}, {3, -4, 1, 2}, {4, 3, -2, 1}};
    int32_t d[4];
    int32_t r[4];
    int32_t scale;
    int32_t term;
    int64_t size;
    uint8_t i;
    uint8_t k;

    size = _zone_square(h, 3U);
    d[0] = (int32_t)(ONE30 - (size >> 1));
    scale = ONE30 - (int32_t)size / 6;
    for (i = 0U; i < 3U; i++)
    {
        d[i + 1U] = _zone_mul(h[i], scale);
    }
    for (k = 0U; k < 4U; k++)
    {
        r[k] = 0;
        for (i = 0U; i < 4U; i++)
        {
            if (with[k][i] < 0)
            {
                term = -_zone_mul(zone.q[i], d[-with[k][i] - 1]);
            }
            else
            {
                term = _zone_mul(zone.q[i], d[with[k][i] - 1]);
            }
            r[k] += term;
        }
    }
    size = _zone_square(r, 4U);
    scale = (int32_t)((3 * (int64_t)ONE30 - size) >> 1);
    for (i = 0U; i < 4U; i++)
    {
        zone.q[i] = _zone_mul(r[i], scale);
        zone.tick_sum[i] += zone.q[i] >> 6;
    }
}

/* At rest for a second: what the gyro shows is its bias. */
static void _zone_rest(const int16_t *gyro, const int16_t *accel)
{
    int16_t value;
    uint8_t i;

    for (i = 0U; i < 6U; i++)
    {
        value = i < 3U ? gyro[i] : accel[i - 3U];
        if (zone.rest_n == 0U || value < zone.rest_min[i])
        {
            zone.rest_min[i] = value;
        }
        if (zone.rest_n == 0U || value > zone.rest_max[i])
        {
            zone.rest_max[i] = value;
        }
    }
    for (i = 0U; i < 3U; i++)
    {
        zone.rest_sum[i] = zone.rest_n == 0U ? gyro[i] : zone.rest_sum[i] + gyro[i];
    }
    if (++zone.rest_n >= 4U * zone.tick_n)
    {
        for (i = 0U; i < 6U; i++)
        {
            if (zone.rest_max[i] - zone.rest_min[i] > (i < 3U ? ZONE_REST_GYRO : ZONE_REST_ACCEL))
            {
                break;
            }
        }
        if (i == 6U)
        {
            for (i = 0U; i < 3U; i++)
            {
                zone_bias[i] = zone.rest_sum[i] * 256 / (int32_t)zone.rest_n;
            }
        }
        zone.rest_n = 0U;
    }
}

void algo_zone_track(const algo_in_t *in)
{
    const int16_t gyro[3] = {in->sample->gx, in->sample->gy, in->sample->gz};
    const int16_t accel[3] = {in->sample->ax, in->sample->ay, in->sample->az};
    int32_t h[3];
    uint16_t steps;

    if (in->period_us == 0U)
    {
        return;
    }
    steps = (uint16_t)(in->count - zone.count);
    if (!zone.started || in->period_us != zone.period_us || steps > ZONE_GAP_MAX + 1U)
    {
        _zone_start(in);
        steps = 1U;
    }
    if (steps == 0U)
    {
        steps = 1U;
    }
    zone.count = in->count;

    _zone_turn(gyro, steps, h);
    _zone_pull(accel, h);
    _zone_rotate(h);
    _zone_rest(gyro, accel);

    /* A tick is full: its mean attitude joins the last four. */
    if (in->pressed != 0U)
    {
        zone.pressed_in_tick++;
    }
    if (++zone.in_tick >= zone.tick_n)
    {
        zone.tick_at = (uint8_t)((zone.tick_at + 1U) % 4U);
        _zone_unit(zone.tick_sum, zone.tick[zone.tick_at], 4U);
        if (zone.ticks < 4U)
        {
            zone.ticks++;
        }
        zone.tick_pressed = 2U * zone.pressed_in_tick >= zone.in_tick;
        zone.tick_seq++;
        memset(zone.tick_sum, 0, sizeof(zone.tick_sum));
        zone.in_tick = 0U;
        zone.pressed_in_tick = 0U;
    }
}

bool algo_zone_judge(const algo_in_t *in, zone_out_t *out)
{
    uint8_t passed;

    if (!zone.started)
    {
        return false;
    }
    passed = (uint8_t)(zone.tick_seq - zone.judged_seq);
    if (passed != 0U)
    {
        zone.judged_seq = zone.tick_seq;
        _zone_tick(in->brush_ms, passed > 1U);
    }
    if (zone.since_sent < ZONE_SEND_GAP)
    {
        zone.since_sent++;
    }
    if (zone.send && zone.since_sent >= ZONE_SEND_GAP && _zone_send(out))
    {
        zone.since_sent = 0U;
        return true;
    }
    return false;
}
