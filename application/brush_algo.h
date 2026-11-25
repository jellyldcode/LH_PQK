/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#ifndef __BRUSH_ALGO_H__
#define __BRUSH_ALGO_H__

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    uint32_t brush_ms;
    uint32_t zone_ms[6];
    uint8_t zone;
    int8_t speed;
    bool pressed;
    bool still;
    bool brushing;
} brush_algo_status_t;

/**
 * @brief    Process up to eight new samples for the given product phase.
 *
 * @return   True if samples were consumed.
 */
bool brush_algo_task(uint8_t phase, bool diagnostic, uint32_t now);

/**
 * @brief    Return the live or last completed brushing session snapshot.
 */
const brush_algo_status_t *brush_algo_status(void);

/**
 * @brief    Consume a double-tap event eligible for a track change.
 */
bool brush_algo_take_tap(void);

/**
 * @brief    Ask the algorithm to save the last valid stationary bias once per session.
 */
bool brush_algo_save_bias(void);

/**
 * @brief    Discard the current session without saving its history or bias.
 */
void brush_algo_discard(void);

#endif
