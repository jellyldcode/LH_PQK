/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add the binary RTT channel adapter.
 */
#ifndef __DRV_RTT_H__
#define __DRV_RTT_H__

#include "pqk_frame.h"

void drv_rtt_init(void);
void drv_rtt_reset_rx(void);
const pqk_frame_decoder_t *drv_rtt_decoder(void);
uint8_t drv_rtt_submit(const uint8_t *frame, uint16_t length, uint16_t reserve);
void drv_rtt_poll(uint32_t now, pqk_frame_callback_t callback, void *context);
uint8_t drv_rtt_write_frame(const uint8_t *frame, uint16_t length);
uint32_t drv_rtt_rx_dropped(void);
uint32_t drv_rtt_tx_dropped(void);

#endif
