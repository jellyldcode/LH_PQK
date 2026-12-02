/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-26                  Configure LSM6DSOE FIFO sampling.
 * 2026-12-02                  Samples leave in body axes; the revision is 4.
 */
#include "lsm6dsoe.h"
#include <stddef.h>
#include "drv_gpio.h"
#include "drv_i2c.h"
#include "steps.h"

#define BUS DRV_I2C_BUS1
#define ADDR_LOW 0x6AU
#define REG_FIFO_CTRL1 0x07U
#define REG_FIFO_CTRL2 0x08U
#define REG_FIFO_CTRL3 0x09U
#define REG_FIFO_CTRL4 0x0AU
#define REG_INT1_CTRL 0x0DU
#define REG_WHO_AM_I 0x0FU
#define REG_CTRL1_XL 0x10U
#define REG_CTRL2_G 0x11U
#define REG_CTRL3_C 0x12U
#define REG_FIFO_STATUS1 0x3AU
#define REG_FIFO_DATA_OUT_TAG 0x78U
#define WHO_AM_I_VALUE 0x6CU
#define FIFO_WATERMARK_WORDS 8U
#define FIFO_MAX_WORDS 8U
#define FIFO_WORD_BYTES 7U
#define FIFO_OVERRUN 0x40U
#define FIFO_DIFF_H_MASK 0x03U
#define FIFO_TAG_GYRO 0x01U
#define FIFO_TAG_ACCEL 0x02U
/* What the handshake gives as the IMU revision: this part, with the samples in body axes. 3 was
   this part with the samples in the axes of the chip, in firmware up to V0.0.22. */
#define REVISION 4U
#define WRITE(reg, value) { (reg), 0U, (value), 0U, 0U }
#define WRITE_WAIT(reg, value, ms) { (reg), 0U, (value), 0U, (ms) }
#define CHECK(reg, mask, value) { (reg), (mask), (value), 1U, 0U }
#define READ_WAIT(reg, ms) { (reg), 0U, 0U, 1U, (ms) }
#define ARRAY_SIZE(array) ((uint8_t)(sizeof(array) / sizeof((array)[0])))
#define START(tab) steps_start(&table, BUS, address, (tab), ARRAY_SIZE(tab))

typedef enum
{
    ST_PROBE,
    ST_INIT,
    ST_OFF,
    ST_COMPLETE,
    ST_ERROR
} lsm6dsoe_stage_t;

