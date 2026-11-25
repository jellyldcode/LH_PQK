/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  Add SH5001 identification and FIFO sampling.
 */
#include "sh5001.h"
#include <stddef.h>
#include "drv_gpio.h"
#include "drv_i2c.h"
#include "steps.h"

#define BUS          DRV_I2C_BUS1
#define ADDR_HIGH    0x37U
#define ADDR_LOW     0x36U
#define REG_ID       0x1FU
#define REG_OSC      0xDAU
#define REG_CF       0xC4U
#define REG_INT_EN_L 0x40U
#define REG_INT_EN_H 0x41U
#define REG_INT_CONF 0x42U
#define REG_INT_MAP  0x67U
#define REG_FIFO     0x35U
#define FIFO_MODE    0x01U
#define FIFO_WTM_INT 0x08U
#define FIFO_FULL    0x20U
#define FIFO_COUNT_H 0x0FU
#define FIFO_WTM     (SH5001_BATCH_SAMPLES * SH5001_SAMPLE_BYTES)
#define REV_O1       1U
#define REV_O2       2U

#define WRITE(reg, value)                { (reg), 0U, (value), 0U, 0U }
#define WRITE_WAIT(reg, value, ms)       { (reg), 0U, (value), 0U, (ms) }
#define UPDATE(reg, keep, value)         { (reg), (keep), (value), 0U, 0U }
#define CHECK(reg, mask, value)          { (reg), (mask), (value), 1U, 0U }
#define READ(reg)                        CHECK((reg), 0U, 0U)
#define READ_WAIT(reg, ms)               { (reg), 0U, 0U, 1U, (ms) }
#define ARRAY_SIZE(array)                ((uint8_t)(sizeof(array) / sizeof((array)[0])))
#define START(tab)                       steps_start(&table, BUS, address, (tab), ARRAY_SIZE(tab))

typedef enum
{
    ST_PROBE,
    ST_REVISION,
    ST_RESET,
    ST_DRIVE,
    ST_CONFIG,
    ST_CF_CHECK,
    ST_CF_READ,
    ST_CF_WRITE,
    ST_FINISH,
    ST_COMPLETE,
    ST_ERROR
} sh5001_stage_t;

static const step_t probe_tab[] = { READ_WAIT(REG_ID, 20U) };
static const step_t revision_tab[] = { READ(REG_OSC) };

/* Retain the reset and analog recovery sequence from the SH5001 configuration. */
static const step_t reset_tab[] = {
    WRITE(REG_INT_EN_L, 0U), WRITE(REG_INT_EN_H, 0U), WRITE(REG_FIFO, 0U),
    WRITE(0x2BU, 0x01U), WRITE_WAIT(0x00U, 0x73U, 100U),
    WRITE_WAIT(0x2BU, 0x01U, 2U), WRITE_WAIT(0x2BU, 0x00U, 1U),
    WRITE(0x30U, 0x08U), WRITE(0xD2U, 0x00U), WRITE(0xD1U, 0x6BU),
    WRITE_WAIT(0xD5U, 0x02U, 5U), WRITE_WAIT(0xD1U, 0x68U, 2U),
    WRITE(0xD5U, 0x00U), WRITE_WAIT(0x30U, 0x00U, 50U), READ(0xDEU),
};

static step_t drive_tab[] = {
    WRITE_WAIT(0xDEU, 0U, 5U), WRITE_WAIT(0xDEU, 0U, 5U), WRITE_WAIT(0xDEU, 0U, 5U),
    WRITE(0xCDU, 0x12U), WRITE(0xCEU, 0x12U), WRITE_WAIT(0xCFU, 0x12U, 1U),
    WRITE(0xCDU, 0x02U), WRITE(0xCEU, 0x02U), WRITE_WAIT(0xCFU, 0x02U, 200U),
    WRITE(0x30U, 0x08U), WRITE_WAIT(0xD8U, 0xE0U, 5U),
    WRITE(0xD8U, 0x00U), WRITE(0x30U, 0x00U),
};

