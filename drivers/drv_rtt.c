/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                  Add the binary RTT channel adapter.
 */
#include "drv_rtt.h"
#include "SEGGER_RTT.h"

#define DRV_RTT_READ_SIZE 32U

static pqk_frame_decoder_t decoder;
static uint32_t tx_dropped;

void drv_rtt_init(void)
{
    pqk_frame_decoder_init(&decoder);
    tx_dropped = 0U;
    SEGGER_RTT_Init();
}

void drv_rtt_poll(uint32_t now, pqk_frame_callback_t callback, void *context)
{
    uint8_t bytes[DRV_RTT_READ_SIZE];
    unsigned count = SEGGER_RTT_Read(0U, bytes, sizeof(bytes));
    if (count != 0U)
    {
        uint8_t dispatched = pqk_frame_decoder_feed(&decoder, bytes, (uint16_t)count, now, callback, context);
        (void)dispatched;
    }
    pqk_frame_decoder_expire(&decoder, now);
}

uint8_t drv_rtt_write_frame(const uint8_t *frame, uint16_t length)
{
    if (length == 0U || length > PQK_FRAME_MAX_SIZE)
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

uint32_t drv_rtt_rx_dropped(void)
{
    return decoder.invalid_count + decoder.timeout_count;
}

uint32_t drv_rtt_tx_dropped(void)
{
    return tx_dropped;
}
