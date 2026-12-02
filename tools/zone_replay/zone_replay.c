/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-12-02                  The first version.
 * 2026-12-02                  After a session the stillness call is fed through the power-off phase.
 * 2026-12-02                  A recording in the axes of the chip is turned into body axes.
 */
/* Runs the algorithms of algorithm/ on the computer, over recordings made by the host (.pqkrec,
   format 2), the way application/brush_algo.c calls them on the device: a session starts when the
   phase enters power-on, brush, pause or rebrush; every sample goes to the stillness call, then to
   the zones unless paused, to the speed step while the bristles are pressed on, and to the double
   knock. True brushing is pressure and not still, counted in microseconds as on the device. When
   a session goes straight to power-off, the samples of that phase still go to the stillness call
   and to nothing else: the device does so for as long as the sensor stays on, which is where the
   gyro bias is learned from a brush that has been put down.

       zone_replay [-v] [--prompted] [--from <s>] [--gyro <x> <y> <z>] <recording.pqkrec> [more recordings]

   -v          list every stretch of time the zones credit, and every time the gyro bias is learned.
   --prompted  the recording was brushed after the prompts of a firmware whose zones were stubs:
               a prompt every 20 s of true brushing, lower left, lower right, upper left, upper
               right, upper front, lower front. The credits are then judged against that order.
               From half a second before a prompt to two and a half after it no zone is expected.
   --from      what if the brush had been switched on later: the first so many seconds of the
               session are not fed to the algorithms at all.
   --gyro      what if the gyro had another bias: so many dps are added to every sample, per body
               axis.

   What a recording has lost between two batches is filled in on a straight line, so that the
   algorithms see an unbroken run as they do on the device; lines the host wrote twice are left
   out. Exit code 0, or 2 when a file could not be read.

   The algorithms take samples in body axes, X towards the brush head and Z where the bristles
   point, and a recording has them so when its header says IMU revision 4. Revision 3 is firmware
   up to V0.0.22, which sent the axes of the chip: such a recording is turned on reading, the way
   device/lsm6dsoe.c turns the samples now, and the output says so. */
#include "algo.h"
#include "algo_zone.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRAME_STATUS 0x70U
#define FRAME_IMU    0x72U
#define STATUS_SIZE  32U
#define POINT_SIZE   12U
#define MAX_POINTS   32U
#define MAX_PRESS    7U
#define MAX_FILL     64U /* A longer break is left as one: the algorithms see the sample count jump. */
#define CHIP_AXES    3U  /* The IMU revision of a recording whose samples are in the axes of the chip. */

typedef struct
{
    imu_sample_t imu;
    uint16_t count;  /* The sample count of the device. */
    uint8_t phase;   /* From the last status frame before the sample; 0xFF before the first. */
    uint8_t pressed;
} sample_t;

typedef struct
{
    sample_t *samples;
    size_t count;
    size_t room;
    uint32_t period_us;
    uint32_t filled;   /* Samples the recording had lost. */
    uint32_t repeated; /* Samples of lines that came twice. */
    bool chip_axes;    /* The recording has the axes of the chip: its samples were turned on reading. */
} recording_t;

static const char *const zone_names[] = {"none", "lower left", "lower right", "upper left", "upper right", "upper front", "lower front"};

static char *read_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    char *text = NULL;
    long length;

    if (file == NULL)
    {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) == 0 && (length = ftell(file)) >= 0 && fseek(file, 0, SEEK_SET) == 0)
    {
        text = malloc((size_t)length + 1U);
        if (text != NULL && fread(text, 1, (size_t)length, file) == (size_t)length)
        {
            text[length] = '\0';
        }
        else
        {
            free(text);
            text = NULL;
        }
    }
    fclose(file);
    return text;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
    {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F')
    {
        return c - 'A' + 10;
    }
    if (c >= 'a' && c <= 'f')
    {
        return c - 'a' + 10;
    }
    return -1;
}

