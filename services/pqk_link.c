/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Implement bounded PQK-BP S2 services.
 */
#include "pqk_link.h"
#include "pqk_operation.h"
#include "pqk_error_events.h"
#include "pqk_s3.h"
#include "pqk_inputs.h"
#include "drv_led.h"
#include "drv_voice.h"
#include "voice_commands.h"
#include "pqk_output_power.h"
#include <string.h>

#ifndef PQK_S3_ENABLE
#define PQK_S3_ENABLE 1
#endif

#define LINK_INBOX_COUNT 5U
#define LINK_EVENT_COUNT 4U

typedef struct
{
    pqk_frame_t request;
    pqk_frame_t response;
    uint32_t pending_tick;
    uint8_t valid;
    uint8_t pending;
    uint8_t bounded;
} pqk_request_cache_t;

typedef struct
{
    uint16_t command;
    uint8_t length;
    uint8_t bytes[28];
    uint32_t tick;
    uint8_t bounded;
} pqk_link_event_t;

typedef struct
{
    uint64_t boot_tag;
    uint64_t session;
    uint32_t serial;
    uint32_t now;
    uint32_t ping_tick;
    uint32_t wake_epoch;
    uint32_t sequence;
    uint32_t rx_sequence;
    uint32_t rx_duplicates;
    uint32_t rx_gaps;
    uint32_t rx_reordered;
    uint8_t rx_sequence_seen;
    uint32_t closing_tick;
    uint32_t hold_tick;
    uint32_t hold_ms;
    uint32_t diagnostic;
    uint32_t diagnostic_serial;
    uint32_t diagnostic_tick;
    uint32_t diagnostic_ms;
    uint8_t diagnostic_mode;
    uint8_t physical_timeout_reported;
    uint32_t revoke;
    uint32_t cleanup_tick;
    uint32_t attach_tick;
    uint32_t attach_generation;
    uint32_t stream;
    uint32_t stream_serial;
    uint32_t stream_tick;
    uint32_t stream_ttl;
    uint32_t sample_tick;
    uint16_t period;
    uint8_t stream_status[24];
    uint8_t telemetry[52];
    uint8_t telemetry_pending;
    uint32_t state_signature;
    uint8_t signature_valid;
    uint32_t event_serial;
    pqk_link_event_t events[LINK_EVENT_COUNT];
    uint8_t event_count;
    uint32_t error_mask;
    uint32_t error_window;
    uint16_t error_rate;
    uint16_t error_sent;
    uint8_t cleanup_error[28];
    uint32_t stats[25];
    pqk_link_observation_t observation;
    pqk_request_cache_t hello;
    pqk_request_cache_t ordinary;
    pqk_request_cache_t urgent;
    pqk_frame_t rejection;
    uint8_t rejection_pending;
    pqk_frame_t inbox[LINK_INBOX_COUNT];
    uint8_t inbox_count;
    uint8_t state;
    uint8_t diagnostic_state;
    uint8_t degraded;
    uint8_t attach_active;
    uint8_t rx_reset;
    uint8_t tx_attempted;
    uint8_t stop_batch;
    uint8_t stall_enter;
    uint8_t stall_cleanup;
} pqk_link_t;

static pqk_link_t link;

static uint8_t _link_s3_complete(pqk_operation_t *op);

static void _link_stat_add(uint32_t index, uint32_t count)
{
    link.stats[index] = UINT32_MAX - link.stats[index] < count ? UINT32_MAX : link.stats[index] + count;
}

static uint32_t _link_remaining(uint32_t start, uint32_t duration)
{
    uint32_t elapsed = link.now - start;
    return elapsed < duration ? duration - elapsed : 0U;
}

static uint16_t _link_command(const pqk_frame_t *frame)
{
    return ((uint16_t)frame->bytes[24] << 8) | frame->bytes[25];
}

static uint32_t _link_request_id(const pqk_frame_t *frame)
{
    return pqk_get_u32(frame->bytes + 20);
}

static uint8_t _link_same(const pqk_frame_t *a, const pqk_frame_t *b)
{
    return a->length == b->length && a->bytes[5] == b->bytes[5] && a->bytes[24] == b->bytes[24] && a->bytes[25] == b->bytes[25] && memcmp(a->bytes + 28, b->bytes + 28, a->length - 30U) == 0;
}

static void _link_response(pqk_frame_t *out, const pqk_frame_t *request, const uint8_t *payload, uint16_t length)
{
    pqk_frame_encode(out, 2U, pqk_get_u64(request->bytes + 8), 0U, _link_request_id(request), _link_command(request), payload, length);
    out->bytes[5] = request->bytes[5] & 1U;
}

static void _link_reject(const pqk_frame_t *request, uint16_t error, uint32_t detail)
{
    uint8_t payload[20] = { 2U, 0U };
    if (link.rejection_pending != 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RESPONSE_OVERRUN / 4U, 1U);
        return;
    }
    pqk_put_u16(payload + 2, error);
    pqk_put_u32(payload + 8, detail);
    uint16_t length = 12U;
    if (_link_command(request) == PQK_CMD_HELLO)
    {
        memcpy(payload + 12, request->bytes + 28, 8U);
        length = 20U;
    }
    _link_response(&link.rejection, request, payload, length);
    link.rejection_pending = 1U;
}

static void _link_event(uint16_t command, const uint8_t *body, uint8_t length, uint8_t bounded)
{
    link.event_serial++;
    if (link.state == PQK_LINK_STATE_CLOSED || link.event_count >= LINK_EVENT_COUNT)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_EVENT_DROP / 4U, 1U);
        return;
    }
    pqk_link_event_t *event = &link.events[link.event_count++];
    event->command = command;
    event->length = length;
    event->bounded = bounded;
    event->tick = link.now;
    memcpy(event->bytes, body, length);
    pqk_put_u32(event->bytes, link.event_serial);
    pqk_put_u32(event->bytes + 4, link.now);
}

static void _link_op_finish(pqk_operation_t *op, uint8_t state, uint16_t error, uint32_t detail)
{
    if (op->record[10] >= 2U)
    {
        return;
    }
    if (op->record[8] == 0x13U && op->service_token != 0U)
    {
        drv_voice_release(op->service_token);
    }
    pqk_operation_finish(op, state, error, detail, link.now);
    uint8_t body[28] = { 0 };
    pqk_put_u64(body + 8, op->owner);
    memcpy(body + 16, op->record, 4U);
    body[20] = state;
    pqk_put_u16(body + 22, error);
    pqk_put_u32(body + 24, detail);
    _link_event(0x0380U, body, sizeof(body), state >= 4U);
}

static void _link_stream_stop(uint8_t state, uint8_t reason)
{
    if (link.stream != 0U && link.stream_status[0] == 0U)
    {
        link.stream_status[0] = state;
        link.stream_status[1] = reason;
    }
    if (link.telemetry_pending != 0U)
    {
        pqk_put_u32(link.stream_status + 12, pqk_get_u32(link.stream_status + 12) + 1U);
        _link_stat_add(PQK_OFF_STATS_RESPONSE_TELEMETRY_DROP / 4U, 1U);
    }
    link.telemetry_pending = 0U;
}

static void _link_revoke(uint8_t reason)
{
    uint8_t controlled = link.diagnostic_state == 1U || link.diagnostic_state == 2U;
    if (reason != 5U && link.diagnostic_mode == 1U && pqk_s3_status()->off_normal != 0U)
    {
        pqk_s3_request_off(0U, link.now);
        (void)pqk_s3_control_revoke(link.now);
    }
    if (controlled != 0U && link.diagnostic_mode == 1U)
    {
        if (reason != 5U && pqk_s3_status()->off_normal != 0U)
        {
            pqk_s3_request_off(0U, link.now);
        }
        link.revoke = pqk_s3_control_revoke(link.now);
    }
    else if ((controlled != 0U || reason == 2U) && link.revoke != UINT32_MAX)
    {
        link.revoke++;
    }
    if (controlled != 0U)
    {
        link.physical_timeout_reported = 0U;
        link.diagnostic_state = 3U;
        link.cleanup_tick = link.now;
        uint8_t body[20] = { 0 };
        pqk_put_u32(body + 8, link.diagnostic);
        body[12] = reason;
        pqk_put_u32(body + 16, link.revoke);
        _link_event(0x0280U, body, sizeof(body), 1U);
    }
    uint16_t error = PQK_ERR_CONTROL_REVOKED;
    uint32_t detail = reason;
    if (reason == 3U)
    {
        error = PQK_ERR_LEASE_EXPIRED;
        detail = link.diagnostic;
    }
    else if (reason == 4U)
    {
        error = PQK_ERR_LINK_LOST;
        detail = 0U;
    }
    else if (reason == 5U)
    {
        error = PQK_ERR_SHUTDOWN;
        detail = link.wake_epoch;
    }
    for (uint8_t i = 0U; i < 4U; i++)
    {
        pqk_operation_t *op = pqk_operation_at(i);
        if (op->used != 0U && op->owner == link.session && op->record[10] < 2U)
        {
            if (op->record[8] == 0x10U && op->record[9] == 2U)
            {
                continue;
            }
            _link_op_finish(op, PQK_OPERATION_STATE_ABORTED, error, detail);
        }
    }
}