static const step_t config_tab[] = {
    UPDATE(0x20U, 0xFCU, 0x03U), UPDATE(0x21U, 0x80U, 0x23U), UPDATE(0x22U, 0xF0U, 0U),
    UPDATE(0x23U, 0x7CU, 0x03U), UPDATE(0x24U, 0x80U, 0x53U), UPDATE(0x25U, 0xF0U, 0U),
    UPDATE(0x20U, 0xFEU, 0U), UPDATE(0x20U, 0xFEU, 1U),
    UPDATE(0x23U, 0xFEU, 0U), UPDATE(0x23U, 0xFEU, 1U), UPDATE(0x28U, 0xF8U, 0x07U),
    READ(REG_CF),
};

static const step_t osc_tab[] = { UPDATE(REG_OSC, 0xF8U, 0x07U) };
static const uint8_t cf_regs[] = { 0x8CU, 0x8DU, 0x8EU, 0x8FU, 0x98U, 0x99U, 0x9AU, 0x9BU, 0xA4U, 0xA5U, 0xA6U, 0xA7U };
static uint8_t cf_data[sizeof(cf_regs)];
static step_t cf_write_tab[sizeof(cf_regs) + 3U];
static step_t cf_read_step;
static uint8_t cf_index;

static const step_t finish_tab[] = {
    WRITE(REG_INT_EN_L, 0U), WRITE(REG_INT_EN_H, 0U), WRITE(REG_INT_CONF, 0x05U),
    UPDATE(REG_INT_MAP, 0xF1U, 0U),
    CHECK(0x21U, 0x7FU, 0x23U), CHECK(0x24U, 0x7FU, 0x53U), READ_WAIT(REG_ID, 20U),
    WRITE(REG_FIFO, 0U), WRITE(0x36U, FIFO_WTM), WRITE(0x37U, 0U),
    WRITE(0x38U, 0x3FU), WRITE(0x39U, 0U), READ(0x17U),
    WRITE(REG_INT_EN_H, FIFO_WTM_INT), WRITE(REG_FIFO, FIFO_MODE),
    CHECK(REG_INT_EN_H, 0x1FU, FIFO_WTM_INT), CHECK(REG_FIFO, 0x03U, FIFO_MODE),
};

#define OFF_FIRST WRITE(REG_INT_EN_L, 0U), WRITE(REG_INT_EN_H, 0U), WRITE(REG_FIFO, 0U)
#define OFF_LAST  WRITE(REG_INT_CONF, 0x05U), UPDATE(REG_INT_MAP, 0xF1U, 0U), CHECK(REG_INT_EN_H, 0x1FU, 0U)

static const step_t off_o1_tab[] = {
    OFF_FIRST, WRITE(0x30U, 0x08U), WRITE(0x20U, 0xA1U), WRITE(0x2BU, 0x01U),
    WRITE(0xBDU, 0x0EU), WRITE(0xD9U, 0x98U), WRITE(0xD1U, 0x6BU), WRITE(0xD4U, 0xF1U),
    WRITE(0xD5U, 0xFEU), WRITE(0xD6U, 0xFFU), WRITE(0xD7U, 0xFCU), WRITE(0xD8U, 0xE2U), OFF_LAST,
};

static const step_t off_o2_tab[] = {
    OFF_FIRST, WRITE(0x20U, 0xA5U), WRITE(0x30U, 0x08U), WRITE(0x2BU, 0x01U),
    WRITE(0xBDU, 0x0EU), WRITE(0xD1U, 0x6BU), WRITE(0xD4U, 0xF1U), WRITE(0xD5U, 0xFEU),
    WRITE(0xD6U, 0xFFU), WRITE(0xD7U, 0xFCU), WRITE(0xD8U, 0xE2U), WRITE(0xD9U, 0x98U),
    WRITE(0x69U, 0x0CU), WRITE(0x74U, 0x0CU), WRITE(0x80U, 0x0CU), OFF_LAST,
};

static steps_t table;
static sh5001_stage_t stage;
static uint8_t address;
static uint8_t revision;
static const uint8_t reg_status = 0x17U;
static const uint8_t reg_data = 0x1DU;
static drv_i2c_xfer_t status_xfer;
static drv_i2c_xfer_t data_xfer;
static uint8_t status[6];
static uint8_t batch_size;
static bool fifo_more;
static volatile bool reading;
static sh5001_read_done_t read_done;