static const step_t probe_tab[] = { READ_WAIT(REG_WHO_AM_I, 1U) };
static const step_t init_tab[] = {
    CHECK(REG_WHO_AM_I, 0xFFU, WHO_AM_I_VALUE),
    WRITE_WAIT(REG_CTRL3_C, 0x01U, 1U), CHECK(REG_CTRL3_C, 0x01U, 0x00U),
    WRITE(REG_CTRL3_C, 0x44U), WRITE(REG_INT1_CTRL, 0x00U), WRITE(0x0EU, 0x00U),
    WRITE(0x13U, 0x08U), WRITE(0x14U, 0x00U), WRITE(0x15U, 0x00U),
    WRITE(0x16U, 0x00U), WRITE(0x17U, 0x00U), WRITE(0x18U, 0xE2U),
    WRITE(REG_FIFO_CTRL4, 0x00U), WRITE(REG_FIFO_CTRL3, 0x00U),
    WRITE(REG_FIFO_CTRL1, FIFO_WATERMARK_WORDS), WRITE(REG_FIFO_CTRL2, 0x00U),
    WRITE(REG_FIFO_CTRL3, 0x44U), WRITE(REG_CTRL1_XL, 0x4CU), WRITE(REG_CTRL2_G, 0x48U),
    WRITE(REG_INT1_CTRL, 0x08U), WRITE(REG_FIFO_CTRL4, 0x06U),
    CHECK(REG_CTRL1_XL, 0xFFU, 0x4CU), CHECK(REG_CTRL2_G, 0xFFU, 0x48U),
    CHECK(REG_CTRL3_C, 0xFFU, 0x44U), CHECK(0x13U, 0xFFU, 0x08U),
    CHECK(REG_INT1_CTRL, 0xFFU, 0x08U), CHECK(0x0EU, 0xFFU, 0x00U),
    CHECK(REG_FIFO_CTRL3, 0xFFU, 0x44U), CHECK(REG_FIFO_CTRL4, 0x07U, 0x06U),
    WRITE_WAIT(REG_FIFO_CTRL4, 0x06U, 70U),
};
static const step_t off_tab[] = {
    CHECK(REG_WHO_AM_I, 0xFFU, WHO_AM_I_VALUE),
    WRITE(REG_INT1_CTRL, 0x00U), WRITE(0x0EU, 0x00U), WRITE(REG_FIFO_CTRL4, 0x00U),
    WRITE(REG_CTRL1_XL, 0x00U), WRITE(REG_CTRL2_G, 0x00U),
    CHECK(REG_INT1_CTRL, 0xFFU, 0x00U), CHECK(0x0EU, 0xFFU, 0x00U),
    CHECK(REG_FIFO_CTRL4, 0x07U, 0x00U),
    CHECK(REG_CTRL1_XL, 0xFFU, 0x00U), CHECK(REG_CTRL2_G, 0xFFU, 0x00U),
};
static steps_t table;
static lsm6dsoe_stage_t stage;
static uint8_t address;
static uint8_t id;
static const uint8_t reg_status = REG_FIFO_STATUS1;
static const uint8_t reg_fifo = REG_FIFO_DATA_OUT_TAG;
static drv_i2c_xfer_t status_xfer;
static drv_i2c_xfer_t data_xfer;
static uint8_t status[2];
static uint8_t raw[FIFO_MAX_WORDS * FIFO_WORD_BYTES];
static uint8_t words;
static uint8_t word_index;
static uint8_t pair_count;
static bool have_accel;
static bool have_gyro;
static int16_t accel[3];
static int16_t gyro[3];
static uint8_t *sample_dst;
static bool fifo_more;
static volatile bool reading;
static lsm6dsoe_read_done_t read_done;

void lsm6dsoe_identify_start(void)
{
    address = ADDR_LOW;
    id = 0U;
    START(probe_tab);
    stage = ST_PROBE;
}

void lsm6dsoe_init_start(void)
{
    have_accel = false;
    have_gyro = false;
    START(init_tab);
    stage = ST_INIT;
}

void lsm6dsoe_off_start(void)
{
    have_accel = false;
    have_gyro = false;
    START(off_tab);
    stage = ST_OFF;
}

uint8_t lsm6dsoe_table_poll(void)
{
    uint8_t result;

    if (stage == ST_COMPLETE || stage == ST_ERROR)
    {
        return stage == ST_COMPLETE ? LSM6DSOE_OK : LSM6DSOE_FAIL;
    }
    result = steps_poll(&table);
    if (result == STEPS_BUSY)
    {
        return LSM6DSOE_BUSY;
    }
    if (result != STEPS_OK)
    {
        stage = ST_ERROR;
        return LSM6DSOE_FAIL;
    }
    if (stage == ST_PROBE)
    {
        if (table.rd != WHO_AM_I_VALUE)
        {
            stage = ST_ERROR;
            return LSM6DSOE_FAIL;
        }
        id = REVISION;
    }
    stage = ST_COMPLETE;
    return LSM6DSOE_OK;
}

uint8_t lsm6dsoe_revision(void)
{
    return id;
}

uint16_t lsm6dsoe_period_us(void)
{
    return id != 0U ? 9615U : 0U;
}