static void _link_cleanup(void)
{
    if (link.diagnostic_state != 3U)
    {
        return;
    }
    if (link.stall_cleanup != 0U && (uint32_t)(link.now - link.cleanup_tick) < 20U)
    {
        return;
    }
    if (link.diagnostic_mode == 1U)
    {
        if ((pqk_s3_blockers() & ((1UL << 0) | (1UL << 1) | (1UL << 4))) == 0U)
        {
            link.diagnostic_state = 0U;
            link.diagnostic = 0U;
            link.diagnostic_ms = 0U;
            link.diagnostic_mode = 0U;
            return;
        }
        if (link.physical_timeout_reported == 0U && (uint32_t)(link.now - link.cleanup_tick) >= (pqk_s3_status()->off_requested != 0U && pqk_s3_status()->off_normal != 0U ? 10000U : 150U))
        {
            uint32_t count = pqk_get_u32(link.cleanup_error + 4);
            if (count != UINT32_MAX)
            {
                count++;
            }
            pqk_s3_cleanup_timeout();
            link.physical_timeout_reported = 1U;
            pqk_put_u16(link.cleanup_error, PQK_ERR_CLEANUP_TIMEOUT);
            pqk_put_u32(link.cleanup_error + 4, count);
            pqk_put_u32(link.cleanup_error + 8, count);
            pqk_put_u32(link.cleanup_error + 12, link.now);
            pqk_put_u32(link.cleanup_error + 16, pqk_s3_blockers());
            pqk_put_u32(link.cleanup_error + 20, 1U);
            pqk_error_events_post(link.now, PQK_ERR_CLEANUP_TIMEOUT, pqk_s3_blockers());
            link.degraded = 1U;
        }
        return;
    }
    if ((uint32_t)(link.now - link.cleanup_tick) >= 20U)
    {
        uint32_t count = pqk_get_u32(link.cleanup_error + 4);
        if (count != UINT32_MAX)
        {
            count++;
        }
        pqk_put_u16(link.cleanup_error, PQK_ERR_CLEANUP_TIMEOUT);
        pqk_put_u32(link.cleanup_error + 4, count);
        pqk_put_u32(link.cleanup_error + 8, count);
        pqk_put_u32(link.cleanup_error + 12, link.now);
        pqk_put_u32(link.cleanup_error + 16, 0x11U);
        pqk_put_u32(link.cleanup_error + 20, 1U);
        pqk_error_events_post(link.now, PQK_ERR_CLEANUP_TIMEOUT, 0x11U);
        link.degraded = 1U;
    }
    link.diagnostic_state = 0U;
    link.diagnostic = 0U;
    link.diagnostic_ms = 0U;
}

static void _link_drop_cache(pqk_request_cache_t *cache)
{
    if (cache->pending != 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RESPONSE_OVERRUN / 4U, 1U);
    }
    memset(cache, 0, sizeof(*cache));
}

static void _link_close(void)
{
    _link_stream_stop(3U, 3U);
    link.hold_ms = 0U;
    _link_drop_cache(&link.ordinary);
    _link_drop_cache(&link.urgent);
    _link_drop_cache(&link.hello);
    _link_stat_add(PQK_OFF_STATS_RESPONSE_EVENT_DROP / 4U, link.event_count);
    link.event_count = 0U;
    if (link.rejection_pending != 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RESPONSE_OVERRUN / 4U, 1U);
    }
    link.rejection_pending = 0U;
    link.state = PQK_LINK_STATE_CLOSED;
    link.session = 0U;
    link.rx_reset = 1U;
}

/**
 * @brief    Initialize communication ownership and retained boot scope.
 */
void pqk_link_init(void)
{
    memset(&link, 0, sizeof(link));
    pqk_operation_init();
    link.error_mask = UINT32_MAX;
    link.error_rate = 2U;
    link.stats[PQK_OFF_STATS_RESPONSE_STATS_GENERATION / 4U] = 1U;
    link.observation.status[PQK_OFF_STATUS_RESPONSE_MODE] = 3U;
    link.observation.status[PQK_OFF_STATUS_RESPONSE_PRODUCT_STATE] = 0xFFU;
    link.observation.status[20] = 0xFFU;
    link.observation.control_allowed = 1U;
    link.observation.i2c_diagnostics[0] = 3U;
    static const uint16_t codes[7] = { 0x0101U, 0x0201U, 0x0401U, 0x0601U, 0x0602U, 0x0603U, 0x0F02U };
    for (uint8_t i = 0U; i < 7U; i++)
    {
        pqk_put_u16(link.observation.errors[i], codes[i]);
    }
    pqk_put_u16(link.cleanup_error, PQK_ERR_CLEANUP_TIMEOUT);
}

/**
 * @brief    Publish one main loop observation for subsequent serialization.
 */
void pqk_link_observe(const pqk_link_observation_t *observation)
{
    link.observation = *observation;
}

/**
 * @brief    Read only the S2 contributions to normal shutdown admission.
 */
uint32_t pqk_link_blockers(void)
{
    return pqk_s3_blockers() | (link.diagnostic_state != 0U ? 1UL << 2 : 0U) | (_link_remaining(link.hold_tick, link.hold_ms) != 0U ? 1UL << 3 : 0U) | (link.attach_active != 0U ? 1UL << 8 : 0U);
}

/**
 * @brief    Copy decoder counters without clearing transport history.
 */
void pqk_link_rx_stats(const pqk_frame_decoder_t *decoder)
{
    link.stats[PQK_OFF_STATS_RESPONSE_RX_VALID / 4U] = decoder->valid_count;
    link.stats[PQK_OFF_STATS_RESPONSE_RX_CRC_FAIL / 4U] = decoder->crc_fail_count;
    link.stats[PQK_OFF_STATS_RESPONSE_RX_LENGTH_FAIL / 4U] = decoder->length_fail_count;
    link.stats[PQK_OFF_STATS_RESPONSE_RX_ASSEMBLY_TIMEOUT / 4U] = decoder->timeout_count;
    link.stats[PQK_OFF_STATS_RESPONSE_RX_RESYNC_BYTES / 4U] = decoder->discarded_bytes;
}

/**
 * @brief    Read transport sequence counters without affecting request deduplication.
 */
void pqk_link_sequence_stats(uint32_t *duplicates, uint32_t *gaps, uint32_t *reordered)
{
    *duplicates = link.rx_duplicates;
    *gaps = link.rx_gaps;
    *reordered = link.rx_reordered;
}

/**
 * @brief    Consume one request to discard the old receive scope.
 */
uint8_t pqk_link_take_rx_reset(void)
{
    uint8_t reset = link.rx_reset;
    link.rx_reset = 0U;
    return reset;
}

/**
 * @brief    Apply deadlines before receiving commands or completing services.
 */
void pqk_link_tick(uint32_t now)
{
    link.now = now;
    link.tx_attempted = 0U;
    pqk_operation_expire(now);
    if (link.attach_active != 0U && _link_remaining(link.attach_tick, 3000U) == 0U)
    {
        link.attach_active = 0U;
    }
    if (link.state == PQK_LINK_STATE_OPEN && (uint32_t)(now - link.ping_tick) >= 3000U)
    {
        _link_revoke(4U);
        _link_cleanup();
        _link_close();
    }
    if (link.diagnostic_state == 2U && _link_remaining(link.diagnostic_tick, link.diagnostic_ms) == 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_LEASE_EXPIRED / 4U, 1U);
        _link_revoke(3U);
    }
    if (link.diagnostic_state == 1U && (uint32_t)(now - link.diagnostic_tick) >= 1000U)
    {
        for (uint8_t i = 0U; i < 4U; i++)
        {
            pqk_operation_t *op = pqk_operation_at(i);
            if (op->used != 0U && op->record[8] == 2U && op->record[9] == 1U && op->record[10] < 2U)
            {
                _link_op_finish(op, 5U, PQK_ERR_OP_TIMEOUT, pqk_get_u32(op->record));
            }
        }
        _link_revoke(8U);
    }
    if (link.stream != 0U && link.stream_status[0] == 0U && _link_remaining(link.stream_tick, link.stream_ttl) == 0U)
    {
        _link_stream_stop(2U, 2U);
    }
    if (link.state == PQK_LINK_STATE_CLOSING && (uint32_t)(now - link.closing_tick) >= 50U)
    {
        _link_cleanup();
        _link_close();
    }
}

static void _link_status(uint8_t *body)
{
    memcpy(body, link.observation.status, 56U);
    pqk_put_u32(body + PQK_OFF_STATUS_RESPONSE_TICK_MS, link.now);
    pqk_put_u32(body + PQK_OFF_STATUS_RESPONSE_WAKE_EPOCH, link.wake_epoch);
    body[PQK_OFF_STATUS_RESPONSE_MODE] = link.diagnostic_state == 2U ? 2U : 3U;
    body[PQK_OFF_STATUS_RESPONSE_POWER_STATE] = link.state == 2U ? 2U : 0U;
    body[PQK_OFF_STATUS_RESPONSE_PRODUCT_STATE] = 0xFFU;
    body[PQK_OFF_STATUS_RESPONSE_DIAGNOSTIC_STATE] = link.diagnostic_state;
    body[20] = 0xFFU;
    body[21] |= link.degraded | ((pqk_s3_blockers() & (1UL << 4)) != 0U);
    pqk_put_u32(body + 24, link.diagnostic);
    pqk_put_u32(body + 28, link.diagnostic_state == 2U ? _link_remaining(link.diagnostic_tick, link.diagnostic_ms) : 0U);
    pqk_put_u32(body + 32, _link_remaining(link.hold_tick, link.hold_ms));
    pqk_put_u16(body + 36, pqk_operation_active());
    pqk_put_u16(body + 38, link.stream != 0U && link.stream_status[0] == 0U);
    pqk_put_u32(body + 40, pqk_get_u32(body + 40) | pqk_link_blockers());
}

