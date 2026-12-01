/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-11-29                  Decouple from service/imu.h via algo_types.h.
 * 2026-12-02                  The double knock looks at the pressure.
 */
#ifndef __ALGO_H__
#define __ALGO_H__

#include "algo_types.h"
#include "algo_version.h"

#include <stdbool.h>
#include <stdint.h>

#define ALGO_SPEED_NONE 0x7F
#define ALGO_SPEED_PAUSE 0x7E

typedef struct
{
    const imu_sample_t *sample;
    uint16_t count;
    uint16_t period_us;
    uint32_t brush_ms;
    uint8_t pressed;
    uint8_t still;
} algo_in_t;

typedef struct
{
    uint8_t zone;
    uint32_t start_ms;
    uint16_t len_ms;
} zone_out_t;

/**
 * @brief    Reset all per-session algorithm state.
 */
void algo_reset(void);

/**
 * @brief    Return whether the current input is still.
 */
bool algo_still_feed(const algo_in_t *in);

/**
 * @brief    Return a confirmed segment on the true-brushing timeline if available.
 */
bool algo_zone_feed(const algo_in_t *in, zone_out_t *out);

/**
 * @brief    Return a speed step, no step, or a pause decision.
 */
int8_t algo_speed_feed(const algo_in_t *in);

/**
 * @brief    Report a double knock of the brush against something.
 *
 * Wants every sample in turn. When samples are skipped the count shows it, and the detector
 * starts over. Nothing may press on the bristles from some time before the first knock until the
 * second is confirmed: in->pressed has to stay 0 for that long. Stillness is not looked at.
 *
 * @return   True on the sample that confirms the second knock, about 40 ms after its onset.
 */
bool algo_tap_feed(const algo_in_t *in);

/**
 * @brief    Save the stationary bias if supported by the algorithm.
 */
bool algo_bias_save(bool still);

#endif
