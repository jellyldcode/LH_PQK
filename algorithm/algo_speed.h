/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-12-02                  The first version.
 */
#ifndef ALGO_SPEED_H
#define ALGO_SPEED_H

#include "algo.h"

/**
 * @brief    Forget the strokes and the step.
 */
void algo_speed_reset(void);

/**
 * @brief    The speed step of the brushing, from the strokes along the handle.
 *
 * Wants the samples with pressure on the bristles, in turn; a break in the sample count starts the
 * strokes over.
 *
 * @return   -2 to 12, ALGO_SPEED_NONE before two strokes have been seen, or ALGO_SPEED_PAUSE when
 *           the bristles are pressed on and there is no stroke.
 */
int8_t algo_speed_step(const algo_in_t *in);

#endif /* ALGO_SPEED_H */