static void _link_hello(const pqk_frame_t *request)
{
    const uint8_t *p = request->bytes + 28;
    uint64_t nonce;
    if (request->length != 42U || pqk_get_u64(request->bytes + 8) != 0U || pqk_get_u32(request->bytes + 16) != 0U || _link_request_id(request) == 0U || request->bytes[5] != 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RX_SEMANTIC_FAIL / 4U, 1U);
        return;
    }
    nonce = pqk_get_u64(p);
    if (link.state != PQK_LINK_STATE_CLOSED)
    {
        if (link.state == PQK_LINK_STATE_OPEN && link.hello.valid != 0U && pqk_get_u64(link.hello.request.bytes + 28) == nonce)
        {
            if (_link_request_id(request) == _link_request_id(&link.hello.request) && request->bytes[3] == link.hello.request.bytes[3] && _link_same(request, &link.hello.request) != 0U)
            {
                link.hello.pending = 1U;
                _link_stat_add(PQK_OFF_STATS_RESPONSE_REQUEST_DUPLICATE / 4U, 1U);
            }
            else
            {
                _link_reject(request, PQK_ERR_REQUEST_CONFLICT, _link_request_id(request));
            }
        }
        else
        {
            _link_reject(request, PQK_ERR_BUSY, 0U);
        }
        return;
    }
    if (nonce == 0U || p[8] > p[9] || pqk_get_u16(p + 10) != 256U)
    {
        _link_reject(request, PQK_ERR_BAD_PARAMETER, nonce == 0U ? 0U : (p[8] > p[9] ? 8U : 10U));
        return;
    }
    if (p[8] != 0U)
    {
        _link_reject(request, PQK_ERR_VERSION_UNSUPPORTED, 0x100U | request->bytes[3]);
        return;
    }
    if (link.serial == UINT32_MAX)
    {
        _link_reject(request, PQK_ERR_ID_EXHAUSTED, 3U);
        return;
    }
    if (link.boot_tag == 0U)
    {
        link.boot_tag = nonce;
    }
    do
    {
        if (link.serial == UINT32_MAX)
        {
            _link_reject(request, PQK_ERR_ID_EXHAUSTED, 3U);
            return;
        }
        link.session = link.boot_tag + ++link.serial;
    }
    while (link.session == 0U);
    link.state = PQK_LINK_STATE_OPEN;
    link.ping_tick = link.now;
    link.sequence = 0U;
    link.rx_sequence_seen = 0U;
    link.event_serial = 0U;
    link.signature_valid = 0U;
    link.stream = 0U;
    link.stream_serial = 0U;
    uint8_t payload[88] = { 0 };
    uint8_t *body = payload + 12;
    pqk_put_u64(body, nonce);
    pqk_put_u64(body + 8, link.session);
    pqk_put_u64(body + 16, link.boot_tag);
    pqk_put_u32(body + 24, link.wake_epoch);
    pqk_put_u32(body + 28, link.now);
    body[33] = 2U;
    pqk_put_u16(body + 34, 256U);
    pqk_put_u16(body + 36, PQK_FIRMWARE_MAJOR);
    pqk_put_u16(body + 38, PQK_FIRMWARE_MINOR);
    pqk_put_u16(body + 40, PQK_FIRMWARE_PATCH);
    pqk_put_u16(body + 42, 1U);
    pqk_put_u32(body + 44, PQK_DICTIONARY_ID);
    pqk_put_u16(body + 48, PQK_DICTIONARY_REVISION);
    body[50] = PQK_S3_ENABLE != 0 ? 4U : 2U;
    body[51] = 4U;
    pqk_put_u32(body + 52, 2U);
    pqk_put_u16(body + 72, 1000U);
    pqk_put_u16(body + 74, 3000U);
    link.hello.request = *request;
    _link_response(&link.hello.response, request, payload, sizeof(payload));
    link.hello.valid = 1U;
    link.hello.pending = 1U;
}

typedef struct
{
    uint16_t command;
    uint16_t request_size;
    uint8_t flags;
} pqk_link_command_t;

static const pqk_link_command_t link_commands[] = { PQK_S2_COMMAND_ENTRIES };
static const pqk_link_command_t link_s3_commands[] = { PQK_S3_COMMAND_ENTRIES };
#define LINK_S2_COMMAND_COUNT (sizeof(link_commands) / sizeof(link_commands[0]))
#define LINK_S3_COMMAND_COUNT (PQK_S3_ENABLE != 0 ? PQK_S3_COMMAND_COUNT : 0U)

static uint16_t _link_lease(uint32_t value, uint32_t *granted)
{
    *granted = value == 0U ? 5000U : value;
    return *granted >= 1000U && *granted <= 10000U ? 0U : PQK_ERR_BAD_PARAMETER;
}

static pqk_operation_t *_link_s3_operation(const pqk_frame_t *request, uint16_t command, uint16_t *error, uint32_t *detail)
{
    pqk_operation_t *op;
    if (link.diagnostic_state != 2U || link.diagnostic_mode != 1U ||
        pqk_get_u32(request->bytes + 28) != link.diagnostic || pqk_get_u32(request->bytes + 32) != link.revoke)
    {
        *error = PQK_ERR_DENIED;
        *detail = 1U;
        return 0;
    }
    op = pqk_operation_allocate(link.session, _link_request_id(request), command, link.now, error, detail);
    if (op != 0)
    {
        op->diagnostic = link.diagnostic;
        op->revoke = link.revoke;
    }
    return op;
}

