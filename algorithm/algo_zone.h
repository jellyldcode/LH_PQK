/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-12-02                  The first version.
 */
#ifndef ALGO_ZONE_H
#define ALGO_ZONE_H

#include "algo.h"

/**
 * @brief    Forget the session. The gyro bias learned at rest is kept.
 */
void algo_zone_reset(void);

/**
 * @brief    Follow the attitude of the brush. Wants every sample, pressed or not, paused or not.
 */
void algo_zone_track(const algo_in_t *in);

/**
 * @brief    Give the next stretch of true-brushing time that has been credited to a zone.
 *
 * To be called after algo_zone_track() for the same sample, with the true-brushing time up to date.
 * A stretch is credited once and never taken back; stretches do not overlap.
 *
 * @return   True when *out has been filled.
 */
bool algo_zone_judge(const algo_in_t *in, zone_out_t *out);

/**
 * @brief    The gyro bias in use, in 1/256 count per axis. For the replay tool.
 */
void algo_zone_bias(int32_t bias[3]);

#endif /* ALGO_ZONE_H */