static bool _sh5001_id_valid(uint8_t id)
{
    return id == 0xA1U || id == 0xA2U;
}

static void _sh5001_cf_read(void)
{
    cf_read_step.reg = cf_regs[cf_index];
    cf_read_step.verify = 1U;
    steps_start(&table, BUS, address, &cf_read_step, 1U);
}

static bool _sh5001_cf_prepare(void)
{
    static const int16_t scale[] = { 1693, 588, 1693, 585, 1679, 590 };
    static const int16_t offset[] = { 0, -91, 0, -313, 0, -143 };
    uint8_t i;

    for (i = 0U; i < ARRAY_SIZE(scale); i++)
    {
        uint8_t lo = (uint8_t)(2U * i);
        int32_t raw = (int16_t)((uint16_t)cf_data[lo] | ((uint16_t)cf_data[lo + 1U] << 8));
        int32_t adjusted = (raw * scale[i] + (int32_t)offset[i] * 1000) / 1000;

        if (adjusted < INT16_MIN || adjusted > INT16_MAX)
        {
            return false;
        }
        cf_write_tab[lo].reg = cf_regs[lo];
        cf_write_tab[lo].value = (uint8_t)adjusted;
        cf_write_tab[lo + 1U].reg = cf_regs[lo + 1U];
        cf_write_tab[lo + 1U].value = (uint8_t)((uint16_t)adjusted >> 8);
    }
    for (i = 0U; i < 3U; i++)
    {
        cf_write_tab[sizeof(cf_regs) + i].reg = (uint8_t)(REG_CF + i);
        cf_write_tab[sizeof(cf_regs) + i].value = 0x04U;
    }
    return true;
}

static void _sh5001_advance(void)
{
    switch (stage)
    {
    case ST_PROBE:
        START(revision_tab);
        stage = ST_REVISION;
        break;
    case ST_REVISION:
        revision = (table.rd & 0x07U) == 0x07U ? REV_O2 : REV_O1;
        stage = ST_COMPLETE;
        break;
    case ST_RESET:
        drive_tab[0].value = (uint8_t)(table.rd & 0xC7U);
        drive_tab[1].value = (uint8_t)(table.rd | 0x38U);
        drive_tab[2].value = table.rd;
        START(drive_tab);
        stage = ST_DRIVE;
        break;
    case ST_DRIVE:
        if (revision == REV_O1)
        {
            START(osc_tab);
            stage = ST_CONFIG;
            break;
        }
        /* Fall through. */
    case ST_CONFIG:
        START(config_tab);
        stage = ST_CF_CHECK;
        break;
    case ST_CF_CHECK:
        if (table.rd == 0x06U)
        {
            cf_index = 0U;
            _sh5001_cf_read();
            stage = ST_CF_READ;
            break;
        }
        START(finish_tab);
        stage = ST_FINISH;
        break;
    case ST_CF_READ:
        cf_data[cf_index++] = table.rd;
        if (cf_index < ARRAY_SIZE(cf_regs))
        {
            _sh5001_cf_read();
        }
        else if (_sh5001_cf_prepare())
        {
            START(cf_write_tab);
            stage = ST_CF_WRITE;
        }
        else
        {
            stage = ST_ERROR;
        }
        break;
    case ST_CF_WRITE:
        START(finish_tab);
        stage = ST_FINISH;
        break;
    case ST_FINISH:
        stage = ST_COMPLETE;
        break;
    default:
        stage = ST_ERROR;
        break;
    }
}

/** @brief Start probing the two SH5001 addresses. */
void sh5001_identify_start(void)
{
    address = ADDR_HIGH;
    revision = 0U;
    START(probe_tab);
    stage = ST_PROBE;
}

/** @brief Start configuring normal sampling. */
void sh5001_init_start(void)
{
    START(reset_tab);
    stage = ST_RESET;
}

/** @brief Start the power-down sequence for the detected revision. */
void sh5001_off_start(void)
{
    if (revision == REV_O1)
    {
        START(off_o1_tab);
    }
    else if (revision == REV_O2)
    {
        START(off_o2_tab);
    }
    else
    {
        stage = ST_ERROR;
        return;
    }
    stage = ST_FINISH;
}