static uint16_t _link_execute(const pqk_frame_t *request, uint8_t *body, uint16_t *length, uint32_t *op_id, uint32_t *detail)
{
    uint16_t command = _link_command(request);
    const uint8_t *p = request->bytes + 28;
    uint32_t value = request->length >= 34U ? pqk_get_u32(p) : 0U;
    uint32_t lease;
    uint16_t error;
    pqk_operation_t *op;
    *length = 0U;
    *op_id = 0U;
    *detail = 0U;
    if (link.stop_batch != 0U && (command == PQK_CMD_ENTER || command == PQK_CMD_DEMO || (command >= 0x1000U && command <= 0x15FFU && (command & 0xFFU) != 1U && command != PQK_CMD_GET_LIMIT)))
    {
        *detail = 2U;
        return PQK_ERR_DENIED;
    }
    switch (command)
    {
    case PQK_CMD_GET_POWER:
    {
        const pqk_s3_status_t *s3 = pqk_s3_status();
        const drv_led_status_t *led = drv_led_status();
        uint16_t active = 0U;
        uint16_t valid = 0x0009U;
        uint32_t platform_blockers = pqk_get_u32(link.observation.status + 40);
        uint32_t blockers = pqk_s3_blockers() |
                            (link.diagnostic_state != 0U || _link_remaining(link.hold_tick, link.hold_ms) != 0U || link.attach_active != 0U ? 1UL << 2 : 0U) |
                            ((platform_blockers & ((1UL << 4) | (1UL << 6))) != 0U ? 1UL << 1 : 0U) |
                            ((platform_blockers & (1UL << 7)) != 0U ? 1UL << 4 : 0U) |
                            (link.observation.maintenance_busy != 0U ? 1UL << 3 : 0U);
        uint8_t power_state = link.state == PQK_LINK_STATE_CLOSING || s3->off_requested != 0U ? 2U : 0U;
        if (s3->pump_duty_bp != 0U)
        {
            active |= 0x0001U;
        }
        if (led->valid != 0U)
        {
            valid |= 0x0002U;
            for (uint8_t i = 0U; i < sizeof(led->sent_rgb); i++)
            {
                if (led->sent_rgb[i] != 0U)
                {
                    active |= 0x0002U;
                    break;
                }
            }
        }
        valid |= 0x0004U;
        if (drv_voice_frame_active() != 0U)
        {
            active |= 0x0004U;
        }
        if (s3->charge_enabled != 0U)
        {
            active |= 0x0008U;
        }
        pqk_put_u32(body + 1, blockers);
        pqk_put_u16(body + 5, active);
        pqk_put_u16(body + 7, valid);
        pqk_put_u32(body + 9, s3->revoke_generation);
        pqk_put_u32(body + 13, link.now);
        body[0] = power_state;
        *length = 17U;
        break;
    }
    case PQK_CMD_GET_PUMP:
    {
        const pqk_s3_status_t *s3 = pqk_s3_status();
        pqk_put_u16(body, s3->pump_duty_bp);
        pqk_put_u16(body + 2, s3->pump_target_bp);
        pqk_put_u32(body + 4, 20000U);
        body[8] = s3->pump_state;
        pqk_put_u16(body + 9, s3->pump_limit_bp);
        pqk_put_u16(body + 11, PQK_MS_S3_PUMP_DEFAULT_RAMP);
        pqk_put_u16(body + 13, PQK_MS_S3_PUMP_STOP_HOLD);
        pqk_put_u32(body + 15, s3->revoke_generation);
        pqk_put_u32(body + 19, s3->effective_tick);
        *length = 23U;
        break;
    }
    case PQK_CMD_GET_LIMIT:
    {
        const pqk_s3_status_t *s3 = pqk_s3_status();
        pqk_put_u16(body, s3->pump_limit_bp);
        pqk_put_u16(body + 2, 10000U);
        pqk_put_u32(body + 4, s3->revoke_generation);
        body[8] = 0U;
        *length = 9U;
        break;
    }
    case PQK_CMD_GET_LED:
    {
        const drv_led_status_t *led = drv_led_status();
        body[0] = led->valid;
        pqk_put_u32(body + 1, led->completed_generation);
        pqk_put_u32(body + 5, led->transmitted_tick);
        memcpy(body + 9, led->sent_rgb, sizeof(led->sent_rgb));
        *length = 27U;
        break;
    }
    case PQK_CMD_GET_AUDIO:
    {
        const drv_voice_status_t *audio = drv_voice_status();
        body[0] = audio->state;
        body[1] = audio->pending_count;
        body[2] = audio->last_code;
        body[3] = audio->last_result;
        pqk_put_u32(body + 4, audio->last_start_tick);
        pqk_put_u32(body + 8, audio->last_end_tick);
        pqk_put_u32(body + 12, audio->generation);
        body[16] = 0xFFU;
        *length = 17U;
        break;
    }
    case PQK_CMD_GET_CHARGE:
    {
        const pqk_s3_status_t *s3 = pqk_s3_status();
        const pqk_board_inputs_t *inputs = pqk_board_inputs();
        body[0] = s3->charge_enabled;
        body[1] = inputs->usb_valid;
        body[2] = inputs->usb_present;
        body[3] = inputs->charge_full_valid;
        body[4] = inputs->charge_full;
        pqk_put_u32(body + 5, s3->revoke_generation);
        pqk_put_u32(body + 9, inputs->tick);
        *length = 13U;
        break;
    }
    case PQK_CMD_GET_ADC:
    {
        const pqk_s3_status_t *s3 = pqk_s3_status();
        pqk_put_u32(body, s3->adc_sample_id);
        pqk_put_u16(body + 4, s3->adc_raw);
        pqk_put_u16(body + 6, s3->adc_millivolt);
        body[8] = s3->adc_valid;
        pqk_put_u16(body + 9, s3->adc_context_bits);
        pqk_put_u16(body + 11, s3->adc_context_valid);
        pqk_put_u32(body + 13, s3->adc_sample_tick);
        *length = 17U;
        break;
    }
    case PQK_CMD_REQUEST_OFF:
    case PQK_CMD_SET_DUTY:
    case PQK_CMD_STOP_PUMP:
    case PQK_CMD_APPLY_LIMIT:
    case PQK_CMD_SET_LED:
    case PQK_CMD_STOP_LED:
    case PQK_CMD_SEND_AUDIO:
    case PQK_CMD_STOP_AUDIO:
    case PQK_CMD_SET_CHARGE:
    case PQK_CMD_SAMPLE_ADC:
    {
        op = _link_s3_operation(request, command, &error, detail);
        if (op == 0)
        {
            return error;
        }
        op->duration = 1000U;
        *detail = 0U;
        if (command == PQK_CMD_REQUEST_OFF)
        {
            if (p[8] > 1U)
            {
                op->used = 0U;
                *detail = 8U;
                return PQK_ERR_BAD_PARAMETER;
            }
            pqk_s3_request_off(p[8], link.now);
            link.hold_ms = 0U;
            link.attach_active = 0U;
            _link_stream_stop(3U, 4U);
            _link_revoke(5U);
            op->duration = p[8] != 0U ? 10000U : 150U;
            error = 0U;
        }
        else if (command == PQK_CMD_SET_DUTY)
        {
            uint16_t ramp = pqk_get_u16(p + 11);
            error = pqk_s3_pump_set(link.diagnostic, link.revoke, pqk_get_u16(p + 8), p[10], ramp, link.now);
            op->duration = p[10] == 0U ? 150U : (ramp == 0U ? PQK_MS_S3_PUMP_DEFAULT_RAMP : ramp) + 150U;
            pqk_put_u16(op->result, pqk_get_u16(p + 8));
        }
        else if (command == PQK_CMD_STOP_PUMP)
        {
            op->outcome = p[8];
            error = pqk_s3_pump_stop(link.diagnostic, link.revoke, p[8], link.now);
            op->duration = p[8] == 0U ? PQK_MS_S3_PUMP_STOP_HOLD + 10U : 10U;
        }
        else if (command == PQK_CMD_APPLY_LIMIT)
        {
            error = pqk_s3_pump_limit(link.diagnostic, link.revoke, pqk_get_u16(p + 8), link.now);
            op->duration = 10U;
            pqk_put_u16(op->result, pqk_get_u16(p + 8));
        }
        else if (command == PQK_CMD_SET_LED)
        {
            uint16_t transition = pqk_get_u16(p + 13);
            uint32_t supply_wait = pqk_output_power_ready(link.now) != 0U ? 0U : PQK_POWER_STABLE_MS;
            error = pqk_s3_led_set(link.diagnostic, link.revoke, p[8], p + 9, p[12], transition, link.now);
            op->duration = supply_wait + transition + 150U;
            op->outcome = p[12];
            op->service_token = drv_led_status()->generation;
            op->result[0] = p[8];
            memcpy(op->result + 1, p + 9, 3U);
        }
        else if (command == PQK_CMD_STOP_LED)
        {
            uint32_t supply_wait = pqk_output_power_ready(link.now) != 0U ? 0U : PQK_POWER_STABLE_MS;
            error = pqk_s3_led_stop(link.diagnostic, link.revoke, link.now);
            op->service_token = drv_led_status()->generation;
            op->duration = supply_wait + 150U;
        }
        else if (command == PQK_CMD_SEND_AUDIO)
        {
            error = pqk_s3_audio_send(link.diagnostic, link.revoke, p[8], &op->service_token);
            op->result[0] = p[8];
        }
        else if (command == PQK_CMD_STOP_AUDIO)
        {
            error = pqk_s3_audio_stop(link.diagnostic, link.revoke, &op->service_token);
            op->result[0] = VOICE_CMD_STOP;
        }
        else if (command == PQK_CMD_SET_CHARGE)
        {
            error = pqk_s3_charge_set(link.diagnostic, link.revoke, p[8], link.now);
            op->duration = 10U;
            op->result[0] = p[8];
        }
        else
        {
            pqk_put_u32(op->result, pqk_s3_status()->adc_sample_id);
            error = pqk_s3_adc_start(link.diagnostic, link.revoke, p[8], link.now);
            op->duration = 100U;
        }
        if (error != 0U)
        {
            if (error == PQK_ERR_BAD_PARAMETER)
            {
                *detail = 8U;
                if (command == PQK_CMD_SET_DUTY)
                {
                    *detail = p[10] > 1U ? 10U : (pqk_get_u16(p + 8) == 0U || pqk_get_u16(p + 8) > pqk_s3_status()->pump_limit_bp ? 8U : 11U);
                }
                else if (command == PQK_CMD_SET_LED)
                {
                    *detail = p[8] > 6U ? 8U : (p[12] > 100U ? 12U : 13U);
                }
            }
            op->used = 0U;
            return error;
        }
        if (command == PQK_CMD_SET_DUTY || command == PQK_CMD_STOP_PUMP || command == PQK_CMD_SET_LED || command == PQK_CMD_STOP_LED)
        {
            for (uint8_t i = 0U; i < 4U; i++)
            {
                pqk_operation_t *old = pqk_operation_at(i);
                if (old != op && old->used != 0U && old->record[10] < 2U && old->owner == link.session && old->record[8] == (uint8_t)(command >> 8) &&
                    (old->record[8] != 0x11U || old->record[9] == 2U || old->record[9] == 3U))
                {
                    _link_op_finish(old, PQK_OPERATION_STATE_ABORTED, PQK_ERR_CONTROL_REVOKED, PQK_REVOCATION_REASON_REPLACED);
                }
            }
        }
        if (command == PQK_CMD_APPLY_LIMIT)
        {
            for (uint8_t i = 0U; i < 4U; i++)
            {
                pqk_operation_t *old = pqk_operation_at(i);
                if (old != op && old->used != 0U && old->record[10] < 2U &&
                    old->record[8] == 0x11U && old->record[9] == 2U && pqk_get_u16(old->result) > pqk_s3_status()->pump_limit_bp)
                {
                    _link_op_finish(old, PQK_OPERATION_STATE_ABORTED, PQK_ERR_CONTROL_REVOKED, PQK_REVOCATION_REASON_REPLACED);
                }
            }
        }
        *op_id = pqk_get_u32(op->record);
        if (command == PQK_CMD_SET_CHARGE || command == PQK_CMD_APPLY_LIMIT)
        {
            (void)_link_s3_complete(op);
        }
        break;
    }
    case PQK_CMD_PING:
        link.ping_tick = link.now;
        pqk_put_u32(body, value);
        pqk_put_u32(body + 4, link.now);
        pqk_put_u32(body + 8, link.wake_epoch);
        *length = 12U;
        break;
    case PQK_CMD_CLOSE:
        link.state = PQK_LINK_STATE_CLOSING;
        link.closing_tick = link.now;
        link.hold_ms = 0U;
        _link_stream_stop(3U, 3U);
        _link_revoke(6U);
        break;
    case PQK_CMD_GET_CAPS:
    {
        uint16_t cursor = pqk_get_u16(p);
        uint16_t count = (uint16_t)(LINK_S2_COMMAND_COUNT + LINK_S3_COMMAND_COUNT);
        if (cursor >= count)
        {
            return PQK_ERR_BAD_PARAMETER;
        }
        uint16_t remaining = count - cursor;
        pqk_put_u16(body, 0xFFFFU);
        pqk_put_u16(body + 2, remaining);
        for (uint16_t i = 0U; i < remaining; i++)
        {
            uint16_t index = cursor + i;
            const pqk_link_command_t *entry = index < LINK_S2_COMMAND_COUNT ? &link_commands[index] : &link_s3_commands[index - LINK_S2_COMMAND_COUNT];
            body[4U + i * 4U] = (uint8_t)(entry->command >> 8);
            body[5U + i * 4U] = (uint8_t)entry->command;
            body[6U + i * 4U] = index < LINK_S2_COMMAND_COUNT ? 2U : 3U;
            body[7U + i * 4U] = entry->flags;
        }
        *length = 4U + remaining * 4U;
        break;
    }
    case PQK_CMD_GET_STATUS:
        _link_status(body);
        *length = 56U;
        break;
    case PQK_CMD_GET_PLATFORM:
        if (p[0] == 0U)
        {
            memcpy(body, link.observation.clock, 40U);
            *length = 40U;
        }
        else if (p[0] == 1U)
        {
            memcpy(body, link.observation.devices, 36U);
            *length = 36U;
        }
        else if (p[0] == 2U)
        {
            memset(body, 0, 16U);
            body[0] = 2U;
            body[1] = PQK_S2_ATTACH_ENABLE != 0;
            body[2] = link.attach_active;
            pqk_put_u32(body + 4, link.attach_generation);
            pqk_put_u32(body + 8, link.attach_tick);
            pqk_put_u32(body + 12, link.attach_active != 0U ? _link_remaining(link.attach_tick, 3000U) : 0U);
            *length = 16U;
        }
        else if (p[0] == 3U)
        {
            memcpy(body, link.observation.i2c_diagnostics, 68U);
            *length = 68U;
        }
        else
        {
            return PQK_ERR_BAD_PARAMETER;
        }
        break;
    case PQK_CMD_GET_STATS:
        for (uint8_t i = 0U; i < 25U; i++)
        {
            pqk_put_u32(body + i * 4U, link.stats[i]);
        }
        *length = 100U;
        break;
    case PQK_CMD_HOLD_RUN:
        if (value != 0U && (value < 100U || value > 30000U))
        {
            return PQK_ERR_BAD_PARAMETER;
        }
        if (value != 0U && link.observation.control_allowed == 0U)
        {
            *detail = 3U;
            return PQK_ERR_DENIED;
        }
        link.hold_tick = link.now;
        link.hold_ms = value;
        pqk_put_u32(body, value);
        *length = 4U;
        break;
    case PQK_CMD_ENTER:
        if (p[4] > 1U)
        {
            *detail = 4U;
            return PQK_ERR_CAPABILITY_UNAVAILABLE;
        }
        if (p[5] != 0U || p[6] != 0U || p[7] != 0U)
        {
            *detail = 5U;
            return PQK_ERR_BAD_PARAMETER;
        }
        if (p[4] == 1U && LINK_S3_COMMAND_COUNT == 0U)
        {
            return PQK_ERR_CAPABILITY_UNAVAILABLE;
        }
        error = _link_lease(value, &lease);
        if (error != 0U)
        {
            return error;
        }
        if (link.degraded != 0U || pqk_s3_status()->off_requested != 0U)
        {
            return PQK_ERR_CAPABILITY_UNAVAILABLE;
        }
        if (link.urgent.valid != 0U && _link_request_id(&link.urgent.request) == UINT32_MAX)
        {
            *detail = 2U;
            return PQK_ERR_ID_EXHAUSTED;
        }
        if (link.diagnostic_serial == UINT32_MAX || link.revoke == UINT32_MAX)
        {
            *detail = link.revoke == UINT32_MAX ? 8U : 5U;
            return PQK_ERR_ID_EXHAUSTED;
        }
        if (link.diagnostic_state != 0U)
        {
            return PQK_ERR_BUSY;
        }
        if (link.observation.control_allowed == 0U)
        {
            *detail = 3U;
            return PQK_ERR_DENIED;
        }
        op = pqk_operation_allocate(link.session, _link_request_id(request), command, link.now, &error, detail);
        if (op == 0)
        {
            return error;
        }
        link.diagnostic = link.diagnostic_serial + 1U;
        if (p[4] == 1U)
        {
            error = pqk_s3_control_begin(link.session, link.diagnostic, link.revoke);
            if (error != 0U)
            {
                _link_op_finish(op, PQK_OPERATION_STATE_FAILED, error, 2U);
                link.diagnostic = 0U;
                return error;
            }
        }
        link.diagnostic_serial++;
        link.diagnostic_state = 1U;
        link.diagnostic_tick = link.now;
        link.diagnostic_ms = lease;
        link.diagnostic_mode = p[4];
        op->diagnostic = link.diagnostic;
        op->revoke = link.revoke;
        *op_id = pqk_get_u32(op->record);
        break;
    case PQK_CMD_RENEW:
        error = _link_lease(pqk_get_u32(p + 4), &lease);
        if (error != 0U)
        {
            *detail = 4U;
            return error;
        }
        if (link.diagnostic_state != 2U || value != link.diagnostic)
        {
            return PQK_ERR_DENIED;
        }
        link.diagnostic_tick = link.now;
        link.diagnostic_ms = lease;
        pqk_put_u32(body, value);
        pqk_put_u32(body + 4, lease);
        *length = 8U;
        break;
    case PQK_CMD_EXIT:
        if (link.diagnostic_state == 0U || value != link.diagnostic)
        {
            return PQK_ERR_DENIED;
        }
        _link_revoke(1U);
        pqk_put_u32(body, link.revoke);
        pqk_put_u32(body + 4, link.diagnostic_state == 3U);
        *length = 8U;
        break;
    case PQK_CMD_STOP_ALL:
        link.stop_batch = 1U;
        _link_revoke(2U);
        pqk_put_u32(body, link.revoke);
        pqk_put_u32(body + 4, link.diagnostic_state == 3U);
        *length = 8U;
        break;
    case PQK_CMD_GET_DIAG:
        memset(body, 0, 16U);
        body[0] = link.diagnostic_state;
        body[1] = link.diagnostic_state == 0U ? 0xFFU : link.diagnostic_mode;
        pqk_put_u32(body + 4, link.diagnostic);
        pqk_put_u32(body + 8, link.diagnostic_state == 2U ? _link_remaining(link.diagnostic_tick, link.diagnostic_ms) : 0U);
        pqk_put_u32(body + 12, link.revoke);
        *length = 16U;
        break;
    case PQK_CMD_GET_OP:
    case PQK_CMD_FIND_OP:
    case PQK_CMD_CANCEL_OP:
    case PQK_CMD_RELEASE_RESULT:
        op = pqk_operation_find(pqk_get_u64(p), pqk_get_u32(p + 8), command == PQK_CMD_FIND_OP);
        if (op == 0)
        {
            *detail = pqk_get_u32(p + 8);
            return PQK_ERR_RESULT_UNAVAILABLE;
        }
        if (command == PQK_CMD_CANCEL_OP)
        {
            if (op->owner != link.session)
            {
                *detail = 1U;
                return PQK_ERR_DENIED;
            }
            if (op->record[10] < 2U)
            {
                uint16_t op_command = ((uint16_t)op->record[8] << 8) | op->record[9];
                if (op_command == PQK_CMD_REQUEST_OFF)
                {
                    return PQK_ERR_TOO_LATE;
                }
                if (op->record[8] >= 0x11U && op->record[8] <= 0x15U)
                {
                    uint16_t cancel_error = pqk_s3_cancel(op_command, op->service_token, op->diagnostic, op->revoke, link.now);
                    if (cancel_error != 0U)
                    {
                        *detail = pqk_get_u32(op->record);
                        return cancel_error;
                    }
                }
                if (op_command == PQK_CMD_SET_DUTY)
                {
                    const pqk_s3_status_t *s3 = pqk_s3_status();
                    pqk_put_u16(op->result, s3->pump_duty_bp);
                    pqk_put_u32(op->result + 2, 20000U);
                    pqk_put_u32(op->result + 6, s3->effective_tick);
                    pqk_put_u16(op->record + 30, 10U);
                }
                else if (op_command == PQK_CMD_SET_LED)
                {
                    const drv_led_status_t *led = drv_led_status();
                    uint8_t id = op->result[0];
                    memcpy(op->result + 1, led->sent_rgb + (id == 0U ? 0U : (id - 1U) * 3U), 3U);
                    pqk_put_u32(op->result + 4, led->transmitted_tick);
                    pqk_put_u32(op->result + 8, led->completed_generation);
                    pqk_put_u16(op->record + 30, 12U);
                }
                else if (op_command == PQK_CMD_SEND_AUDIO)
                {
                    const drv_voice_result_t *job = drv_voice_result(op->service_token);
                    if (job != 0)
                    {
                        op->result[0] = job->code;
                        op->result[1] = PQK_AUDIO_TX_RESULT_CANCELLED_BEFORE_SEND;
                        pqk_put_u32(op->result + 2, job->start_tick);
                        pqk_put_u32(op->result + 6, job->end_tick);
                        pqk_put_u16(op->record + 30, 10U);
                    }
                }
                _link_op_finish(op, 4U, PQK_ERR_CANCELLED, pqk_get_u32(op->record));
                if (op->record[8] == 2U && op->record[9] == 1U)
                {
                    _link_revoke(7U);
                }
            }
        }
        else if (command == PQK_CMD_RELEASE_RESULT)
        {
            if (op->record[10] < 2U)
            {
                return PQK_ERR_BUSY;
            }
            op->used = 0U;
        }
        else
        {
            memcpy(body, op->record, 36U);
            *length = 36U + pqk_get_u16(op->record + 30);
            memcpy(body + 36, op->result, *length - 36U);
        }
        break;
    case PQK_CMD_DEMO:
        if (link.diagnostic_state != 2U || value != link.diagnostic || link.diagnostic_mode != 0U)
        {
            return PQK_ERR_DENIED;
        }
        value = pqk_get_u32(p + 4);
        if (value < 10U || value > 5000U)
        {
            *detail = 4U;
            return PQK_ERR_BAD_PARAMETER;
        }
        if (p[8] > 2U || p[9] != 0U || p[10] != 0U || p[11] != 0U)
        {
            *detail = p[8] > 2U ? 8U : 9U;
            return PQK_ERR_BAD_PARAMETER;
        }
        op = pqk_operation_allocate(link.session, _link_request_id(request), command, link.now, &error, detail);
        if (op == 0)
        {
            return error;
        }
        op->duration = value;
        op->outcome = p[8];
        op->diagnostic = link.diagnostic;
        op->revoke = link.revoke;
        pqk_put_u32(op->result, link.now);
        *op_id = pqk_get_u32(op->record);
        break;
    case PQK_CMD_SUBSCRIBE:
        if (pqk_get_u16(p) != 1U || pqk_get_u16(p + 2) < 100U || pqk_get_u16(p + 2) > 10000U || pqk_get_u32(p + 4) < 1000U || pqk_get_u32(p + 4) > 30000U)
        {
            *detail = pqk_get_u16(p) != 1U ? 0U : ((pqk_get_u16(p + 2) < 100U || pqk_get_u16(p + 2) > 10000U) ? 2U : 4U);
            return PQK_ERR_BAD_PARAMETER;
        }
        if (link.stream != 0U && link.stream_status[0] == 0U)
        {
            return PQK_ERR_BUSY;
        }
        if (link.stream_serial == UINT32_MAX)
        {
            *detail = 6U;
            return PQK_ERR_ID_EXHAUSTED;
        }
        link.stream = ++link.stream_serial;
        link.period = pqk_get_u16(p + 2);
        link.stream_ttl = pqk_get_u32(p + 4);
        link.stream_tick = link.now;
        link.sample_tick = link.now;
        memset(link.stream_status, 0, 24U);
        pqk_put_u32(link.stream_status + 20, link.stream);
        pqk_put_u32(body, link.stream);
        pqk_put_u16(body + 4, link.period);
        pqk_put_u32(body + 8, link.stream_ttl);
        pqk_put_u16(body + 12, 1U);
        pqk_put_u16(body + 14, 28U);
        *length = 16U;
        break;
    case PQK_CMD_RENEW_STREAM:
    case PQK_CMD_STOP_STREAM:
    case PQK_CMD_GET_STREAM:
        if (link.stream == 0U || value != link.stream)
        {
            return PQK_ERR_RESULT_UNAVAILABLE;
        }
        if (command == PQK_CMD_RENEW_STREAM)
        {
            if (link.stream_status[0] != 0U)
            {
                return PQK_ERR_DENIED;
            }
            value = pqk_get_u32(p + 4);
            if (value < 1000U || value > 30000U)
            {
                *detail = 4U;
                return PQK_ERR_BAD_PARAMETER;
            }
            link.stream_tick = link.now;
            link.stream_ttl = value;
            pqk_put_u32(body, value);
            *length = 4U;
        }
        else
        {
            if (command == PQK_CMD_STOP_STREAM)
            {
                _link_stream_stop(1U, 1U);
            }
            memcpy(body, link.stream_status, 24U);
            *length = 24U;
        }
        break;
    case PQK_CMD_GET_ERRORS:
    {
        uint16_t cursor = pqk_get_u16(p);
        if (cursor >= 8U)
        {
            return PQK_ERR_BAD_PARAMETER;
        }
        uint16_t count = 8U - cursor;
        pqk_put_u32(body, pqk_get_u32(link.observation.status + PQK_OFF_STATUS_RESPONSE_SNAPSHOT_GENERATION));
        pqk_put_u16(body + 4, 0xFFFFU);
        pqk_put_u16(body + 6, count);
        for (uint16_t i = 0U; i < count; i++)
        {
            const uint8_t *source = cursor + i < 7U ? link.observation.errors[cursor + i] : link.cleanup_error;
            memcpy(body + 8U + i * 28U, source, 28U);
        }
        *length = 8U + count * 28U;
        break;
    }
    case PQK_CMD_SET_ERROR_REPORTING:
        if (pqk_get_u16(p + 4) > 20U || pqk_get_u16(p + 6) != 0U)
        {
            *detail = pqk_get_u16(p + 4) > 20U ? 4U : 6U;
            return PQK_ERR_BAD_PARAMETER;
        }
        link.error_mask = value;
        link.error_rate = pqk_get_u16(p + 4);
        memcpy(body, p, 8U);
        *length = 8U;
        break;
    default:
        *detail = command;
        return PQK_ERR_COMMAND_UNSUPPORTED;
    }
    return 0U;
}

