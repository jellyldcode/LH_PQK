/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add PQK-BP frame validation and streaming parser.
 */
#include "pqk_frame.h"
#include <string.h>

/**
 * @brief    Read an unsigned 16 bit little endian field.
 */
uint16_t pqk_get_u16(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

/**
 * @brief    Read an unsigned 32 bit little endian field.
 */
uint32_t pqk_get_u32(const uint8_t *data)
{
    return (uint32_t)pqk_get_u16(data) | ((uint32_t)pqk_get_u16(data + 2) << 16);
}

/**
 * @brief    Read an unsigned 64 bit little endian field.
 */
uint64_t pqk_get_u64(const uint8_t *data)
{
    return (uint64_t)pqk_get_u32(data) | ((uint64_t)pqk_get_u32(data + 4) << 32);
}

/**
 * @brief    Write an unsigned 16 bit little endian field.
 */
void pqk_put_u16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
}

/**
 * @brief    Write an unsigned 32 bit little endian field.
 */
void pqk_put_u32(uint8_t *data, uint32_t value)
{
    pqk_put_u16(data, (uint16_t)value);
    pqk_put_u16(data + 2, (uint16_t)(value >> 16));
}

/**
 * @brief    Write an unsigned 64 bit little endian field.
 */
void pqk_put_u64(uint8_t *data, uint64_t value)
{
    pqk_put_u32(data, (uint32_t)value);
    pqk_put_u32(data + 4, (uint32_t)(value >> 32));
}

/**
 * @brief    Calculate CRC-16/IBM-3740 over the supplied bytes.
 */
uint16_t pqk_frame_crc16(const uint8_t *data, uint16_t length)
{
    uint16_t crc = 0xFFFFU;
    for (uint16_t i = 0U; i < length; i++)
    {
        crc ^= (uint16_t)data[i] << 8;
        for (uint8_t bit = 0U; bit < 8U; bit++)
        {
            crc = (crc & 0x8000U) != 0U ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

/**
 * @brief    Encode one frame using explicit little endian fields.
 *
 * @return   Frame length, or zero for an invalid payload length.
 */
uint16_t pqk_frame_encode(pqk_frame_t *frame, uint8_t type, uint64_t session, uint32_t sequence, uint32_t request, uint16_t command, const uint8_t *payload, uint16_t length)
{
    if (length > PQK_FRAME_MAX_PAYLOAD)
    {
        return 0U;
    }
    memset(frame->bytes, 0, PQK_FRAME_HEADER_SIZE);
    frame->bytes[0] = 0xA5U;
    frame->bytes[1] = 0x5AU;
    frame->bytes[2] = 1U;
    frame->bytes[4] = type;
    pqk_put_u16(frame->bytes + 6, length);
    pqk_put_u64(frame->bytes + 8, session);
    pqk_put_u32(frame->bytes + 16, sequence);
    pqk_put_u32(frame->bytes + 20, request);
    frame->bytes[24] = (uint8_t)(command >> 8);
    frame->bytes[25] = (uint8_t)command;
    if (length != 0U)
    {
        memcpy(frame->bytes + 28, payload, length);
    }
    frame->length = (uint16_t)(30U + length);
    pqk_put_u16(frame->bytes + 28U + length, pqk_frame_crc16(frame->bytes + 2, (uint16_t)(26U + length)));
    return frame->length;
}

static void _frame_count_add(uint32_t *counter, uint32_t count)
{
    *counter = UINT32_MAX - *counter < count ? UINT32_MAX : *counter + count;
}

static void _frame_remove(pqk_frame_decoder_t *decoder, uint16_t count, uint8_t discarded)
{
    if (discarded != 0U)
    {
        _frame_count_add(&decoder->discarded_bytes, count);
    }
    decoder->length -= count;
    memmove(decoder->bytes, decoder->bytes + count, decoder->length);
}

/**
 * @brief    Initialize the bounded incremental frame decoder.
 */
void pqk_frame_decoder_init(pqk_frame_decoder_t *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
}

/**
 * @brief    Expire an idle or overlong candidate while preserving overlapping headers.
 */
void pqk_frame_decoder_expire(pqk_frame_decoder_t *decoder, uint32_t now)
{
    if (decoder->length != 0U && ((uint32_t)(now - decoder->candidate_tick) >= PQK_FRAME_TIMEOUT_MS || (uint32_t)(now - decoder->last_byte_tick) >= PQK_FRAME_IDLE_MS))
    {
        /* Keep overlapping candidates for the next bounded scan. */
        _frame_remove(decoder, 1U, 1U);
        decoder->candidate_tick = now;
        decoder->last_byte_tick = now;
        _frame_count_add(&decoder->timeout_count, 1U);
    }
}

static uint8_t _frame_scan(pqk_frame_decoder_t *decoder, uint32_t now, pqk_frame_callback_t callback, void *context)
{
    uint8_t dispatched = 0U;
    while (decoder->length != 0U)
    {
        if (decoder->bytes[0] != 0xA5U || (decoder->length >= 2U && decoder->bytes[1] != 0x5AU))
        {
            _frame_remove(decoder, 1U, 1U);
            decoder->candidate_tick = now;
            continue;
        }
        if (decoder->length < PQK_FRAME_HEADER_SIZE)
        {
            break;
        }
        uint16_t length = pqk_get_u16(decoder->bytes + 6);
        if (length > PQK_FRAME_MAX_PAYLOAD)
        {
            _frame_count_add(&decoder->length_fail_count, 1U);
            _frame_count_add(&decoder->invalid_count, 1U);
            _frame_remove(decoder, 1U, 1U);
            decoder->candidate_tick = now;
            continue;
        }
        length += 30U;
        if (decoder->length < length)
        {
            break;
        }
        if (pqk_get_u16(decoder->bytes + length - 2U) != pqk_frame_crc16(decoder->bytes + 2, (uint16_t)(length - 4U)))
        {
            _frame_count_add(&decoder->crc_fail_count, 1U);
            _frame_count_add(&decoder->invalid_count, 1U);
            _frame_remove(decoder, 1U, 1U);
            decoder->candidate_tick = now;
            continue;
        }
        if (callback != 0)
        {
            pqk_frame_t frame;
            frame.length = length;
            memcpy(frame.bytes, decoder->bytes, length);
            callback(&frame, context);
        }
        dispatched++;
        _frame_count_add(&decoder->valid_count, 1U);
        _frame_remove(decoder, length, 0U);
        decoder->candidate_tick = now;
    }
    return dispatched;
}

/**
 * @brief    Consume at most the RX budget and dispatch complete CRC checked frames.
 */
uint8_t pqk_frame_decoder_feed(pqk_frame_decoder_t *decoder, const uint8_t *data, uint16_t length, uint32_t now, pqk_frame_callback_t callback, void *context)
{
    uint8_t dispatched;
    pqk_frame_decoder_expire(decoder, now);
    dispatched = _frame_scan(decoder, now, callback, context);
    /* The caller must retain any bytes beyond this per-poll budget. */
    if (length > PQK_FRAME_RX_BUDGET)
    {
        length = PQK_FRAME_RX_BUDGET;
    }
    for (uint16_t i = 0U; i < length; i++)
    {
        if (decoder->length == 0U)
        {
            decoder->candidate_tick = now;
        }
        decoder->last_byte_tick = now;
        decoder->bytes[decoder->length++] = data[i];
        dispatched += _frame_scan(decoder, now, callback, context);
    }
    return dispatched;
}
