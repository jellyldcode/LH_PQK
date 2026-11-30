/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-29                  Shared sample type for algorithm and IMU.
 */
#ifndef ALGO_TYPES_H
#define ALGO_TYPES_H

#include <stdint.h>

/* 一个点，12 字节，原始计数。量程 ±8 g、±1000 °/s */
typedef struct
{
    int16_t ax, ay, az;
    int16_t gx, gy, gz;
} imu_sample_t;

#endif /* ALGO_TYPES_H */