static void _link_route(const pqk_frame_t *request)
{
    uint16_t command = _link_command(request);
    uint32_t request_id = _link_request_id(request);
    uint8_t urgent = request->bytes[5] == 1U && command == PQK_CMD_STOP_ALL && request_id > 0x80000000UL;
    if (command == PQK_CMD_HELLO && pqk_get_u64(request->bytes + 8) == 0U)
    {
        _link_hello(request);
        return;
    }
    if (link.state == PQK_LINK_STATE_CLOSED || pqk_get_u64(request->bytes + 8) != link.session)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RX_SESSION_REJECT / 4U, 1U);
        return;
    }
    if (link.state == PQK_LINK_STATE_CLOSING && urgent == 0U && !(command == PQK_CMD_CLOSE && link.ordinary.valid != 0U && request_id == _link_request_id(&link.ordinary.request) && _link_same(request, &link.ordinary.request) != 0U))
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RX_SESSION_REJECT / 4U, 1U);
        return;
    }
    if ((urgent == 0U && (request->bytes[5] != 0U || request_id == 0U || request_id > 0x7FFFFFFFUL || command == PQK_CMD_STOP_ALL)))
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RX_SEMANTIC_FAIL / 4U, 1U);
        _link_reject(request, PQK_ERR_BAD_FRAME, 3U);
        return;
    }
    pqk_request_cache_t *cache = urgent != 0U ? &link.urgent : &link.ordinary;
    if (cache->valid != 0U && request_id <= _link_request_id(&cache->request))
    {
        if (request_id < _link_request_id(&cache->request))
        {
            _link_stat_add(PQK_OFF_STATS_RESPONSE_REQUEST_EXPIRED / 4U, 1U);
            _link_reject(request, PQK_ERR_REQUEST_EXPIRED, request_id);
        }
        else if (_link_same(request, &cache->request) == 0U)
        {
            _link_stat_add(PQK_OFF_STATS_RESPONSE_REQUEST_CONFLICT / 4U, 1U);
            _link_reject(request, PQK_ERR_REQUEST_CONFLICT, request_id);
        }
        else
        {
            _link_stat_add(PQK_OFF_STATS_RESPONSE_REQUEST_DUPLICATE / 4U, 1U);
            if (cache->bounded != 0U && cache->pending == 0U)
            {
                cache->pending_tick = link.now;
            }
            cache->pending = 1U;
        }
        return;
    }
    int expected = -1;
    for (uint16_t i = 0U; i < LINK_S2_COMMAND_COUNT; i++)
    {
        if (link_commands[i].command == command)
        {
            expected = link_commands[i].request_size;
            break;
        }
    }