static int16_t _lsm6dsoe_s16(const uint8_t *p)
{
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Writes one vector of the chip as three counts in body axes, low byte first.

   Body axes are X towards the brush head, Z where the bristles point, and Y completing the
   right-handed set. The chip sits in the handle with its Y towards the head and its Z away from
   the bristles, so body X is chip Y, body Y is chip X and body Z is chip -Z. That is a half turn,
   not a mirror image: the angular rate goes the same way as the acceleration. Everything that
   reads a sample, the algorithms and the host alike, gets it in body axes. */
static void _lsm6dsoe_put_body(uint8_t *out, const int16_t *chip)
{
    const int16_t body[3] = {chip[1], chip[0], chip[2] == INT16_MIN ? INT16_MAX : (int16_t)-chip[2]};
    uint8_t j;

    for (j = 0U; j < 3U; j++)
    {
        out[2U * j] = (uint8_t)body[j];
        out[2U * j + 1U] = (uint8_t)((uint16_t)body[j] >> 8);
    }
}

static void _lsm6dsoe_process_data(void)
{
    uint8_t i;

    pair_count = 0U;
    for (i = 0U; i < words && pair_count < LSM6DSOE_BATCH_SAMPLES; i++)
    {
        const uint8_t *p = &raw[(uint16_t)i * FIFO_WORD_BYTES];
        uint8_t tag = (uint8_t)(p[0] >> 3);
        if (tag == FIFO_TAG_ACCEL)
        {
            accel[0] = _lsm6dsoe_s16(&p[1]);
            accel[1] = _lsm6dsoe_s16(&p[3]);
            accel[2] = _lsm6dsoe_s16(&p[5]);
            have_accel = true;
        }
        else if (tag == FIFO_TAG_GYRO)
        {
            gyro[0] = _lsm6dsoe_s16(&p[1]);
            gyro[1] = _lsm6dsoe_s16(&p[3]);
            gyro[2] = _lsm6dsoe_s16(&p[5]);
            have_gyro = true;
        }
        if (have_accel && have_gyro)
        {
            uint8_t *out = &sample_dst[(uint16_t)pair_count * LSM6DSOE_SAMPLE_BYTES];

            _lsm6dsoe_put_body(&out[0], accel);
            _lsm6dsoe_put_body(&out[6], gyro);
            pair_count++;
            have_accel = false;
            have_gyro = false;
        }
    }
    read_done(pair_count != 0U ? LSM6DSOE_SAMPLE : LSM6DSOE_NOT_READY, pair_count, fifo_more);
}

static void _lsm6dsoe_word_done(bool ok)
{
    if (!ok)
    {
        reading = false;
        read_done(LSM6DSOE_BUS_FAIL, 0U, false);
        return;
    }
    word_index++;
    if (word_index < words)
    {
        data_xfer.r = &raw[(uint16_t)word_index * FIFO_WORD_BYTES];
        if (drv_i2c_start(BUS, &data_xfer, true))
        {
            return;
        }
        reading = false;
        read_done(LSM6DSOE_BUS_FAIL, 0U, false);
        return;
    }
    reading = false;
    _lsm6dsoe_process_data();
}

static void _lsm6dsoe_status_done(bool ok)
{
    uint16_t n;

    if (!ok || (status[1] & FIFO_OVERRUN) != 0U)
    {
        reading = false;
        read_done(LSM6DSOE_BUS_FAIL, 0U, false);
        return;
    }
    n = (uint16_t)status[0] | ((uint16_t)(status[1] & FIFO_DIFF_H_MASK) << 8);
    if (n == 0U)
    {
        reading = false;
        read_done(LSM6DSOE_NOT_READY, 0U, false);
        return;
    }
    fifo_more = n > FIFO_MAX_WORDS;
    words = (uint8_t)(fifo_more ? FIFO_MAX_WORDS : n);
    word_index = 0U;
    data_xfer.rlen = FIFO_WORD_BYTES;
    data_xfer.r = raw;
    data_xfer.done = _lsm6dsoe_word_done;
    if (!drv_i2c_start(BUS, &data_xfer, true))
    {
        reading = false;
        read_done(LSM6DSOE_BUS_FAIL, 0U, false);
    }
}

bool lsm6dsoe_read(uint8_t *dst, lsm6dsoe_read_done_t done)
{
    if (reading)
    {
        return false;
    }
    sample_dst = dst;
    read_done = done;
    status_xfer.addr = address;
    status_xfer.wlen = 1U;
    status_xfer.rlen = sizeof(status);
    status_xfer.w = &reg_status;
    status_xfer.r = status;
    status_xfer.done = _lsm6dsoe_status_done;
    data_xfer.addr = address;
    data_xfer.wlen = 1U;
    data_xfer.w = &reg_fifo;
    data_xfer.r = raw;
    data_xfer.done = _lsm6dsoe_word_done;
    reading = drv_i2c_start(BUS, &status_xfer, true);
    return reading;
}

void lsm6dsoe_drdy_enable(bool on)
{
    drv_gpio_imu_int_enable(on);
}

bool lsm6dsoe_drdy_high(void)
{
    return drv_gpio_imu_int_high();
}