/* Decodes the hex digits up to the end of the line. Returns the number of bytes, 0 for a bad line. */
static size_t decode_hex(const char *text, uint8_t *out, size_t room)
{
    size_t n = 0U;

    while (hex_value(text[0]) >= 0 && hex_value(text[1]) >= 0)
    {
        if (n == room)
        {
            return 0U;
        }
        out[n++] = (uint8_t)(hex_value(text[0]) * 16 + hex_value(text[1]));
        text += 2;
    }
    return (*text == '\0' || *text == '\r' || *text == '\n') ? n : 0U;
}

static bool add_sample(recording_t *rec, const sample_t *sample)
{
    if (rec->count == rec->room)
    {
        size_t room = rec->room == 0U ? 4096U : rec->room * 2U;
        sample_t *grown = realloc(rec->samples, room * sizeof(*grown));

        if (grown == NULL)
        {
            return false;
        }
        rec->samples = grown;
        rec->room = room;
    }
    rec->samples[rec->count++] = *sample;
    return true;
}

static int16_t s16(const uint8_t *p)
{
    return (int16_t)(uint16_t)(p[0] | (p[1] << 8));
}

static int16_t negated(int16_t value)
{
    return value == INT16_MIN ? INT16_MAX : (int16_t)-value;
}

/* One point of a batch, in body axes. From the axes of the chip: body X is chip Y, body Y is chip
   X, body Z is chip -Z, for the acceleration and the angular rate alike. */
static void read_point(const uint8_t *p, bool chip_axes, imu_sample_t *imu)
{
    imu->ax = s16(&p[chip_axes ? 2 : 0]);
    imu->ay = s16(&p[chip_axes ? 0 : 2]);
    imu->az = chip_axes ? negated(s16(&p[4])) : s16(&p[4]);
    imu->gx = s16(&p[chip_axes ? 8 : 6]);
    imu->gy = s16(&p[chip_axes ? 6 : 8]);
    imu->gz = chip_axes ? negated(s16(&p[10])) : s16(&p[10]);
}

/* Fills the samples lost between the last one kept and the next one on a straight line. */
static bool fill_gap(recording_t *rec, const sample_t *next, uint16_t lost)
{
    const sample_t last = rec->samples[rec->count - 1U];
    const int16_t *from = &last.imu.ax;
    const int16_t *to = &next->imu.ax;
    uint16_t i;
    uint8_t k;

    for (i = 1U; i <= lost; i++)
    {
        sample_t sample = last;
        int16_t *value = &sample.imu.ax;

        for (k = 0U; k < 6U; k++)
        {
            value[k] = (int16_t)(from[k] + ((int32_t)to[k] - from[k]) * i / (lost + 1));
        }
        sample.count = (uint16_t)(last.count + i);
        if (!add_sample(rec, &sample))
        {
            return false;
        }
    }
    rec->filled += lost;
    return true;
}

/* The lines of a recording: "#PQKREC 2", "H {json}", then "U <host ms> <frame in hex>" for every
   frame of the device, and "END ..." last. Frames as in the frame table of the host. */
