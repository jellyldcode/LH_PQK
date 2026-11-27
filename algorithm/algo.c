/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "algo.h"

void algo_reset(void)
{
}

bool algo_still_feed(const algo_in_t *in)
{
    (void)in;
    return false;
}

bool algo_zone_feed(const algo_in_t *in, zone_out_t *out)
{
    (void)in;
    (void)out;
    return false;
}

int8_t algo_speed_feed(const algo_in_t *in)
{
    (void)in;
    return ALGO_SPEED_NONE;
}

bool algo_tap_feed(const algo_in_t *in)
{
    (void)in;
    return false;
}

bool algo_bias_save(bool still)
{
    (void)still;
    return false;
}
