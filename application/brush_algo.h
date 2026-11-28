/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-11-27                  Take phase and pressure from the caller and queue zone records locally.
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

/* 应用层每轮给出的调度输入。算法层不读阶段、不读压感 */
typedef struct
{
    uint32_t now;
    bool active;      /* 开机、刷牙、暂停、补刷等待、补刷之一，且不在诊断 */
    bool counting;    /* 不是暂停和补刷等待，可以累计真刷并调用分区、刷速 */
    bool diagnostic;  /* 诊断模式，清掉未结束的会话 */
    bool pressure_ok; /* 压感读数新鲜且状态正常，可以调用分区和刷速 */
    bool pressed;     /* 有压力。压感异常时由调用方按「有」给出 */
} brush_algo_input_t;

/* 真刷时间轴上的一段分区记录，对应 0x71 的三个字段 */
typedef struct
{
    uint8_t start;
    uint8_t length;
    uint8_t zone;
} brush_zone_record_t;

/**
 * @brief    Process up to eight new samples for the current input.
 *
 * @return   True if samples were consumed.
 */
bool brush_algo_task(const brush_algo_input_t *in);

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

/**
 * @brief    Pop the oldest queued zone record.
 */
bool brush_algo_zone_take(brush_zone_record_t *record);

/**
 * @brief    Return and clear the number of records dropped on a full queue.
 */
uint8_t brush_algo_zone_drops(void);

/**
 * @brief    Clear queued zone records and the drop count at a link or mode boundary.
 */
void brush_algo_zone_clear(void);

#endif
