/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-02                  The capability container in block 0 is checked and written when missing.
 */
#ifndef __GT6699_H__
#define __GT6699_H__

#include <stdbool.h>
#include <stdint.h>

#define GT6699_BLOCK_SIZE 16U

/**
 * @brief    Advance block I2C operations and RF field debounce.
 */
void gt6699_task(void);

/**
 * @brief    Enable or disable the diagnostic readiness probe.
 */
void gt6699_probe(bool on);

/**
 * @brief    Report whether the latest block exchange succeeded.
 */
bool gt6699_ready(void);

/**
 * @brief    Report whether the latest block exchange failed.
 */
bool gt6699_failed(void);

/**
 * @brief    Report the debounced RF field detection level.
 */
bool gt6699_field(void);

/**
 * @brief    Queue a block read if write_data is NULL, or copy and queue a block write.
 */
bool gt6699_block_start(uint8_t block, const uint8_t *write_data);

/**
 * @brief    Queue a read of block 0, followed by a write of it if the capability container is not there.
 *           gt6699_block_result() gives the outcome.
 */
bool gt6699_cc_start(void);

/**
 * @brief    Return 0 while pending, 1 on success, or 2 on failure.
 */
uint8_t gt6699_block_result(uint8_t data[GT6699_BLOCK_SIZE]);

/**
 * @brief    Discard the response and let any started write finish.
 */
void gt6699_block_cancel(void);

#endif
