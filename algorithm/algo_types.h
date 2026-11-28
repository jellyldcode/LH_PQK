/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-28                  The first version.
 */
/* 算法与固件、上位机共用的数据类型。本目录只依赖标准头，上位机 libs/algo_mirror 只读引用 */
#ifndef __ALGO_TYPES_H__
#define __ALGO_TYPES_H__

#include <stdbool.h>
#include <stdint.h>

/* 一个点，12 字节，原始计数。量程 ±8 g、±1000 °/s */
typedef struct
{
    int16_t ax, ay, az;
    int16_t gx, gy, gz;
} imu_sample_t;

#endif
