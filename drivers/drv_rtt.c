/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add the binary RTT channel adapter.
 */
#include "drv_rtt.h"
#include "SEGGER_RTT.h"

#define DRV_RTT_READ_SIZE PQK_FRAME_RX_BUDGET

static pqk_frame_decoder_t decoder;
static uint32_t tx_dropped;
static uint32_t discard_remaining;

/**
 * @brief    Initialize the single binary channel once at cold startup.
 */
void drv_rtt_init(void)
{
    pqk_frame_decoder_init(&decoder);
    tx_dropped = 0U;
    discard_remaining = 0U;
    SEGGER_RTT_Init();
}

/**
 * @brief    Snapshot old Down bytes and release the receive candidate.
 */
void drv_rtt_reset_rx(void)
{
    decoder.length = 0U;
    decoder.candidate_tick = 0U;
    decoder.last_byte_tick = 0U;
    discard_remaining = SEGGER_RTT_HasData(0U);
}

/**
 * @brief    Read the decoder statistics without changing ownership.
 */
const pqk_frame_decoder_t *drv_rtt_decoder(void)
{
    return &decoder;
}

/**
 * @brief    Consume at most one bounded Down chunk without blocking.
 */
void drv_rtt_poll(uint32_t now, pqk_frame_callback_t callback, void *context)
{
    uint8_t bytes[DRV_RTT_READ_SIZE];
    if (discard_remaining != 0U)
    {
        unsigned limit = discard_remaining < sizeof(bytes) ? discard_remaining : sizeof(bytes);
        unsigned discarded = SEGGER_RTT_Read(0U, bytes, limit);
        discard_remaining -= discarded;
        return;
    }
    unsigned count = SEGGER_RTT_Read(0U, bytes, sizeof(bytes));
    (void)pqk_frame_decoder_feed(&decoder, bytes, (uint16_t)count, now, callback, context);
}

/**
 * @brief    Attempt a complete frame while preserving the requested control space.
 */
uint8_t drv_rtt_submit(const uint8_t *frame, uint16_t length, uint16_t reserve)
{
    if (length == 0U || length > PQK_FRAME_MAX_SIZE || SEGGER_RTT_GetAvailWriteSpace(0U) < (unsigned)length + reserve)
    {
        tx_dropped++;
        return 0U;
    }
    if (SEGGER_RTT_WriteSkipNoLock(0U, frame, length) != 1U)
    {
        tx_dropped++;
        return 0U;
    }
    return 1U;
}

/**
 * @brief    Attempt one complete control frame without blocking.
 */
uint8_t drv_rtt_write_frame(const uint8_t *frame, uint16_t length)
{
    return drv_rtt_submit(frame, length, 0U);
}

/**
 * @brief    Read cumulative invalid and expired candidate counts.
 */
uint32_t drv_rtt_rx_dropped(void)
{
    return decoder.invalid_count + decoder.timeout_count;
}

/**
 * @brief    Read cumulative unsuccessful frame submission attempts.
 */
uint32_t drv_rtt_tx_dropped(void)
{
    return tx_dropped;
}
