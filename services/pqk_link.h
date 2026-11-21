/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add the bounded S2 communication service.
 */
#ifndef __PQK_LINK_H__
#define __PQK_LINK_H__

#include "pqk_frame.h"
#include "pqk_defs.h"

#ifndef PQK_S2_ATTACH_ENABLE
#define PQK_S2_ATTACH_ENABLE 0
#endif

typedef struct
{
    uint8_t status[56];
    uint8_t clock[40];
    uint8_t devices[36];
    uint8_t errors[7][28];
    uint8_t i2c_diagnostics[68];
    uint8_t control_allowed;
    uint8_t maintenance_busy;
} pqk_link_observation_t;

typedef uint8_t (*pqk_link_write_t)(const uint8_t *frame, uint16_t length, uint16_t reserve);

void pqk_link_init(void);
void pqk_link_observe(const pqk_link_observation_t *observation);
void pqk_link_tick(uint32_t now);
void pqk_link_receive(const pqk_frame_t *frame, void *context);
void pqk_link_poll(pqk_link_write_t write);
uint32_t pqk_link_blockers(void);
void pqk_link_prepare_stop(uint16_t reason, pqk_link_write_t write);
void pqk_link_wake(uint8_t interactive);
uint8_t pqk_link_take_rx_reset(void);
void pqk_link_rx_stats(const pqk_frame_decoder_t *decoder);
void pqk_link_sequence_stats(uint32_t *duplicates, uint32_t *gaps, uint32_t *reordered);
#ifdef PQK_TEST
void pqk_link_test_stall(uint8_t entering, uint8_t cleanup);
uint32_t pqk_link_test_size(void);
#endif

#endif
