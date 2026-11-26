/* I2C 事务：器件地址、写若干字节、读若干字节到指定地址、完成回调。每条总线同一时刻只有一个事务。
   起始、器件地址、寄存器号和写数据走事件中断，读 1 字节走事件中断，读 2 字节以上走 DMA。
   依据 doc/设备固件框架规划.md 第 3.1 节。不链接 HAL 的 I2C 传输函数。 */
#ifndef DRV_I2C_H
#define DRV_I2C_H

#include <stdbool.h>
#include <stdint.h>

#define DRV_I2C_BUS1 0U /* I2C1 on PC0/PC1 connects LSM6DSOE and PCF8563. */
#define DRV_I2C_BUS2 1U /* I2C2，PD6/PD7：M68、GT6699 */

/* 事务状态 */
#define DRV_I2C_IDLE 0U
#define DRV_I2C_BUSY 1U /* 挂起或进行中 */
#define DRV_I2C_OK   2U
#define DRV_I2C_FAIL 3U

/* 一个事务。从 drv_i2c_start() 返回 true 起，到状态离开 DRV_I2C_BUSY 为止，
   这个结构和它指向的缓冲都归驱动使用，调用方不能改。
   主循环发起的事务查 state；中断里要接着发下一个事务的用 done */
typedef struct
{
    uint8_t addr;           /* 7 位器件地址 */
    uint8_t wlen;           /* 先写的字节数 */
    uint8_t rlen;           /* 再读的字节数。两个长度不同时为 0 */
    volatile uint8_t state; /* DRV_I2C_xxx，由驱动改写 */
    const uint8_t *w;       /* 写的内容 */
    uint8_t *r;             /* 读到哪里 */
    void (*done)(bool ok);  /* 完成回调，可以为空。成功在中断里调用；失败在 10 ms 任务里、关着中断调用 */
} drv_i2c_xfer_t;

/* 打开：时钟、引脚、中断、DMA 通道。总线上若有从机拉着 SDA，先送时钟放开。
   I2C2 的上拉随 NFC/压感电源组供电，电源组就绪之后才能打开 */
void drv_i2c_open(uint8_t bus);

/* 关闭：引脚回到 doc/硬件网络描述.md 4.3 节的状态，I2C 时钟关闭。调用前总线上不能有事务 */
void drv_i2c_close(uint8_t bus);

/**
 * @brief    Report whether queued transfers and the stop condition have completed.
 */
bool drv_i2c_idle(uint8_t bus);

/* 开始一个事务。总线空闲就立即开始。总线正忙时：pend 为 true 就挂起，当前事务完成的中断里接着发；
   pend 为 false 或已经有一个挂起的，返回 false，这个事务没有被接受。
   挂起只有一个位置，留给六轴；主循环发起的事务用 false，下一轮再试 */
bool drv_i2c_start(uint8_t bus, drv_i2c_xfer_t *x, bool pend);

/* 每 10 ms 调用：事务出了错（无应答、总线错误），或者超过 20 ms 没有完成，
   就复位这条总线，该事务按失败完成。失败因此最晚在出错后 10 ms 报出来 */
void drv_i2c_task_10ms(void);

void drv_i2c_ev_isr(uint8_t bus);  /* I2Cx_EV 中断入口 */
void drv_i2c_er_isr(uint8_t bus);  /* I2Cx_ER 中断入口 */
void drv_i2c_dma_isr(uint8_t bus); /* 这条总线接收用的 DMA 通道中断入口 */

#endif /* DRV_I2C_H */
