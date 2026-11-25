#include "lsm6dsoe.h"
#include <stddef.h>
#include "drv_gpio.h"
#include "drv_i2c.h"
#include "steps.h"

#define BUS  DRV_I2C_BUS1
#define ADDR 0x6AU /* Expected address with SA0 low. */

#define REG_INT1_CTRL 0x0DU
#define REG_INT2_CTRL 0x0EU
#define REG_WHO_AM_I  0x0FU
#define REG_CTRL1_XL  0x10U
#define REG_CTRL2_G   0x11U
#define REG_CTRL3_C   0x12U
#define REG_CTRL4_C   0x13U
#define REG_CTRL5_C   0x14U
#define REG_CTRL6_C   0x15U
#define REG_CTRL7_G   0x16U
#define REG_CTRL8_XL  0x17U
#define REG_CTRL9_XL  0x18U
#define REG_STATUS    0x1EU
#define REG_OUTX_L_G  0x22U

#define WHO_AM_I     0x6CU
#define STATUS_READY 0x03U /* bit0 加速度就绪，bit1 角速度就绪 */

/* 步骤表的两种步骤：直接写、校验。LSM6DSOE 不用读出合并 */
#define WRITE(reg, value)                { (reg), 0x00U, (value), 0U, 0U }
#define WRITE_WAIT(reg, value, ms)       { (reg), 0x00U, (value), 0U, (ms) }
#define CHECK(reg, mask, value)          { (reg), (mask), (value), 1U, 0U }
#define CHECK_WAIT(reg, mask, value, ms) { (reg), (mask), (value), 1U, (ms) }

/* lsm6dsoe_table_poll() 把执行器的结果原样返回 */
typedef char result_check[(LSM6DSOE_BUSY == STEPS_BUSY && LSM6DSOE_OK == STEPS_OK && LSM6DSOE_FAIL == STEPS_FAIL) ? 1 : -1];

static const step_t identify_tab[] = {
    CHECK(REG_WHO_AM_I, 0xFFU, WHO_AM_I),
};

/* 冷启动和从关断恢复都走这一张表，不依赖器件里还留着的旧配置 */
static const step_t init_tab[] = {
    CHECK(REG_WHO_AM_I, 0xFFU, WHO_AM_I),

    /* 软复位。手册给的复位时间是 50 µs，等 1 ms 后这一位必须已经回到 0 */
    WRITE_WAIT(REG_CTRL3_C, 0x01U, 1U),
    CHECK(REG_CTRL3_C, 0x01U, 0x00U),

    WRITE(REG_CTRL3_C, 0x44U),  /* 块更新，连续读时地址递增 */
    WRITE(REG_CTRL4_C, 0x08U),  /* 滤波器建立完成之前，数据就绪不出现在引脚上 */
    WRITE(REG_CTRL9_XL, 0x02U), /* 仅关闭 I3C */
    WRITE(REG_CTRL8_XL, 0x00U), /* 滤波链：加速度第一级低通，高通关闭 */
    WRITE(REG_CTRL5_C, 0x00U),  /* 超低功耗和自检都不用 */
    WRITE(REG_CTRL6_C, 0x00U),  /* 加速度高性能 */
    WRITE(REG_CTRL7_G, 0x00U),  /* 角速度高性能，高通关闭 */

    /* 模式位在 ODR 之前写完；写 ODR 期间两路中断都关着 */
    WRITE(REG_INT1_CTRL, 0x00U),
    WRITE(REG_INT2_CTRL, 0x00U),
    WRITE(REG_CTRL1_XL, 0x4CU),  /* 104 Hz，±8 g */
    WRITE(REG_CTRL2_G, 0x48U),   /* 104 Hz，±1000 °/s */
    WRITE(REG_INT1_CTRL, 0x03U), /* 加速度、角速度数据就绪相或后从 INT1 输出 */

    /* 读回。70 ms 是角速度从下电到高性能的最长开启时间，
       从两个 ODR 写完算起；放在最后一步，读回占的时间只会让它更长 */
    CHECK(REG_CTRL1_XL, 0xFFU, 0x4CU),
    CHECK(REG_CTRL2_G, 0xFFU, 0x48U),
    CHECK(REG_CTRL3_C, 0xFFU, 0x44U),
    CHECK(REG_CTRL4_C, 0xFFU, 0x08U),
    CHECK(REG_INT1_CTRL, 0xFFU, 0x03U),
    CHECK(REG_INT2_CTRL, 0xFFU, 0x00U),
    CHECK(REG_CTRL5_C, 0xFFU, 0x00U),
    CHECK(REG_CTRL6_C, 0xFFU, 0x00U),
    CHECK(REG_CTRL8_XL, 0xFFU, 0x00U),
    CHECK(REG_CTRL9_XL, 0xFFU, 0x02U),
    CHECK_WAIT(REG_CTRL7_G, 0xFFU, 0x00U, 70U),
};