static bool load_recording(const char *path, recording_t *rec)
{
    char *text = read_file(path);
    char *line;
    char *next;
    const char *field;
    uint8_t frame[6U + POINT_SIZE * MAX_POINTS + MAX_PRESS];
    uint16_t next_count = 0U;
    uint8_t phase = 0xFFU;
    uint8_t pressed = 0U;
    bool have = false;
    bool ok = true;

    memset(rec, 0, sizeof(*rec));
    if (text == NULL)
    {
        fprintf(stderr, "%s: cannot read\n", path);
        return false;
    }
    if (strncmp(text, "#PQKREC 2", 9) != 0)
    {
        fprintf(stderr, "%s: not a recording of format 2\n", path);
        free(text);
        return false;
    }
    field = strstr(text, "\"period_us\":");
    if (field != NULL)
    {
        rec->period_us = (uint32_t)strtoul(field + 12, NULL, 10);
    }
    if (rec->period_us == 0U || rec->period_us > 0xFFFFU)
    {
        fprintf(stderr, "%s: no sample period in the header\n", path);
        free(text);
        return false;
    }
    field = strstr(text, "\"imu_rev\":");
    rec->chip_axes = field != NULL && strtoul(field + 10, NULL, 10) == CHIP_AXES;
    for (line = text; ok && line != NULL && *line != '\0'; line = next)
    {
        const char *end = strchr(line, '\n');
        const char *hex;
        size_t length;

        next = end == NULL ? NULL : (char *)end + 1;
        if (end == NULL)
        {
            end = line + strlen(line);
        }
        if (strncmp(line, "END ", 4) == 0)
        {
            break;
        }
        if (end - line < 4 || line[0] != 'U' || line[1] != ' ' || (hex = memchr(line + 2, ' ', (size_t)(end - line - 2))) == NULL)
        {
            continue;
        }
        length = decode_hex(hex + 1, frame, sizeof(frame));
        if (length == STATUS_SIZE && frame[0] == FRAME_STATUS)
        {
            /* A status frame written twice carries the count of samples already kept: its phase
               is no news. One that is ahead of the batches is news all the same. */
            if (!have || (uint16_t)((uint16_t)(frame[26] | (frame[27] << 8)) - next_count) < 0x8000U)
            {
                phase = frame[1];
            }
        }
        else if (length >= 6U && frame[0] == FRAME_IMU)
        {
            uint16_t first = (uint16_t)(frame[2] | (frame[3] << 8));
            uint8_t points = frame[4];
            uint8_t records;
            uint8_t record = 0U;
            uint8_t begin = 0U;
            uint8_t i;

            if (points > MAX_POINTS || length < 6U + POINT_SIZE * points)
            {
                continue;
            }
            records = frame[5U + POINT_SIZE * points];
            if (records > MAX_PRESS || length != 6U + POINT_SIZE * points + records)
            {
                continue;
            }
            if (have && first != next_count)
            {
                uint16_t step = (uint16_t)(first - next_count);

                if (step >= 0x8000U)
                {
                    /* Starts before the count already reached: a line the host wrote twice. */
                    uint16_t behind = (uint16_t)(0U - step);

                    if (behind >= points)
                    {
                        rec->repeated += points;
                        continue;
                    }
                    begin = (uint8_t)behind;
                    rec->repeated += behind;
                }
                else if (points != 0U && rec->count != 0U && step <= MAX_FILL)
                {
                    sample_t ahead;

                    memset(&ahead, 0, sizeof(ahead));
                    read_point(&frame[5U], rec->chip_axes, &ahead.imu);
                    ok = ok && fill_gap(rec, &ahead, step);
                }
            }
            for (i = begin; i < points; i++)
            {
                const uint8_t *p = &frame[5U + POINT_SIZE * i];
                sample_t sample;

                /* A pressure record: bit 0-4 the point it was read at, bit 6 valid, bit 7 pressed. */
                for (; record < records && (frame[6U + POINT_SIZE * points + record] & 0x1FU) <= i; record++)
                {
                    if ((frame[6U + POINT_SIZE * points + record] & 0x40U) != 0U)
                    {
                        pressed = (frame[6U + POINT_SIZE * points + record] & 0x80U) != 0U;
                    }
                }
                read_point(p, rec->chip_axes, &sample.imu);
                sample.count = (uint16_t)(first + i);
                sample.phase = phase;
                sample.pressed = pressed;
                ok = ok && add_sample(rec, &sample);
            }
            for (; record < records; record++)
            {
                if ((frame[6U + POINT_SIZE * points + record] & 0x40U) != 0U)
                {
                    pressed = (frame[6U + POINT_SIZE * points + record] & 0x80U) != 0U;
                }
            }
            next_count = (uint16_t)(first + points);
            have = true;
        }
    }
    free(text);
    if (!ok)
    {
        fprintf(stderr, "%s: out of memory\n", path);
        free(rec->samples);
        memset(rec, 0, sizeof(*rec));
    }
    return ok;
}

static const char *file_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *back = strrchr(path, '\\');

    if (back != NULL && (slash == NULL || back > slash))
    {
        slash = back;
    }
    return slash == NULL ? path : slash + 1;
}

