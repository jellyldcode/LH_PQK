/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-12-01                  The first version.
 * 2026-12-02                  A recording in the axes of the chip is turned into body axes.
 */
/* Runs the double knock detector of algorithm/algo.c on the computer, over recordings made by the
   host (.pqkrec, format 2), and compares what it reports with the TAP2 labels the host keeps next
   to a recording (<recording>.pqkann.json).

       tap_replay <recording.pqkrec> [more recordings]

   Exit code 0: no labelled recording has a missed or an extra double knock. 1: one has. 2: a file
   could not be read. A recording without a label file is replayed and listed, not judged.

   Only the detector is run. The firmware listens to it in the phases power-on, brushing and
   rebrush (1, 2, 5); the phase of every report is shown so that this can be seen.

   Samples go to the detector in body axes, as on the device. A recording whose header says IMU
   revision 3 has the axes of the chip, from firmware up to V0.0.22, and is turned on reading the
   way device/lsm6dsoe.c turns the samples now. */
#include "algo.h"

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
#define MATCH_MS     100U /* A report this long after the end of a label still belongs to it. */
#define CHIP_AXES    3U   /* The IMU revision of a recording whose samples are in the axes of the chip. */

typedef struct
{
    imu_sample_t imu;
    uint32_t ordinal; /* Place on the sample axis of the recording, lost samples included. */
    uint16_t count;   /* The sample count of the device. */
    uint8_t phase;    /* From the last status frame before the sample; 0xFF before the first. */
    uint8_t pressed;
} sample_t;

typedef struct
{
    uint32_t from;
    uint32_t to; /* One past the last sample. */
    bool matched;
} label_t;

typedef struct
{
    sample_t *samples;
    size_t count;
    size_t room;
    uint32_t period_us;
    uint32_t lost;
    bool chip_axes; /* The recording has the axes of the chip: its samples were turned on reading. */
} recording_t;

static char *read_file(const char *path, size_t *size)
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
            *size = (size_t)length;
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

/* The lines of a recording: "#PQKREC 2", "H {json}", then "U <host ms> <frame in hex>" for every
   frame of the device, and "END ..." last. Frames as in the frame table of the host. */
static bool load_recording(const char *path, recording_t *rec)
{
    size_t size = 0U;
    char *text = read_file(path, &size);
    char *line;
    char *next;
    const char *field;
    uint8_t frame[6U + POINT_SIZE * MAX_POINTS + MAX_PRESS];
    uint32_t ordinal = 0U;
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
            phase = frame[1];
        }
        else if (length >= 6U && frame[0] == FRAME_IMU)
        {
            uint16_t first = (uint16_t)(frame[2] | (frame[3] << 8));
            uint8_t points = frame[4];
            uint8_t records;
            uint8_t record = 0U;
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
                rec->lost += (uint16_t)(first - next_count);
                ordinal += (uint16_t)(first - next_count);
            }
            for (i = 0U; i < points; i++)
            {
                const uint8_t *p = &frame[5U + POINT_SIZE * i];
                sample_t sample;

                /* A pressure record: bit 0-4 the point it was read at, bit 6 valid, bit 7 pressed. */
                for (; record < records && (frame[6U + POINT_SIZE * points + record] & 0x1FU) <= i; record++)
                {
                    pressed = (frame[6U + POINT_SIZE * points + record] & 0xC0U) == 0xC0U;
                }
                read_point(p, rec->chip_axes, &sample.imu);
                sample.ordinal = ordinal + i;
                sample.count = (uint16_t)(first + i);
                sample.phase = phase;
                sample.pressed = pressed;
                ok = ok && add_sample(rec, &sample);
            }
            for (; record < records; record++)
            {
                pressed = (frame[6U + POINT_SIZE * points + record] & 0xC0U) == 0xC0U;
            }
            ordinal += points;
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

/* The number after "key": inside one label object, or -1. */
static long label_number(const char *object, const char *end, const char *key)
{
    const char *at = strstr(object, key);

    if (at == NULL || at >= end)
    {
        return -1;
    }
    at = strchr(at + strlen(key), ':');
    return at == NULL || at >= end ? -1 : strtol(at + 1, NULL, 10);
}

/* The TAP2 labels of {"format":1,"labels":[{"code":"TAP2","from":192,"to":218},...],...}.
   Returns their number, or -1 when the recording has no label file. */
