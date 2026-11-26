/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-26                  Add LSM6DSOE FIFO support.
 */
#ifndef __LSM6DSOE_H__
#define __LSM6DSOE_H__

#include <stdbool.h>
#include <stdint.h>

#define LSM6DSOE_BATCH_SAMPLES 4U
#define LSM6DSOE_SAMPLE_BYTES  12U

#define LSM6DSOE_BUSY 0U
#define LSM6DSOE_OK   1U
#define LSM6DSOE_FAIL 2U

#define LSM6DSOE_SAMPLE    0U
#define LSM6DSOE_NOT_READY 1U
#define LSM6DSOE_BUS_FAIL  2U

void lsm6dsoe_identify_start(void);
void lsm6dsoe_init_start(void);
void lsm6dsoe_off_start(void);
uint8_t lsm6dsoe_table_poll(void);
uint8_t lsm6dsoe_revision(void);
uint16_t lsm6dsoe_period_us(void);
typedef void (*lsm6dsoe_read_done_t)(uint8_t result, uint8_t samples, bool more);
bool lsm6dsoe_read(uint8_t *dst, lsm6dsoe_read_done_t done);
void lsm6dsoe_drdy_enable(bool on);
bool lsm6dsoe_drdy_high(void);

#endif /* __LSM6DSOE_H__ */
