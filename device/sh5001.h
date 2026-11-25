/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  Add the SH5001 device interface.
 */
#ifndef __SH5001_H__
#define __SH5001_H__

#include <stdbool.h>
#include <stdint.h>

#define SH5001_BATCH_SAMPLES 4U
#define SH5001_SAMPLE_BYTES  12U

#define SH5001_BUSY 0U
#define SH5001_OK   1U
#define SH5001_FAIL 2U

#define SH5001_SAMPLE    0U
#define SH5001_NOT_READY 1U
#define SH5001_BUS_FAIL  2U

void sh5001_identify_start(void);
void sh5001_init_start(void);
void sh5001_off_start(void);
uint8_t sh5001_table_poll(void);
uint8_t sh5001_revision(void);
uint16_t sh5001_period_us(void);
/* Completion runs in interrupt context or with interrupts disabled. */
typedef void (*sh5001_read_done_t)(uint8_t result, uint8_t samples, bool more);
bool sh5001_read(uint8_t *dst, sh5001_read_done_t done);
void sh5001_drdy_enable(bool on);
bool sh5001_drdy_high(void);

#endif /* __SH5001_H__ */