static long load_labels(const char *recording_path, label_t **labels)
{
    size_t size = strlen(recording_path) + sizeof(".pqkann.json");
    char *path = malloc(size);
    char *text;
    const char *object;
    long count = 0;

    *labels = NULL;
    if (path == NULL)
    {
        return -1;
    }
    snprintf(path, size, "%s.pqkann.json", recording_path);
    text = read_file(path, &size);
    free(path);
    if (text == NULL)
    {
        return -1;
    }
    object = strstr(text, "\"labels\"");
    while (object != NULL && (object = strchr(object, '{')) != NULL)
    {
        const char *end = strchr(object, '}');
        const char *code;
        long from;
        long to;

        if (end == NULL)
        {
            break;
        }
        code = strstr(object, "\"TAP2\"");
        from = label_number(object, end, "\"from\"");
        to = label_number(object, end, "\"to\"");
        if (code != NULL && code < end && from >= 0 && to > from)
        {
            label_t *grown = realloc(*labels, (size_t)(count + 1) * sizeof(*grown));

            if (grown == NULL)
            {
                break;
            }
            *labels = grown;
            grown[count].from = (uint32_t)from;
            grown[count].to = (uint32_t)to;
            grown[count].matched = false;
            count++;
        }
        object = end + 1;
    }
    free(text);
    return count;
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

/* Returns 0 when the recording is in order or has no labels, 1 when something is missed or extra,
   2 when it cannot be read. */
static int replay(const char *path)
{
    recording_t rec;
    label_t *labels;
    long label_count;
    long reported = 0;
    long matched = 0;
    long extra = 0;
    long missed;
    long k;
    size_t i;
    uint32_t tolerance;
    bool outside = false;

    if (!load_recording(path, &rec))
    {
        return 2;
    }
    label_count = load_labels(path, &labels);
    tolerance = (MATCH_MS * 1000U + rec.period_us / 2U) / rec.period_us;

    printf("%s\n", file_name(path));
    printf("  %lu samples, period %lu us, %.1f s, %lu lost", (unsigned long)rec.count, (unsigned long)rec.period_us,
           rec.count == 0U ? 0.0 : (rec.samples[rec.count - 1U].ordinal + 1U) * (rec.period_us / 1.0e6), (unsigned long)rec.lost);
    if (label_count < 0)
    {
        printf("; no label file\n");
    }
    else
    {
        printf("; %ld TAP2 labels\n", label_count);
    }
    if (rec.chip_axes)
    {
        printf("  IMU revision %u: recorded in the axes of the chip, turned into body axes here\n", (unsigned)CHIP_AXES);
    }

    algo_reset();
    for (i = 0U; i < rec.count; i++)
    {
        const sample_t *sample = &rec.samples[i];
        algo_in_t in;
        long found = -1;

        in.sample = &sample->imu;
        in.count = sample->count;
        in.period_us = (uint16_t)rec.period_us;
        in.brush_ms = 0U;
        in.pressed = sample->pressed;
        in.still = 0U;
        if (!algo_tap_feed(&in))
        {
            continue;
        }
        reported++;
        for (k = 0; k < label_count && found < 0; k++)
        {
            if (!labels[k].matched && sample->ordinal >= labels[k].from && sample->ordinal < labels[k].to + tolerance)
            {
                labels[k].matched = true;
                found = k;
            }
        }
        if (found >= 0)
        {
            matched++;
        }
        else if (label_count >= 0)
        {
            extra++;
        }
        outside = outside || (sample->phase != 1U && sample->phase != 2U && sample->phase != 5U);
        printf("  %3ld  double knock at %7.2f s, sample %5lu, phase ", reported, sample->ordinal * (rec.period_us / 1.0e6),
               (unsigned long)sample->ordinal);
        if (sample->phase == 0xFFU)
        {
            printf("?");
        }
        else
        {
            printf("%u", (unsigned)sample->phase);
        }
        printf(", %s", sample->pressed != 0U ? "pressed" : "free");
        if (found >= 0)
        {
            printf(", label %ld\n", found + 1);
        }
        else
        {
            puts(label_count >= 0 ? ", NO LABEL" : "");
        }
    }
    missed = label_count < 0 ? 0 : label_count - matched;
    for (k = 0; k < label_count; k++)
    {
        if (!labels[k].matched)
        {
            printf("  MISSED label %ld, samples %lu to %lu, %.2f s\n", k + 1, (unsigned long)labels[k].from, (unsigned long)labels[k].to,
                   labels[k].from * (rec.period_us / 1.0e6));
        }
    }
    if (outside)
    {
        printf("  note: some reports fall in a phase other than 1, 2, 5, where the firmware does not listen\n");
    }
    if (label_count < 0)
    {
        printf("  %ld reported\n\n", reported);
    }
    else
    {
        printf("  %ld reported, %ld labelled: %ld matched, %ld missed, %ld extra\n\n", reported, label_count, matched, missed, extra);
    }
    free(labels);
    free(rec.samples);
    return missed != 0 || extra != 0 ? 1 : 0;
}

int main(int argc, char *argv[])
{
    int result = 0;
    int i;

    if (argc < 2)
    {
        fprintf(stderr, "usage: tap_replay <recording.pqkrec> [more recordings]\n");
        return 2;
    }
    for (i = 1; i < argc; i++)
    {
        int one = replay(argv[i]);

        if (one > result)
        {
            result = one;
        }
    }
    return result;
}
