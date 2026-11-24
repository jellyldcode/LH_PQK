/* RTT：与 SEGGER RTT 控制块兼容的最小实现。一上一下两个环，只有不阻塞一种模式，一次写一整行。
   依据 doc/设备固件框架规划.md 第 5 节。行函数只在主循环里调用，中断不读写 RTT。 */
#ifndef DRV_RTT_H
#define DRV_RTT_H

#include <stdbool.h>
#include <stdint.h>

/* 控制块的固定地址。上位机直接指定这个地址，不用扫描 RAM */
#define DRV_RTT_CB_ADDR 0x20000000

void drv_rtt_init(void);

/* 开始一行。chars 是这一行的字符数，不含换行。上行环放不下整行时返回 false，这一行不要再写 */
bool drv_rtt_line_begin(uint16_t chars);

/* 写字节：编码成大写十六进制写进上行环。提交之前探针看不到 */
void drv_rtt_line_write(const void *data, uint16_t len);

/* 提交一行：写入换行符，把写位置一次写回控制块 */
void drv_rtt_line_commit(void);

/* 取一行：下行环里有整行时取走并解码到 buf，返回字节数。没有整行，或这一行格式不对，返回 0。
   格式不对指字符数是奇数、出现大写十六进制之外的字符、解码后超过 size 字节。'\r' 忽略 */
uint8_t drv_rtt_line_take(uint8_t *buf, uint8_t size);

#endif /* DRV_RTT_H */
