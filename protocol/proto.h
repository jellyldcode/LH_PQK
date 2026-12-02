/* 协议：链路、握手、心跳、命令应答、六轴订阅与六轴批、产品状态帧。全部在主循环里调用。
   帧字节依据 Code_pqk_new_ui/doc/帧命令表.md，协议版本 0x02；
   链路规则依据 Code_pqk_new_ui/doc/设备上位机功能定义.md 第 1.2 节。 */
#ifndef PROTO_H
#define PROTO_H

#include <stdbool.h>
#include <stdint.h>

/* 阶段，帧命令表 5.1 节 */
#define PROTO_PHASE_STANDBY     0U  /* 在线待机 */
#define PROTO_PHASE_POWER_ON    1U  /* 开机 */
#define PROTO_PHASE_BRUSH       2U  /* 刷牙 */
#define PROTO_PHASE_PAUSE       3U  /* 暂停 */
#define PROTO_PHASE_REBRUSH_ASK 4U  /* 补刷等待。固件不再进入，编号保留 */
#define PROTO_PHASE_REBRUSH     5U  /* 补刷 */
#define PROTO_PHASE_LOW_BATT    6U  /* 低电提示 */
#define PROTO_PHASE_CHARGE      7U  /* 充电 */
#define PROTO_PHASE_UNPLUG      8U  /* 拔出后空载采样，随后关机处理回待机，不开机 */
#define PROTO_PHASE_FACTORY     9U  /* 工厂模式 */
#define PROTO_PHASE_POWER_OFF   10U /* 关机处理 */

/* 标志位 */
#define PROTO_FLAG_PRESSED     0x01U /* 有压力：轻压或重压。反压算无压 */
#define PROTO_FLAG_MOVING      0x02U /* 非静止 */
#define PROTO_FLAG_BRUSHING    0x04U /* 真刷 */
#define PROTO_FLAG_USB_IN      0x08U /* USB 插入 */
#define PROTO_FLAG_CHARGE_DONE 0x10U /* 充电结束信号，PA5 为高。USB 未插入时不用 */
#define PROTO_FLAG_CHARGE_EN   0x20U /* 充电使能 */
#define PROTO_FLAG_PRESS_FRESH 0x40U /* 压感 0xE2 是刚读到的值 */
#define PROTO_FLAG_IMU_VALID   0x80U /* 六轴数据有效 */

/* 报错位 */
#define PROTO_ERR_PRESS_UNCAL  0x0001U /* 压感未标定 */
#define PROTO_ERR_PRESS_NO_ACK 0x0002U /* 压感无应答 */
#define PROTO_ERR_PRESS_STATE  0x0004U /* 压感状态异常 */
#define PROTO_ERR_IMU_INIT     0x0008U /* 六轴初始化失败 */
#define PROTO_ERR_IMU_STALL    0x0010U /* 六轴数据中断 */
#define PROTO_ERR_RTC_BUS      0x0020U /* RTC 通讯失败 */
#define PROTO_ERR_RTC_TIME     0x0040U /* RTC 时间不可信 */
#define PROTO_ERR_NFC          0x0080U /* NFC 异常 */
#define PROTO_ERR_USER_CRC     0x0100U /* 用户区校验错 */

/* 产品状态帧 0x70 的偏移 1～29，内存布局就是线上的字节。
   偏移 0 的帧号、偏移 30 的上行丢弃次数和偏移 31 的状态帧序号由协议在发送时加上 */
#pragma pack(push, 1)
typedef struct
{
    uint8_t phase;           /* 1  阶段 PROTO_PHASE_xxx */
    uint8_t flags;           /* 2  标志 PROTO_FLAG_xxx */
    uint8_t batt_level;      /* 3  电量档位 0x00～0x08，0xFF 不可用 */
    uint16_t batt_mv;        /* 4  电池实时电压，毫伏，0xFFFF 无效 */
    uint16_t batt_idle_mv;   /* 6  电池空载电压，毫伏，0xFFFF 无效 */
    uint32_t batt_idle_time; /* 8  空载电压采样时刻，相对秒，0xFFFFFFFF 无效 */
    uint8_t press_e1[2];     /* 12 压感 0xE1，没读到填 FF FF */
    uint8_t press_e2[2];     /* 14 压感 0xE2，PROTO_FLAG_PRESS_FRESH 为 0 时不用 */
    uint8_t brush_s;         /* 16 真刷累计秒 0～254 */
    uint8_t zone_s[6];       /* 17 分区 1～6 的累计秒 */
    uint8_t zone;            /* 23 当前分区 1～6，0 为无分区 */
    int8_t speed;            /* 24 刷速档 -2～12，0x7F 无档位，0x7E 算法判定暂停 */
    uint8_t track;           /* 25 曲目 0x30～0x3A */
    uint16_t sample_count;   /* 26 已采到的六轴点数，回绕。协议在发送时填写，应用层不用管 */
    uint16_t errors;         /* 28 报错 PROTO_ERR_xxx */
} proto_status_t;
#pragma pack(pop)

/* 产品状态帧的内容，由应用层随时改写。握手应答之后和在线时每 100 ms 各发一帧当前内容。
   初值是各字段「没有数据」时的取值 */
extern proto_status_t proto_status;

void proto_init(void);
void proto_task(void);

/* 主循环每一轮调用：下行有整行时解码并执行一条命令。处理了一行返回 true */
bool proto_poll(void);

void proto_task_100ms(void); /* 在线时推送：已订阅就先发六轴批，再发产品状态 */
void proto_task_1s(void);    /* 链路超时判定 */

/* 握手成功为在线，约 3 秒收不到下行帧为离线。在线期间不进 STOP2 */
bool proto_online(void);

/**
 * @brief    Report whether diagnostic mode owns the device outputs.
 */
bool proto_diagnostic(void);

/**
 * @brief    Report whether a diagnostic RTC write or history adjustment is active.
 */
bool proto_rtc_pending(void);

/**
 * @brief    Report whether a diagnostic raw NFC request owns the tag transaction.
 */
bool proto_nfc_pending(void);

/**
 * @brief    Queue a confirmed interval on the current session's true-brushing timeline.
 */
void proto_zone_record(uint8_t start, uint8_t length, uint8_t zone);

/**
 * @brief    Clear pending zone records at a session or mode boundary.
 */
void proto_zone_reset(void);

#endif /* PROTO_H */
