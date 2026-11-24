/* 按键：1 ms 采样，新电平连续 20 ms 不变才接受。按下时刻从接受该次按下起算。
   判定规则见 doc/PQK功能交互逻辑V4（1026）.md 第 2 节。 */
#ifndef KEY_H
#define KEY_H

#include <stdbool.h>
#include <stdint.h>

/* 事件位，可以同时置位 */
#define KEY_EVT_SHORT   0x01U /* 按下不满 3 秒后松开 */
#define KEY_EVT_LONG_3S 0x02U /* 按住满 3 秒 */
#define KEY_EVT_LONG_5S 0x04U /* 按住满 5 秒 */

void key_tick_1ms(void);       /* SysTick 中断里每 1 ms 调用一次 */
uint8_t key_take_events(void); /* 主循环取走上次调用以来的事件 */
bool key_is_down(void);       /* Debounced key level. */
bool key_busy(void);          /* 按着或正在消抖。为 true 时不进 STOP2 */

#endif /* KEY_H */
