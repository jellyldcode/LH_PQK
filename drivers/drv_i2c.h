/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Add cooperative single-register I2C1 transfers.
 */
#ifndef __DRV_I2C_H__
#define __DRV_I2C_H__

#include "pqk_runtime.h"

typedef enum
{
    PQK_IO_PENDING,
    PQK_IO_DONE,
    PQK_IO_ERROR
} pqk_io_result_t;

typedef struct
{
    uint32_t tick;
    uint32_t cause;
    uint16_t raw_status;
    uint8_t bus_phase;
    uint8_t address;
    uint8_t reg;
    uint8_t read;
} pqk_i2c_failure_t;

void pqk_i2c_open(void);
void pqk_i2c_close(void);
void pqk_i2c_start(uint8_t address, uint8_t reg, uint8_t value, uint8_t read);
pqk_io_result_t pqk_i2c_poll(uint8_t *value);
uint32_t pqk_i2c_cause(void);
const pqk_i2c_failure_t *pqk_i2c_failure(void);

#endif
