/* 六轴服务：关断、初始化中、采样、失败四个状态，六轴环，采样计数。
   依据 doc/设备固件框架规划.md 第 4.1、6.1、7.4 节。 */
#ifndef IMU_H
#define IMU_H

#include <stdbool.h>
#include <stdint.h>

/* 一个点，12 字节，原始计数。量程 ±8 g、±1000 °/s */
typedef struct
{
    int16_t ax, ay, az;
    int16_t gx, gy, gz;
} imu_sample_t;

/* 环的长度，必须是 2 的幂且不超过 256。128 点约可缓存 1 秒 */
#define IMU_RING_LEN 128U

/* 使用者，各占一位。有任一位就保持采样，全清才关断 */
#define IMU_USER_PRODUCT   0x01U /* 产品阶段 */
#define IMU_USER_SUBSCRIBE 0x02U /* 上位机订阅 */
#define IMU_USER_DIAG      0x04U /* 诊断模式 */

/* 调用前 I2C1 要已经打开。上电后先识别器件并写一次关断表，然后停在关断 */
void imu_init(void);

/* 要或者不要六轴。只登记，状态由 imu_task() 推进 */
void imu_request(uint8_t user, bool on);

#define IMU_HOLD_STORAGE 0x01U
#define IMU_HOLD_PRODUCT 0x02U

/**
 * @brief    Hold sampling off for a consumer without changing the sampling requests.
 */
void imu_suspend_sampling(uint8_t owner, bool suspend);

void imu_task(void);      /* 主循环每一轮调用 */
void imu_task_10ms(void); /* 数据就绪停在高电平时补读，判定数据中断 */
void imu_drdy_isr(void);  /* 数据就绪上升沿的中断入口 */

bool imu_is_off(void);  /* 器件已经关断，I2C1 上没有六轴的事务。进 STOP2 之前必须为 true */
bool imu_valid(void);   /* 正在采样：前 3 对样本已经丢完，并且数据没有中断 */
bool imu_failed(void);  /* 最近一次初始化失败，或停止采样时关断表连续 3 次失败。失败后每 100 ms 探测 芯片 ID，成功后恢复流程 */
bool imu_stalled(void); /* 采样期间超过 100 ms 没有新的点 */

uint8_t imu_revision(void);   /* 握手里的六轴修订，没有识别到器件时为 0 */
uint16_t imu_period_us(void); /* 采样周期，没有识别到器件时为 0 */

/* 采样计数：已经入环的点数，回绕。低位就是环的写入位置 */
uint16_t imu_count(void);

/* 读者取自己还没读过的点。*rd 是读者记的「已读到的采样计数」，开始读之前先置成 imu_count()。
   最多取 max 点，环绕时分两段返回指针，不拷贝；返回取到的点数，*rd 前移这么多。
   读者落后太多时，*rd 先被拉到环里最旧的一点。
   指针指向的内容在下一个点入环之前有效，调用之后要随即用完 */
uint16_t imu_ring_read(uint16_t *rd, uint16_t max,
                       const imu_sample_t **seg1, uint16_t *n1,
                       const imu_sample_t **seg2, uint16_t *n2);

/* 回看最近 n 点。环绕时分两段返回，返回实际可用的点数。本次开始采样之前的点不算 */
uint16_t imu_ring_peek(uint16_t n,
                       const imu_sample_t **seg1, uint16_t *n1,
                       const imu_sample_t **seg2, uint16_t *n2);

#endif /* IMU_H */
