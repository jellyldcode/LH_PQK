/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-02                  The capability container in block 0 is checked and written when missing.
 */
#include "gt6699.h"
#include "drv_gpio.h"
#include "drv_i2c.h"
#include "sensor_power.h"
#include "py32f4xx_hal.h"
#include <string.h>

#define GT6699_FIELD_MS 50U
#define GT6699_RETRY_MS 1000U
/* Provisional EEPROM programming guard time. */
#define GT6699_WRITE_MS 11U /* Leave at least 10 ms after tick quantization. */
#define GT6699_CC_BLOCK 0U
#define GT6699_CC_AT 12U
#define GT6699_CC_HEAD 0xAAU

/* Block 0 ends with the capability container, by which a phone takes the tag for an NDEF tag: NDEF
   mapping 1.0, 0xE0 * 8 = 1792 bytes of data, read and write open. The vendor demo writes it with
   GT6699_CC_HEAD in the first byte of the block, which it calls a magic code, and the bytes between
   as they were read. GT6699_CC_HEAD is the bus address shifted left by one: no other value goes there. */
static const uint8_t cc[] = {0xE1U, 0x10U, 0xE0U, 0x00U};

static bool probing;
static bool ready;
static bool failed;
static bool field;
static bool requested;
static bool writing;
static bool discard;
static bool probe_sent;
static bool cooling;
static bool cc_request; /* The request reads block 0 and goes on to write it if the container is not there. */
static uint8_t result;
static uint32_t last_probe;
static uint32_t write_at;
static uint8_t tx[1U + GT6699_BLOCK_SIZE];
static uint8_t rx[GT6699_BLOCK_SIZE];
static drv_i2c_xfer_t xfer = {.addr = 0x55U, .w = tx, .r = rx};

void gt6699_probe(bool on)
{
    probing = on;
    if (!on)
    {
        ready = false;
        failed = false;
        probe_sent = false;
        if (!requested && xfer.state != DRV_I2C_IDLE)
        {
            discard = true;
        }
    }
}

bool gt6699_block_start(uint8_t block, const uint8_t *data)
{
    if (requested || cooling || xfer.state != DRV_I2C_IDLE || (data != NULL && (block < 1U || block > 0x70U)))
    {
        return false;
    }
    tx[0] = block;
    writing = data != NULL;
    if (writing)
    {
        memcpy(&tx[1], data, GT6699_BLOCK_SIZE);
    }
    result = 0U;
    requested = true;
    discard = false;
    cc_request = false;
    sensor_power_request(SENSOR_POWER_NFC, true);
    return true;
}

bool gt6699_cc_start(void)
{
    if (!gt6699_block_start(GT6699_CC_BLOCK, NULL))
    {
        return false;
    }
    cc_request = true;
    return true;
}

static void _gt6699_finish(bool ok)
{
    if (!discard)
    {
        ready = ok;
        failed = !ok;
    }
    if (requested)
    {
        result = !discard && ok ? 1U : 2U;
        requested = false;
        sensor_power_request(SENSOR_POWER_NFC, false);
    }
    discard = false;
}

void gt6699_block_cancel(void)
{
    if (requested)
    {
        discard = true;
        if (!cooling && xfer.state == DRV_I2C_IDLE)
        {
            _gt6699_finish(false);
        }
    }
}

void gt6699_task(void)
{
    uint32_t edge_at = drv_gpio_nfc_edge();
    uint32_t now = HAL_GetTick();
    uint8_t state = xfer.state;
    bool pin_field;

    if (!sensor_power_ready())
    {
        field = false;
        ready = false;
        failed = false;
        probe_sent = false;
    }
    else if ((uint32_t)(now - edge_at) >= GT6699_FIELD_MS)
    {
        pin_field = drv_gpio_nfc_field();
        if (edge_at == drv_gpio_nfc_edge())
        {
            field = pin_field;
        }
    }
    if (state == DRV_I2C_BUSY)
    {
        return;
    }
    if (state != DRV_I2C_IDLE)
    {
        xfer.state = DRV_I2C_IDLE;
        if (requested && writing)
        {
            result = state == DRV_I2C_OK ? 1U : 2U;
            write_at = now;
            cooling = true;
        }
        else if (requested && cc_request && !discard && state == DRV_I2C_OK && memcmp(&rx[GT6699_CC_AT], cc, sizeof(cc)) != 0)
        {
            /* The container is not there: the request goes on as a write of the block. */
            tx[1] = GT6699_CC_HEAD;
            memcpy(&tx[2], &rx[1], GT6699_CC_AT - 1U);
            memcpy(&tx[1U + GT6699_CC_AT], cc, sizeof(cc));
            writing = true;
        }
        else
        {
            _gt6699_finish(state == DRV_I2C_OK);
        }
    }
    if (cooling)
    {
        if ((uint32_t)(now - write_at) >= GT6699_WRITE_MS)
        {
            cooling = false;
            _gt6699_finish(result == 1U);
        }
        return;
    }
    if (!sensor_power_ready())
    {
        return;
    }
    if (requested)
    {
        xfer.wlen = writing ? sizeof(tx) : 1U;
        xfer.rlen = writing ? 0U : sizeof(rx);
        (void)drv_i2c_start(DRV_I2C_BUS2, &xfer, false);
    }
    else if (probing && !ready && (!probe_sent || (uint32_t)(now - last_probe) >= GT6699_RETRY_MS))
    {
        /* Read a user block without changing the EEPROM. */
        tx[0] = 1U;
        xfer.wlen = 1U;
        xfer.rlen = sizeof(rx);
        if (drv_i2c_start(DRV_I2C_BUS2, &xfer, false))
        {
            probe_sent = true;
            last_probe = now;
        }
    }
}

bool gt6699_ready(void)
{
    return ready;
}

bool gt6699_failed(void)
{
    return failed;
}

bool gt6699_field(void)
{
    return field;
}

uint8_t gt6699_block_result(uint8_t data[GT6699_BLOCK_SIZE])
{
    if (requested)
    {
        return 0U;
    }
    if (result == 1U && !writing && data != NULL)
    {
        memcpy(data, rx, sizeof(rx));
    }
    return result;
}