static bool brush_phase(uint8_t phase)
{
    return phase == 1U || phase == 2U || phase == 3U || phase == 5U;
}

/* The zone the prompts ask for at this moment of true brushing, 1 to 6, or 0 where none is expected. */
static uint8_t prompted_zone(uint32_t ms)
{
    uint32_t zone = ms / 20000U;
    uint32_t into = ms % 20000U;

    if (zone >= 6U || into >= 19500U || (zone != 0U && into < 2500U))
    {
        return 0U;
    }
    return (uint8_t)(zone + 1U);
}

static int replay(const char *path, bool verbose, bool prompted, double from_s, const double *gyro_dps)
{
    recording_t rec;
    uint64_t brush_us = 0U;
    uint64_t skipped_us = 0U; /* True brushing in what --from leaves out. */
    uint64_t session_us = 0U; /* Time into the first session. */
    uint32_t zone_ms[7] = {0U};
    uint32_t reached[7] = {0U};
    uint32_t right_ms = 0U;
    uint32_t wrong_ms = 0U;
    uint32_t extra_ms = 0U;
    uint32_t wrong_by[7][7] = {{0U}};
    uint64_t expected_us = 0U;
    uint32_t steps[15] = {0U};
    uint32_t none = 0U;
    uint32_t paused = 0U;
    uint32_t pressed_samples = 0U;
    uint32_t changes = 0U;
    uint32_t knocks = 0U;
    uint32_t sessions = 0U;
    uint32_t learned = 0U;        /* Times the gyro bias was learned. */
    uint32_t learned_after = 0U;  /* Those of them after the session was over. */
    double learned_at_s = 0.0;    /* The first of them, into the recording. */
    double learned_brush_s = 0.0;
    int32_t bias[3];
    int32_t bias_was[3];
    int8_t last_step = ALGO_SPEED_NONE;
    bool active = false;
    bool after = false;           /* Power-off straight from a session: the stillness call is still fed. */
    size_t i;
    uint8_t z;

    if (!load_recording(path, &rec))
    {
        return 2;
    }
    algo_zone_bias(bias_was);
    printf("%s\n", file_name(path));
    printf("  %lu samples, period %lu us, %.1f s; %lu filled in, %lu left out as written twice\n", (unsigned long)rec.count,
           (unsigned long)rec.period_us, rec.count * (rec.period_us / 1.0e6), (unsigned long)rec.filled, (unsigned long)rec.repeated);
    if (rec.chip_axes)
    {
        printf("  IMU revision %u: recorded in the axes of the chip, turned into body axes here\n", (unsigned)CHIP_AXES);
    }

    for (i = 0U; i < rec.count; i++)
    {
        sample_t *sample = &rec.samples[i];
        algo_in_t in;
        zone_out_t out;
        bool count_brush;
        bool brushing;
        int8_t step;

        if (!brush_phase(sample->phase))
        {
            after = sample->phase == 10U && (active || after);
            active = false;
            if (!after)
            {
                continue;
            }
        }
        else
        {
            after = false;
        }
        sample->imu.gx = (int16_t)(sample->imu.gx + (int32_t)(gyro_dps[0] / 0.035));
        sample->imu.gy = (int16_t)(sample->imu.gy + (int32_t)(gyro_dps[1] / 0.035));
        sample->imu.gz = (int16_t)(sample->imu.gz + (int32_t)(gyro_dps[2] / 0.035));
        if (!after && sessions == 0U && session_us < (uint64_t)(from_s * 1.0e6))
        {
            session_us += rec.period_us;
            if (sample->phase != 3U && sample->pressed != 0U)
            {
                skipped_us += rec.period_us;
            }
            continue;
        }
        if (!after && !active)
        {
            active = true;
            sessions++;
            algo_reset();
            if (sessions > 1U)
            {
                printf("  another session starts at sample %lu: what follows adds to the same sums\n", (unsigned long)i);
            }
        }
        count_brush = !after && sample->phase != 3U;
        in.sample = &sample->imu;
        in.count = sample->count;
        in.period_us = (uint16_t)rec.period_us;
        in.pressed = after ? 0U : sample->pressed;
        in.brush_ms = (uint32_t)(brush_us / 1000U);
        in.still = algo_still_feed(&in) ? 1U : 0U;
        algo_zone_bias(bias);
        if (memcmp(bias, bias_was, sizeof(bias)) != 0)
        {
            memcpy(bias_was, bias, sizeof(bias));
            if (learned++ == 0U)
            {
                learned_at_s = i * (rec.period_us / 1.0e6);
                learned_brush_s = brush_us / 1.0e6;
            }
            if (after)
            {
                learned_after++;
            }
            if (verbose)
            {
                printf("    at %6.1f s of brushing%s: the brush is at rest, gyro bias %.3f %.3f %.3f dps\n", brush_us / 1.0e6,
                       after ? ", the session over" : "", bias[0] / 256.0 * 0.035, bias[1] / 256.0 * 0.035, bias[2] / 256.0 * 0.035);
            }
        }
        if (after)
        {
            continue;
        }
        brushing = count_brush && sample->pressed != 0U && in.still == 0U;
        if (brushing)
        {
            brush_us += rec.period_us;
            if (prompted && prompted_zone((uint32_t)((brush_us + skipped_us) / 1000U)) != 0U)
            {
                expected_us += rec.period_us;
            }
        }
        in.brush_ms = (uint32_t)(brush_us / 1000U);
        if (count_brush && algo_zone_feed(&in, &out))
        {
            if (out.zone > 6U || out.len_ms == 0U || out.start_ms > in.brush_ms || out.len_ms > in.brush_ms - out.start_ms)
            {
                printf("  REFUSED by the device: zone %u, %lu ms for %u ms, at %lu ms\n", out.zone, (unsigned long)out.start_ms, out.len_ms,
                       (unsigned long)in.brush_ms);
            }
            else
            {
                uint32_t at;

                zone_ms[out.zone] += out.len_ms;
                if (reached[out.zone] == 0U && zone_ms[out.zone] >= 10000U)
                {
                    reached[out.zone] = in.brush_ms;
                }
                if (verbose)
                {
                    printf("    at %6.1f s of brushing: %-11s %6.1f s to %6.1f s\n", in.brush_ms / 1000.0, zone_names[out.zone], out.start_ms / 1000.0,
                           (out.start_ms + out.len_ms) / 1000.0);
                }
                for (at = out.start_ms; prompted && at < out.start_ms + out.len_ms; at++)
                {
                    uint8_t want = prompted_zone(at + (uint32_t)(skipped_us / 1000U));

                    if (want == 0U)
                    {
                        extra_ms++;
                    }
                    else if (want == out.zone)
                    {
                        right_ms++;
                    }
                    else
                    {
                        wrong_ms++;
                        wrong_by[want][out.zone]++;
                    }
                }
            }
        }
        if (count_brush && sample->pressed != 0U)
        {
            step = algo_speed_feed(&in);
            pressed_samples++;
            if (step == ALGO_SPEED_NONE)
            {
                none++;
            }
            else if (step == ALGO_SPEED_PAUSE)
            {
                paused++;
            }
            else if (step >= -2 && step <= 12)
            {
                steps[step + 2]++;
                if (last_step != ALGO_SPEED_NONE && last_step != ALGO_SPEED_PAUSE && step != last_step)
                {
                    changes++;
                }
                last_step = step;
            }
        }
        if (algo_tap_feed(&in) && count_brush)
        {
            knocks++;
            if (verbose)
            {
                printf("    double knock at %.1f s of brushing\n", in.brush_ms / 1000.0);
            }
        }
    }

    if (from_s > 0.0)
    {
        printf("  the first %.1f s of the session left out, %.1f s of true brushing in them\n", session_us / 1.0e6, skipped_us / 1.0e6);
    }
    printf("  true brushing %.1f s\n", brush_us / 1.0e6);
    printf("  credited:");
    for (z = 1U; z <= 6U; z++)
    {
        printf(" %s %.1f s%s", zone_names[z], zone_ms[z] / 1000.0, z < 6U ? "," : "\n");
    }
    printf("  ten seconds reached at:");
    for (z = 1U; z <= 6U; z++)
    {
        if (reached[z] != 0U)
        {
            printf(" %s %.0f s%s", zone_names[z], reached[z] / 1000.0, z < 6U ? "," : "\n");
        }
        else
        {
            printf(" %s never%s", zone_names[z], z < 6U ? "," : "\n");
        }
    }
    if (prompted)
    {
        uint8_t a;

        printf("  against the prompts: right %.1f s, wrong %.1f s, not credited %.1f s of %.1f s; %.1f s credited where no zone is expected\n",
               right_ms / 1000.0, wrong_ms / 1000.0, expected_us / 1.0e6 - (right_ms + wrong_ms) / 1000.0, expected_us / 1.0e6, extra_ms / 1000.0);
        for (z = 1U; z <= 6U; z++)
        {
            for (a = 1U; a <= 6U; a++)
            {
                if (wrong_by[z][a] != 0U)
                {
                    printf("    %s credited as %s: %.1f s\n", zone_names[z], zone_names[a], wrong_by[z][a] / 1000.0);
                }
            }
        }
    }
    printf("  speed step, share of the pressed time:");
    for (z = 0U; z < 15U; z++)
    {
        if (steps[z] != 0U)
        {
            printf(" %d: %.0f%%", (int)z - 2, 100.0 * steps[z] / (pressed_samples == 0U ? 1U : pressed_samples));
        }
    }
    printf("; none %.0f%%, pause %.0f%%; the step moved %lu times\n", 100.0 * none / (pressed_samples == 0U ? 1U : pressed_samples),
           100.0 * paused / (pressed_samples == 0U ? 1U : pressed_samples), (unsigned long)changes);
    printf("  double knocks: %lu\n", (unsigned long)knocks);
    algo_zone_bias(bias);
    printf("  gyro bias at the end: %.3f %.3f %.3f dps; ", bias[0] / 256.0 * 0.035, bias[1] / 256.0 * 0.035, bias[2] / 256.0 * 0.035);
    if (learned == 0U)
    {
        printf("never learned in this recording\n\n");
    }
    else
    {
        printf("learned %lu times, %lu of them with the session over; first %.1f s into the recording, at %.1f s of brushing\n\n", (unsigned long)learned,
               (unsigned long)learned_after, learned_at_s, learned_brush_s);
    }
    free(rec.samples);
    return 0;
}

