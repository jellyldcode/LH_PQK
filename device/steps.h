/* 步骤表：成串的寄存器操作，中间夹着等待，写成只读的表，由这里在主循环里逐步推进。
   寄存器地址和值都是 1 字节。依据 doc/设备固件框架规划.md 第 3.2 节。 */
#ifndef STEPS_H
#define STEPS_H

#include <stdint.h>
#include "drv_i2c.h"

/* 一步。三种用法：
   直接写：keep 为 0、verify 为 0，把 value 写进寄存器；
   合并写：keep 不为 0、verify 为 0，先读出，保留 keep 里的位，再或上 value 写回；
   校验：  verify 不为 0，只读不写，读出值与 keep 相与后必须等于 value，不等则整张表失败 */
typedef struct
{
    uint8_t reg;     /* 寄存器地址 */
    uint8_t keep;    /* 保留掩码 */
    uint8_t value;   /* 写入值，校验时是期望值 */
    uint8_t verify;  /* 不为 0 时这一步是校验 */
    uint8_t wait_ms; /* 这一步完成之后至少等这么久，再做下一步 */
} step_t;

#define STEPS_BUSY 0U
#define STEPS_OK   1U
#define STEPS_FAIL 2U /* 总线失败或校验不符 */

/* 一张表执行到哪里了。每个使用者自备一个，成员由执行器使用 */
typedef struct
{
    drv_i2c_xfer_t x;
    const step_t *tab;
    uint32_t t0; /* 等待开始的时刻 */
    uint8_t n;
    uint8_t i; /* 当前是第几步 */
    uint8_t bus;
    uint8_t phase;
    uint8_t buf[2]; /* 寄存器地址、要写的值 */
    uint8_t rd;     /* 读出的值 */
} steps_t;

/* 从头开始执行一张表。上一张表还是 STEPS_BUSY 时不能调用 */
void steps_start(steps_t *s, uint8_t bus, uint8_t addr, const step_t *tab, uint8_t n);

/* 主循环每一轮调用，能推进多少推进多少，不等待。结果出来之后重复调用，返回值不变 */
uint8_t steps_poll(steps_t *s);

#endif /* STEPS_H */
