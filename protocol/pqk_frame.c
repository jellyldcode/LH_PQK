/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add PQK-BP frame validation and streaming parser.
 */
#include "pqk_frame.h"

#define PQK_FRAME_MAGIC_0 0xA5U
#define PQK_FRAME_MAGIC_1 0x5AU

static uint16_t _read_u16(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static void _discard_prefix(pqk_frame_decoder_t *decoder, uint16_t count)
{
    if (count >= decoder->length)
    {
        decoder->discarded_bytes += decoder->length;
        decoder->length = 0U;
        return;
    }
    decoder->discarded_bytes += count;
    decoder->length -= count;
    for (uint16_t i = 0U; i < decoder->length; i++)
    {
        decoder->bytes[i] = decoder->bytes[i + count];
    }
}

static uint8_t _has_magic(const uint8_t *data, uint16_t length, uint16_t *offset)
{
    for (uint16_t i = 0U; i + 1U < length; i++)
    {
        if (data[i] == PQK_FRAME_MAGIC_0 && data[i + 1U] == PQK_FRAME_MAGIC_1)
        {
            *offset = i;
            return 1U;
        }
    }
    return 0U;
}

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

void pqk_frame_decoder_init(pqk_frame_decoder_t *decoder)
{
    decoder->length = 0U;
    decoder->candidate_tick = 0U;
    decoder->valid_count = 0U;
    decoder->invalid_count = 0U;
    decoder->timeout_count = 0U;
    decoder->discarded_bytes = 0U;
}

void pqk_frame_decoder_expire(pqk_frame_decoder_t *decoder, uint32_t now)
{
    if (decoder->length != 0U && (uint32_t)(now - decoder->candidate_tick) >= PQK_FRAME_TIMEOUT_MS)
    {
        decoder->discarded_bytes += decoder->length;
        decoder->length = 0U;
        decoder->timeout_count++;
    }
}

uint8_t pqk_frame_decoder_feed(pqk_frame_decoder_t *decoder,
                               const uint8_t *data,
                               uint16_t length,
                               uint32_t now,
                               pqk_frame_callback_t callback,
                               void *context)
{
    uint8_t dispatched = 0U;
    uint16_t consumed = 0U;
    uint16_t budget = length > PQK_FRAME_RX_BUDGET ? PQK_FRAME_RX_BUDGET : length;

    pqk_frame_decoder_expire(decoder, now);
    while (consumed < budget)
    {
        if (decoder->length >= PQK_FRAME_MAX_SIZE)
        {
            _discard_prefix(decoder, 1U);
            decoder->invalid_count++;
        }
        if (decoder->length == 0U)
        {
            decoder->candidate_tick = now;
        }
        decoder->bytes[decoder->length++] = data[consumed++];

        for (;;)
        {
            uint16_t offset;
            if (_has_magic(decoder->bytes, decoder->length, &offset) == 0U)
            {
                uint8_t keep = decoder->length != 0U && decoder->bytes[decoder->length - 1U] == PQK_FRAME_MAGIC_0;
                _discard_prefix(decoder, (uint16_t)(decoder->length - keep));
                break;
            }
            if (offset != 0U)
            {
                _discard_prefix(decoder, offset);
                decoder->candidate_tick = now;
            }
            if (decoder->length < PQK_FRAME_HEADER_SIZE)
            {
                break;
            }
            uint16_t payload_length = _read_u16(&decoder->bytes[6]);
            if (payload_length > PQK_FRAME_MAX_PAYLOAD)
            {
                _discard_prefix(decoder, 1U);
                decoder->invalid_count++;
                decoder->candidate_tick = now;
                continue;
            }
            uint16_t frame_length = (uint16_t)(PQK_FRAME_HEADER_SIZE + payload_length + 2U);
            if (decoder->length < frame_length)
            {
                break;
            }
            uint16_t expected = _read_u16(&decoder->bytes[frame_length - 2U]);
            uint16_t actual = pqk_frame_crc16(&decoder->bytes[2], (uint16_t)(frame_length - 4U));
            if (expected != actual)
            {
                _discard_prefix(decoder, 1U);
                decoder->invalid_count++;
                decoder->candidate_tick = now;
                continue;
            }
            if (callback != 0)
            {
                pqk_frame_t frame;
                frame.length = frame_length;
                for (uint16_t i = 0U; i < frame_length; i++)
                {
                    frame.bytes[i] = decoder->bytes[i];
                }
                callback(&frame, context);
                dispatched++;
            }
            decoder->valid_count++;
            _discard_prefix(decoder, frame_length);
            decoder->candidate_tick = now;
        }
    }
    return dispatched;
}