int main(int argc, char *argv[])
{
    double gyro_dps[3] = {0.0, 0.0, 0.0};
    double from_s = 0.0;
    bool verbose = false;
    bool prompted = false;
    int result = 0;
    int files = 0;
    int i;

    /* The options first, wherever they stand; then the recordings in their order. */
    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-v") == 0)
        {
            verbose = true;
        }
        else if (strcmp(argv[i], "--prompted") == 0)
        {
            prompted = true;
        }
        else if (strcmp(argv[i], "--from") == 0 && i + 1 < argc)
        {
            from_s = atof(argv[++i]);
        }
        else if (strcmp(argv[i], "--gyro") == 0 && i + 3 < argc)
        {
            gyro_dps[0] = atof(argv[++i]);
            gyro_dps[1] = atof(argv[++i]);
            gyro_dps[2] = atof(argv[++i]);
        }
    }
    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--from") == 0)
        {
            i += 1;
        }
        else if (strcmp(argv[i], "--gyro") == 0)
        {
            i += 3;
        }
        else if (argv[i][0] != '-')
        {
            int one = replay(argv[i], verbose, prompted, from_s, gyro_dps);

            files++;
            if (one > result)
            {
                result = one;
            }
        }
    }
    if (files == 0)
    {
        fprintf(stderr, "usage: zone_replay [-v] [--prompted] [--from <s>] [--gyro <x> <y> <z>] <recording.pqkrec> [more recordings]\n");
        return 2;
    }
    return result;
}