#if PQK_S3_ENABLE && PQK_S3_COMMAND_COUNT > 0
    for (uint16_t i = 0U; expected < 0 && i < LINK_S3_COMMAND_COUNT; i++)
    {
        if (link_s3_commands[i].command == command)
        {
            expected = link_s3_commands[i].request_size;
        }
    }
#endif
    if (urgent != 0U && request->length != 30U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RX_SEMANTIC_FAIL / 4U, 1U);
        _link_reject(request, PQK_ERR_BAD_LENGTH, 0U);
        return;
    }
    if (urgent == 0U && cache->pending != 0U)
    {
        _link_reject(request, PQK_ERR_BUSY, 0U);
        return;
    }
    if (cache->pending != 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RESPONSE_OVERRUN / 4U, 1U);
    }
    uint8_t payload[256] = { 0 };
    uint16_t length = 0U;
    uint16_t error;
    uint32_t op_id = 0U;
    uint32_t detail = 0U;
    if (expected < 0)
    {
        error = PQK_ERR_COMMAND_UNSUPPORTED;
        detail = command;
    }
    else if (request->length != (uint16_t)(30U + expected))
    {
        error = PQK_ERR_BAD_LENGTH;
        detail = (uint32_t)expected;
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RX_SEMANTIC_FAIL / 4U, 1U);
    }
    else
    {
        error = _link_execute(request, payload + 12, &length, &op_id, &detail);
    }
    if (error != 0U)
    {
        payload[0] = 2U;
        pqk_put_u16(payload + 2, error);
        pqk_put_u32(payload + 8, detail);
        length = 0U;
        _link_stat_add(PQK_OFF_STATS_RESPONSE_REQUEST_REJECTED / 4U, 1U);
    }
    else
    {
        payload[0] = op_id != 0U ? 1U : 0U;
        pqk_put_u32(payload + 4, op_id);
        _link_stat_add(PQK_OFF_STATS_RESPONSE_REQUEST_ACCEPTED / 4U, 1U);
    }
    cache->request = *request;
    _link_response(&cache->response, request, payload, (uint16_t)(12U + length));
    cache->valid = 1U;
    cache->pending = 1U;
    cache->pending_tick = link.now;
    cache->bounded = command == PQK_CMD_CLOSE || command == PQK_CMD_EXIT || command == PQK_CMD_STOP_ALL || command == PQK_CMD_CANCEL_OP;
}

/**
 * @brief    Validate direction and stage a bounded batch for priority dispatch.
 */
void pqk_link_receive(const pqk_frame_t *frame, void *context)
{
    (void)context;
    if (frame->bytes[2] != 1U || frame->bytes[3] != 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RX_VERSION_FAIL / 4U, 1U);
        return;
    }
    if (frame->bytes[4] != 1U || frame->bytes[5] > 1U || pqk_get_u16(frame->bytes + 26) != 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RX_SEMANTIC_FAIL / 4U, 1U);
        if (link.state != 0U && pqk_get_u64(frame->bytes + 8) == link.session)
        {
            _link_reject(frame, PQK_ERR_BAD_FRAME, frame->bytes[4] != 1U ? 2U : (frame->bytes[5] > 1U ? 3U : 0U));
        }
        return;
    }
    if (link.state != PQK_LINK_STATE_CLOSED && pqk_get_u64(frame->bytes + 8) == link.session)
    {
        uint32_t sequence = pqk_get_u32(frame->bytes + 16);
        uint32_t difference = sequence - link.rx_sequence;
        if (link.rx_sequence_seen != 0U)
        {
            if (difference == 0U)
            {
                link.rx_duplicates++;
            }
            else if (difference < 0x80000000UL)
            {
                link.rx_gaps += difference - 1U;
            }
            else
            {
                link.rx_reordered++;
            }
        }
        if (link.rx_sequence_seen == 0U || (difference != 0U && difference < 0x80000000UL))
        {
            link.rx_sequence = sequence;
        }
        link.rx_sequence_seen = 1U;
    }
    if (link.inbox_count < LINK_INBOX_COUNT)
    {
        link.inbox[link.inbox_count++] = *frame;
    }
    else
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RESPONSE_OVERRUN / 4U, 1U);
    }
}

