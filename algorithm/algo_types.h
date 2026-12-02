/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-29                  Shared sample type for algorithm and IMU.
 */
#ifndef ALGO_TYPES_H
#define ALGO_TYPES_H

#include <stdint.h>

/* 一个点，12 字节，原始计数。量程 ±8 g、±1000 °/s。
   轴是机体轴：X 指向刷头，Z 是刷毛朝向，Y 按右手系，也就是刷毛朝上、从刷尾朝刷头看时 Y 指向左。
   芯片轴在 device/lsm6dsoe.c 出口已经换成机体轴，算法和上位机拿到的都是这一套 */
typedef struct
{
    int16_t ax, ay, az;
    int16_t gx, gy, gz;
} imu_sample_t;

#endif /* ALGO_TYPES_H */