/* 先关中断再清 ODR，INT1 回到低电平。开头的识别保证不往别的器件里写 */
static const step_t off_tab[] = {
    CHECK(REG_WHO_AM_I, 0xFFU, WHO_AM_I),
    WRITE(REG_INT1_CTRL, 0x00U),
    WRITE(REG_INT2_CTRL, 0x00U),
    WRITE(REG_CTRL1_XL, 0x00U),
    WRITE(REG_CTRL2_G, 0x00U),
    CHECK(REG_INT1_CTRL, 0xFFU, 0x00U),
    CHECK(REG_INT2_CTRL, 0xFFU, 0x00U),
    CHECK(REG_CTRL1_XL, 0xFFU, 0x00U),
    CHECK(REG_CTRL2_G, 0xFFU, 0x00U),
};

static steps_t table;

/* 一次读取用的两个事务：状态 1 字节走事件中断，数据 12 字节走 DMA */
static const uint8_t reg_status = REG_STATUS;
static const uint8_t reg_data = REG_OUTX_L_G;
static uint8_t status;
static drv_i2c_xfer_t x_status;
static drv_i2c_xfer_t x_data;
static void (*read_done)(uint8_t result);
static volatile bool reading;

static void read_end(uint8_t result)
{
    reading = false;
    read_done(result);
}

static void data_done(bool ok)
{
    uint8_t *d = x_data.r;
    uint8_t i;
    uint8_t t;

    if (ok)
    {
        /* 读出的是 GX、GY、GZ、AX、AY、AZ，对调前后 6 字节 */
        for (i = 0U; i < 6U; i++)
        {
            t = d[i];
            d[i] = d[i + 6U];
            d[i + 6U] = t;
        }
    }
    read_end(ok ? LSM6DSOE_SAMPLE : LSM6DSOE_BUS_FAIL);
}

static void status_done(bool ok)
{
    if (!ok)
    {
        read_end(LSM6DSOE_BUS_FAIL);
    }
    else if ((status & STATUS_READY) != STATUS_READY)
    {
        /* 只读状态不撤销数据就绪，INT1 停在高电平，由调用方稍后再读 */
        read_end(LSM6DSOE_NOT_READY);
    }
    else if (!drv_i2c_start(BUS, &x_data, true))
    {
        read_end(LSM6DSOE_BUS_FAIL);
    }
}

void lsm6dsoe_identify_start(void)
{
    steps_start(&table, BUS, ADDR, identify_tab, (uint8_t)(sizeof(identify_tab) / sizeof(identify_tab[0])));
}

void lsm6dsoe_init_start(void)
{
    steps_start(&table, BUS, ADDR, init_tab, (uint8_t)(sizeof(init_tab) / sizeof(init_tab[0])));
}

void lsm6dsoe_off_start(void)
{
    steps_start(&table, BUS, ADDR, off_tab, (uint8_t)(sizeof(off_tab) / sizeof(off_tab[0])));
}

uint8_t lsm6dsoe_table_poll(void)
{
    return steps_poll(&table);
}

bool lsm6dsoe_read(uint8_t *dst, void (*done)(uint8_t result))
{
    if (reading)
    {
        return false;
    }

    x_status.addr = ADDR;
    x_status.wlen = 1U;
    x_status.rlen = 1U;
    x_status.w = &reg_status;
    x_status.r = &status;
    x_status.done = status_done;

    x_data.addr = ADDR;
    x_data.wlen = 1U;
    x_data.rlen = 12U;
    x_data.w = &reg_data;
    x_data.r = dst;
    x_data.done = data_done;

    /* 总线上有别的事务时挂起，那个事务完成的中断里接着发 */
    read_done = done;
    reading = true;
    if (!drv_i2c_start(BUS, &x_status, true))
    {
        reading = false;
        return false;
    }
    return true;
}

void lsm6dsoe_drdy_enable(bool on)
{
    drv_gpio_imu_int_enable(on);
}

bool lsm6dsoe_drdy_high(void)
{
    return drv_gpio_imu_int_high();
}