static uint8_t _link_s3_complete(pqk_operation_t *op)
{
    uint16_t command = ((uint16_t)op->record[8] << 8) | op->record[9];
    const pqk_s3_status_t *s3 = pqk_s3_status();
    const drv_led_status_t *led = drv_led_status();
    uint8_t *result = op->result;
    uint32_t completed_tick = link.now;

    if (command == PQK_CMD_SET_DUTY && s3->pump_state == PQK_PUMP_STATE_RUNNING && s3->pump_duty_bp == pqk_get_u16(result))
    {
        completed_tick = s3->effective_tick;
        pqk_put_u16(result, s3->pump_duty_bp);
        pqk_put_u32(result + 2, 20000U);
        pqk_put_u32(result + 6, s3->effective_tick);
        pqk_put_u16(op->record + 30, 10U);
    }
    else if (command == PQK_CMD_STOP_PUMP && s3->pump_state == PQK_PUMP_STATE_STOPPED)
    {
        completed_tick = s3->pump_off_tick;
        pqk_put_u16(result, s3->pump_duty_bp);
        result[2] = 1U;
        pqk_put_u32(result + 3, s3->pump_off_tick);
        pqk_put_u16(op->record + 30, 7U);
    }
    else if (command == PQK_CMD_APPLY_LIMIT && s3->pump_limit_bp == pqk_get_u16(result))
    {
        completed_tick = s3->effective_tick;
        pqk_put_u16(result + 2, s3->pump_duty_bp);
        pqk_put_u32(result + 4, s3->effective_tick);
        pqk_put_u16(op->record + 30, 8U);
    }
    else if (command == PQK_CMD_SET_LED && led->valid != 0U && led->completed_generation == op->service_token && led->busy == 0U &&
             memcmp(led->sent_rgb, led->target_rgb, sizeof(led->sent_rgb)) == 0)
    {
        completed_tick = led->transmitted_tick;
        uint8_t led_id = result[0];
        result[0] = led_id;
        memcpy(result + 1, led->sent_rgb + (led_id == 0U ? 0U : (led_id - 1U) * 3U), 3U);
        pqk_put_u32(result + 4, led->transmitted_tick);
        pqk_put_u32(result + 8, led->completed_generation);
        pqk_put_u16(op->record + 30, 12U);
    }
    else if (command == PQK_CMD_STOP_LED && led->valid != 0U && led->completed_generation == op->service_token && led->busy == 0U &&
             memcmp(led->sent_rgb, (uint8_t[18]){ 0 }, 18U) == 0)
    {
        completed_tick = led->transmitted_tick;
        memset(result, 0, 18U);
        pqk_put_u32(result + 18, led->transmitted_tick);
        pqk_put_u32(result + 22, led->completed_generation);
        pqk_put_u16(op->record + 30, 26U);
    }
    else if (command == PQK_CMD_SEND_AUDIO || command == PQK_CMD_STOP_AUDIO)
    {
        const drv_voice_result_t *job = drv_voice_result(op->service_token);
        if (job == 0 || job->state < PQK_OPERATION_STATE_SUCCEEDED)
        {
            return 0U;
        }
        completed_tick = job->end_tick;
        result[0] = job->code;
        result[1] = job->state == PQK_OPERATION_STATE_SUCCEEDED ? PQK_AUDIO_TX_RESULT_SENT : (job->state == PQK_OPERATION_STATE_TIMED_OUT ? PQK_AUDIO_TX_RESULT_TIMEOUT : PQK_AUDIO_TX_RESULT_CANCELLED_BEFORE_SEND);
        pqk_put_u32(result + 2, job->start_tick);
        pqk_put_u32(result + 6, job->end_tick);
        pqk_put_u16(op->record + 30, 10U);
        if (job->state != PQK_OPERATION_STATE_SUCCEEDED)
        {
            uint8_t state = job->state;
            _link_op_finish(op, state, state == PQK_OPERATION_STATE_TIMED_OUT ? PQK_ERR_OP_TIMEOUT : PQK_ERR_CONTROL_REVOKED, PQK_REVOCATION_REASON_REPLACED);
            return 1U;
        }
    }
    else if (command == PQK_CMD_SET_CHARGE && s3->charge_enabled == result[0])
    {
        completed_tick = s3->charge_tick;
        pqk_put_u32(result + 1, s3->charge_tick);
        pqk_put_u16(op->record + 30, 5U);
    }
    else if (command == PQK_CMD_SAMPLE_ADC && s3->adc_valid != 0U && s3->adc_sample_id != pqk_get_u32(result))
    {
        completed_tick = s3->adc_completed_tick;
        pqk_put_u32(result, s3->adc_sample_id);
        pqk_put_u16(result + 4, s3->adc_raw);
        pqk_put_u16(result + 6, s3->adc_millivolt);
        result[8] = s3->adc_valid;
        pqk_put_u16(result + 9, s3->adc_context_bits);
        pqk_put_u16(result + 11, s3->adc_context_valid);
        pqk_put_u32(result + 13, s3->adc_sample_tick);
        pqk_put_u16(op->record + 30, 17U);
    }
    else
    {
        return 0U;
    }
    if ((uint32_t)(completed_tick - pqk_get_u32(op->record + 12)) > op->duration)
    {
        _link_op_finish(op, PQK_OPERATION_STATE_TIMED_OUT, PQK_ERR_OP_TIMEOUT, pqk_get_u32(op->record));
    }
    else
    {
        _link_op_finish(op, PQK_OPERATION_STATE_SUCCEEDED, 0U, 0U);
    }
    return 1U;
}

static void _link_complete(void)
{
    for (uint8_t i = 0U; i < 4U; i++)
    {
        pqk_operation_t *op = pqk_operation_at(i);
        if (op->used == 0U || op->record[10] >= 2U)
        {
            continue;
        }
        if (op->record[8] == 0x10U && op->record[9] == 2U)
        {
            uint32_t blockers = pqk_s3_blockers() | (pqk_s3_interaction() != 0U ? 2U : 0U) |
                                (pqk_get_u32(link.observation.status + 40) != 0U ? 2U : 0U) |
                                (link.observation.maintenance_busy != 0U ? 8U : 0U);
            if (blockers == 0U)
            {
                op->result[0] = PQK_POWER_STATE_PREPARING_STOP;
                pqk_put_u32(op->result + 1, 0U);
                pqk_put_u32(op->result + 5, link.now);
                pqk_put_u16(op->record + 30, 9U);
                _link_op_finish(op, PQK_OPERATION_STATE_SUCCEEDED, 0U, 0U);
            }
            else if ((uint32_t)(link.now - pqk_get_u32(op->record + 12)) >= op->duration)
            {
                pqk_s3_cleanup_timeout();
                _link_op_finish(op, PQK_OPERATION_STATE_TIMED_OUT, PQK_ERR_OP_TIMEOUT, blockers);
            }
            continue;
        }
        if (op->diagnostic != link.diagnostic || op->revoke != link.revoke || link.diagnostic_state == 0U || link.diagnostic_state == 3U)
        {
            _link_op_finish(op, 6U, PQK_ERR_CONTROL_REVOKED, 2U);
            continue;
        }
        if (op->record[8] == 2U && op->record[9] == 1U)
        {
            if (link.diagnostic_state == 1U && link.stall_enter == 0U)
            {
                link.diagnostic_state = 2U;
                link.diagnostic_tick = link.now;
                pqk_put_u32(op->result, link.diagnostic);
                pqk_put_u32(op->result + 4, link.diagnostic_ms);
                memset(op->result + 8, 0, 4U);
                op->result[8] = link.diagnostic_mode;
                pqk_put_u16(op->record + 30, 12U);
                _link_op_finish(op, 2U, 0U, 0U);
            }
        }
        else if (op->record[8] == 0x7EU && (uint32_t)(link.now - pqk_get_u32(op->record + 12)) >= op->duration)
        {
            pqk_put_u32(op->result + 4, link.now);
            pqk_put_u16(op->record + 30, 8U);
            _link_op_finish(op, op->outcome == 0U ? 2U : (op->outcome == 1U ? 3U : 5U), op->outcome == 0U ? 0U : (op->outcome == 1U ? PQK_ERR_DEMO_FAILED : PQK_ERR_OP_TIMEOUT), op->outcome == 0U ? 0U : (op->outcome == 1U ? 1U : pqk_get_u32(op->record)));
        }
        else if (op->record[8] >= 0x10U && op->record[8] <= 0x15U)
        {
            if (_link_s3_complete(op) == 0U && (uint32_t)(link.now - pqk_get_u32(op->record + 12)) >= op->duration)
            {
                uint16_t op_command = ((uint16_t)op->record[8] << 8) | op->record[9];
                (void)pqk_s3_cancel(op_command, op->service_token, op->diagnostic, op->revoke, link.now);
                _link_op_finish(op, PQK_OPERATION_STATE_TIMED_OUT, PQK_ERR_OP_TIMEOUT, pqk_get_u32(op->record));
            }
        }
    }
}

static uint32_t _link_error_count(void)
{
    uint32_t count = pqk_get_u32(link.cleanup_error + 4);
    for (uint8_t i = 0U; i < 7U; i++)
    {
        uint32_t added = pqk_get_u32(link.observation.errors[i] + 4);
        if (UINT32_MAX - count < added)
        {
            return UINT32_MAX;
        }
        count += added;
    }
    return count;
}

