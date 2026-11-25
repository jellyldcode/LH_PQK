/* LSM6DSOE 六轴：初始化表、关断表、一次采样的读取、INT1 数据就绪。
   I2C1，地址 0x6A。配置依据 doc/LSM6DSOE与SH5001对比及配置要求.md 第 8 节。 */
#ifndef LSM6DSOE_H
#define LSM6DSOE_H

#include <stdbool.h>
#include <stdint.h>

#define LSM6DSOE_REVISION  3U    /* 握手里的六轴修订 */
#define LSM6DSOE_PERIOD_US 9615U /* 104 Hz 的采样周期，微秒 */

/* 表的执行结果 */
#define LSM6DSOE_BUSY 0U
#define LSM6DSOE_OK   1U
#define LSM6DSOE_FAIL 2U /* 总线失败、器件 ID 不符、软复位位不回 0、读回不符 */

/* 一次读取的结果 */
#define LSM6DSOE_SAMPLE    0U /* 12 字节已经在目的地址里，顺序 AX、AY、AZ、GX、GY、GZ */
#define LSM6DSOE_NOT_READY 1U /* 状态里加速度、角速度没有同时就绪，没有读数据 */
#define LSM6DSOE_BUS_FAIL  2U

/* 开始只读取 WHO_AM_I，用于初始化失败后的恢复探测 */
void lsm6dsoe_identify_start(void);

/* 开始执行初始化表：识别、软复位、写配置、读回、等 70 ms。
   表走完后器件在 104 Hz 高性能下出数，INT1 输出数据就绪。此后前 3 对样本要由调用方丢弃 */
void lsm6dsoe_init_start(void);

/* 开始执行关断表：识别、关两路中断、清两个 ODR、读回。上电后最早 10 ms 才能访问器件 */
void lsm6dsoe_off_start(void);

/* 主循环每一轮调用，推进上面开始的那张表。返回 LSM6DSOE_BUSY、LSM6DSOE_OK 或 LSM6DSOE_FAIL */
uint8_t lsm6dsoe_table_poll(void);

/* 读一对样本：先读状态，两位都就绪再把 12 字节读到 dst，前后 6 字节对调后调用 done。
   在中断里调用，或者关着中断调用。上一次读取还没有结束时返回 false，什么都不做。
   done 在中断里调用；总线失败那一次在 10 ms 任务里、关着中断调用 */
bool lsm6dsoe_read(uint8_t *dst, void (*done)(uint8_t result));

void lsm6dsoe_drdy_enable(bool on); /* 打开或关闭 INT1 的上升沿中断 */
bool lsm6dsoe_drdy_high(void);      /* INT1 当前为高：有一对样本还没有读走 */

#endif /* LSM6DSOE_H */