/** @brief Advance the active register sequence. */
uint8_t sh5001_table_poll(void)
{
    uint8_t result;

    if (stage == ST_COMPLETE || stage == ST_ERROR)
    {
        return stage == ST_COMPLETE ? SH5001_OK : SH5001_FAIL;
    }
    result = steps_poll(&table);
    if (result == STEPS_BUSY)
    {
        return SH5001_BUSY;
    }
    if (stage == ST_PROBE && (result != STEPS_OK || !_sh5001_id_valid(table.rd)))
    {
        if (address == ADDR_HIGH)
        {
            address = ADDR_LOW;
            START(probe_tab);
            return SH5001_BUSY;
        }
        stage = ST_ERROR;
        return SH5001_FAIL;
    }
    if (result != STEPS_OK)
    {
        stage = ST_ERROR;
        return SH5001_FAIL;
    }
    _sh5001_advance();
    if (stage == ST_COMPLETE)
    {
        return SH5001_OK;
    }
    return stage == ST_ERROR ? SH5001_FAIL : SH5001_BUSY;
}

/** @brief Get the detected SH5001 revision. */
uint8_t sh5001_revision(void)
{
    return revision;
}

/** @brief Get the nominal sampling period in microseconds. */
uint16_t sh5001_period_us(void)
{
    if (revision == REV_O1)
    {
        return 8000U;
    }
    return revision == REV_O2 ? 9091U : 0U;
}

static void _sh5001_read_end(uint8_t result, uint8_t samples)
{
    reading = false;
    read_done(result, samples, result == SH5001_SAMPLE && fifo_more);
}

static void _sh5001_data_done(bool ok)
{
    _sh5001_read_end(ok ? SH5001_SAMPLE : SH5001_BUS_FAIL, ok ? batch_size : 0U);
}

static void _sh5001_status_done(bool ok)
{
    uint16_t bytes;

    if (!ok || (status[5] & FIFO_FULL) != 0U)
    {
        _sh5001_read_end(SH5001_BUS_FAIL, 0U);
        return;
    }

    /* 0x17 acknowledges INT1. FIFO count is at 0x1B and 0x1C. */
    bytes = (uint16_t)status[4] | (uint16_t)((status[5] & FIFO_COUNT_H) << 8);
    bytes -= bytes % SH5001_SAMPLE_BYTES;
    if (bytes == 0U)
    {
        _sh5001_read_end(SH5001_NOT_READY, 0U);
        return;
    }
    /* Consume at most the caller's buffer size, always at a sample boundary. */
    fifo_more = bytes > FIFO_WTM;
    if (fifo_more)
    {
        bytes = FIFO_WTM;
    }
    batch_size = (uint8_t)(bytes / SH5001_SAMPLE_BYTES);
    data_xfer.rlen = (uint8_t)bytes;
    if (!drv_i2c_start(BUS, &data_xfer, true))
    {
        _sh5001_read_end(SH5001_BUS_FAIL, 0U);
    }
}

/** @brief Queue a FIFO read of up to SH5001_BATCH_SAMPLES samples into dst. */
bool sh5001_read(uint8_t *dst, sh5001_read_done_t done)
{
    if (reading)
    {
        return false;
    }
    status_xfer.addr = address;
    status_xfer.wlen = 1U;
    status_xfer.rlen = sizeof(status);
    status_xfer.w = &reg_status;
    status_xfer.r = status;
    status_xfer.done = _sh5001_status_done;

    data_xfer.addr = address;
    data_xfer.wlen = 1U;
    data_xfer.w = &reg_data;
    data_xfer.r = dst;
    data_xfer.done = _sh5001_data_done;

    read_done = done;
    reading = true;
    if (!drv_i2c_start(BUS, &status_xfer, true))
    {
        reading = false;
        return false;
    }
    return true;
}

/** @brief Enable or disable the MCU interrupt for the SH5001 INT1 output. */
void sh5001_drdy_enable(bool on)
{
    drv_gpio_imu_int_enable(on);
}

/** @brief Read the SH5001 INT1 pin level. */
bool sh5001_drdy_high(void)
{
    return drv_gpio_imu_int_high();
}