static void _link_sample(void)
{
    if (link.stream == 0U || link.stream_status[0] != 0U)
    {
        return;
    }
    uint32_t due = (uint32_t)(link.now - link.sample_tick) / link.period;
    if (due == 0U)
    {
        return;
    }
    link.sample_tick += due * link.period;
    uint32_t generated = pqk_get_u32(link.stream_status + 4);
    pqk_put_u32(link.stream_status + 4, generated + due);
    pqk_put_u32(link.stream_status + 16, generated + due - 1U);
    _link_stat_add(PQK_OFF_STATS_RESPONSE_SOURCE_MISSED / 4U, due - 1U);
    if (link.telemetry_pending != 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_TELEMETRY_DROP / 4U, 1U);
        pqk_put_u32(link.stream_status + 12, pqk_get_u32(link.stream_status + 12) + 1U);
    }
    uint8_t status[56];
    _link_status(status);
    uint8_t *p = link.telemetry;
    memset(p, 0, 52U);
    pqk_put_u32(p, link.stream);
    pqk_put_u16(p + 4, 1U);
    pqk_put_u16(p + 6, 28U);
    pqk_put_u32(p + 8, link.stream);
    pqk_put_u32(p + 12, generated + due - 1U);
    pqk_put_u16(p + 16, 1U);
    pqk_put_u32(p + 20, link.now);
    memcpy(p + 28, status + PQK_OFF_STATUS_RESPONSE_SNAPSHOT_GENERATION, 4U);
    p[32] = status[PQK_OFF_STATUS_RESPONSE_MODE];
    p[33] = status[PQK_OFF_STATUS_RESPONSE_POWER_STATE];
    p[34] = status[PQK_OFF_STATUS_RESPONSE_DIAGNOSTIC_STATE];
    p[35] = 0xFFU;
    memcpy(p + 36, status + 44, 4U);
    memcpy(p + 40, status + 40, 4U);
    memcpy(p + 44, status + 16, 4U);
    pqk_put_u32(p + 48, _link_error_count());
    link.telemetry_pending = 1U;
}

static uint8_t _link_send(pqk_frame_t *frame, pqk_link_write_t write, uint16_t reserve)
{
    if (link.tx_attempted != 0U)
    {
        return 0U;
    }
    link.tx_attempted = 1U;
    uint8_t hello = _link_command(frame) == PQK_CMD_HELLO;
    pqk_put_u32(frame->bytes + 16, hello != 0U ? 0U : link.sequence + 1U);
    pqk_put_u16(frame->bytes + frame->length - 2U, pqk_frame_crc16(frame->bytes + 2, frame->length - 4U));
    if (write == 0 || write(frame->bytes, frame->length, reserve) == 0U)
    {
        _link_stat_add(PQK_OFF_STATS_RESPONSE_TX_FULL / 4U, 1U);
        return 0U;
    }
    if (hello == 0U)
    {
        link.sequence++;
    }
    _link_stat_add(PQK_OFF_STATS_RESPONSE_TX_SUBMITTED / 4U, 1U);
    return 1U;
}

static uint8_t _link_send_cache(pqk_request_cache_t *cache, pqk_link_write_t write)
{
    if (cache->pending == 0U)
    {
        return 0U;
    }
    if (cache->bounded != 0U && (uint32_t)(link.now - cache->pending_tick) >= 50U)
    {
        cache->pending = 0U;
        _link_stat_add(PQK_OFF_STATS_RESPONSE_RESPONSE_OVERRUN / 4U, 1U);
        return 0U;
    }
    if (_link_send(&cache->response, write, 0U) != 0U)
    {
        cache->pending = 0U;
    }
    return 1U;
}

static void _link_send_next(pqk_link_write_t write)
{
    if (_link_send_cache(&link.urgent, write) != 0U)
    {
        return;
    }
    if (_link_send_cache(&link.hello, write) != 0U)
    {
        return;
    }
    if (_link_send_cache(&link.ordinary, write) != 0U)
    {
        return;
    }
    if (link.rejection_pending != 0U)
    {
        if (_link_send(&link.rejection, write, 0U) != 0U)
        {
            link.rejection_pending = 0U;
        }
        return;
    }
    if (link.event_count != 0U)
    {
        pqk_link_event_t event = link.events[0];
        memmove(link.events, link.events + 1, (--link.event_count) * sizeof(link.events[0]));
        pqk_frame_t frame;
        pqk_frame_encode(&frame, 3U, link.session, 0U, 0U, event.command, event.bytes, event.length);
        if ((event.bounded != 0U && (uint32_t)(link.now - event.tick) >= 50U) || _link_send(&frame, write, 286U) == 0U)
        {
            _link_stat_add(PQK_OFF_STATS_RESPONSE_EVENT_DROP / 4U, 1U);
        }
        return;
    }
    if (link.telemetry_pending != 0U)
    {
        pqk_frame_t frame;
        pqk_frame_encode(&frame, 4U, link.session, 0U, 0U, 0x0480U, link.telemetry, 52U);
        if (_link_send(&frame, write, 286U) != 0U)
        {
            pqk_put_u32(link.stream_status + 8, pqk_get_u32(link.stream_status + 8) + 1U);
        }
        else
        {
            _link_stat_add(PQK_OFF_STATS_RESPONSE_TELEMETRY_DROP / 4U, 1U);
            pqk_put_u32(link.stream_status + 12, pqk_get_u32(link.stream_status + 12) + 1U);
        }
        link.telemetry_pending = 0U;
        return;
    }
    if ((uint32_t)(link.now - link.error_window) >= 1000U)
    {
        link.error_window = link.now;
        link.error_sent = 0U;
    }
    pqk_error_event_t event;
    if (pqk_error_events_take(&event) != 0U)
    {
        if (link.error_sent >= link.error_rate)
        {
            _link_stat_add(PQK_OFF_STATS_RESPONSE_ERROR_DROP / 4U, 1U);
            return;
        }
        uint8_t payload[16] = { 1U, 0U };
        pqk_put_u32(payload + 4, event.tick);
        pqk_put_u16(payload + 8, event.code);
        pqk_put_u16(payload + 10, event.count);
        pqk_put_u32(payload + 12, event.parameter);
        pqk_frame_t frame;
        pqk_frame_encode(&frame, 6U, link.session, 0U, 0U, 0x0580U, payload, 16U);
        link.error_sent++;
        if (_link_send(&frame, write, 286U) == 0U)
        {
            _link_stat_add(PQK_OFF_STATS_RESPONSE_ERROR_DROP / 4U, 1U);
        }
    }
}

/**
 * @brief    Dispatch staged requests, complete services and attempt one frame.
 */
void pqk_link_poll(pqk_link_write_t write)
{
    /* Complete STOP frames in this bounded batch precede ordinary dispatch. */
    link.stop_batch = 0U;
    uint8_t count = link.inbox_count;
    link.inbox_count = 0U;
    for (uint8_t pass = 0U; pass < 2U; pass++)
    {
        if (pass == 1U && link.diagnostic_mode == 1U)
        {
            /* Urgent STOP must precede even a just-finished ordinary operation. */
            _link_complete();
        }
        for (uint8_t i = 0U; i < count; i++)
        {
            uint8_t urgent = _link_command(&link.inbox[i]) == PQK_CMD_STOP_ALL && link.inbox[i].bytes[5] == 1U;
            if ((pass == 0U && urgent != 0U) || (pass == 1U && urgent == 0U))
            {
                _link_route(&link.inbox[i]);
            }
        }
    }
    _link_complete();
    _link_cleanup();
    if (link.state == PQK_LINK_STATE_OPEN)
    {
        uint32_t signature = pqk_link_blockers() | ((uint32_t)link.diagnostic_state << 16) | ((uint32_t)(link.stream != 0U && link.stream_status[0] == 0U) << 20) | ((uint32_t)link.degraded << 24);
        if (link.signature_valid == 0U || signature != link.state_signature)
        {
            uint8_t body[12] = { 0 };
            memcpy(body + 8, link.observation.status + PQK_OFF_STATUS_RESPONSE_SNAPSHOT_GENERATION, 4U);
            _link_event(0x0180U, body, sizeof(body), 0U);
            link.state_signature = signature;
            link.signature_valid = 1U;
        }
    }
    pqk_error_events_filter(link.error_mask, link.error_rate != 0U);
    _link_stat_add(PQK_OFF_STATS_RESPONSE_ERROR_DROP / 4U, pqk_error_events_take_dropped());
    _link_sample();
    if (link.state != PQK_LINK_STATE_CLOSED || link.hello.pending != 0U || link.rejection_pending != 0U)
    {
        _link_send_next(write);
    }
    if (link.state == PQK_LINK_STATE_CLOSING && link.diagnostic_state == 0U && link.ordinary.pending == 0U && link.urgent.pending == 0U && link.event_count == 0U)
    {
        _link_close();
    }
}

/**
 * @brief    Revoke ownership and close the session without waiting for the host.
 */
void pqk_link_prepare_stop(uint16_t reason, pqk_link_write_t write)
{
    link.attach_active = 0U;
    _link_revoke(5U);
    _link_cleanup();
    _link_stream_stop(3U, 4U);
    if (link.state != PQK_LINK_STATE_CLOSED)
    {
        uint8_t payload[16] = { 0 };
        pqk_put_u32(payload, ++link.event_serial);
        pqk_put_u32(payload + 4, link.now);
        pqk_put_u16(payload + 8, reason);
        pqk_put_u32(payload + 12, link.wake_epoch);
        pqk_frame_t frame;
        pqk_frame_encode(&frame, 3U, link.session, 0U, 0U, 0x1080U, payload, 16U);
        if (_link_send(&frame, write, 0U) == 0U)
        {
            _link_stat_add(PQK_OFF_STATS_RESPONSE_EVENT_DROP / 4U, 1U);
        }
    }
    _link_close();
    link.wake_epoch++;
}

/**
 * @brief    Open one optional attachment window after an interactive recovery.
 */
void pqk_link_wake(uint8_t interactive)
{
#if PQK_S2_ATTACH_ENABLE
    if (interactive != 0U)
    {
        link.attach_active = 1U;
        link.attach_tick = link.now;
        link.attach_generation++;
    }
#else
    (void)interactive;
#endif
}

#ifdef PQK_TEST
/**
 * @brief    Inject software progression faults in native test builds only.
 */
void pqk_link_test_stall(uint8_t entering, uint8_t cleanup)
{
    link.stall_enter = entering;
    link.stall_cleanup = cleanup;
}

/**
 * @brief    Return native service storage size for test diagnostics.
 */
uint32_t pqk_link_test_size(void)
{
    return sizeof(link);
}
#endif
