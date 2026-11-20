/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add PQK-BP frame validation and streaming parser.
 */
#ifndef __PQK_FRAME_H__
#define __PQK_FRAME_H__

#include <stdint.h>

#define PQK_FRAME_HEADER_SIZE 28U
#define PQK_FRAME_MAX_PAYLOAD 256U
#define PQK_FRAME_MAX_SIZE    (PQK_FRAME_HEADER_SIZE + PQK_FRAME_MAX_PAYLOAD + 2U)
#define PQK_FRAME_RX_BUDGET   128U
#define PQK_FRAME_IDLE_MS     200U
#define PQK_FRAME_TIMEOUT_MS  1000U

typedef struct
{
    uint8_t bytes[PQK_FRAME_MAX_SIZE];
    uint16_t length;
} pqk_frame_t;

typedef void (*pqk_frame_callback_t)(const pqk_frame_t *frame, void *context);

typedef struct
{
    uint8_t bytes[PQK_FRAME_MAX_SIZE];
    uint16_t length;
    uint32_t candidate_tick;
    uint32_t last_byte_tick;
    uint32_t crc_fail_count;
    uint32_t length_fail_count;
    uint32_t valid_count;
    uint32_t invalid_count;
    uint32_t timeout_count;
    uint32_t discarded_bytes;
} pqk_frame_decoder_t;

uint16_t pqk_get_u16(const uint8_t *data);
uint32_t pqk_get_u32(const uint8_t *data);
uint64_t pqk_get_u64(const uint8_t *data);
void pqk_put_u16(uint8_t *data, uint16_t value);
void pqk_put_u32(uint8_t *data, uint32_t value);
void pqk_put_u64(uint8_t *data, uint64_t value);
uint16_t pqk_frame_encode(pqk_frame_t *frame, uint8_t type, uint64_t session, uint32_t sequence, uint32_t request, uint16_t command, const uint8_t *payload, uint16_t length);
uint16_t pqk_frame_crc16(const uint8_t *data, uint16_t length);
void pqk_frame_decoder_init(pqk_frame_decoder_t *decoder);
uint8_t pqk_frame_decoder_feed(pqk_frame_decoder_t *decoder,
                               const uint8_t *data,
                               uint16_t length,
                               uint32_t now,
                               pqk_frame_callback_t callback,
                               void *context);
void pqk_frame_decoder_expire(pqk_frame_decoder_t *decoder, uint32_t now);

#endif
