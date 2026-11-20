/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-20                   Bound each register transfer to 10 milliseconds.
 */
#include "drv_i2c.h"
#include "pqk_board.h"

typedef enum
{
    I2C_IDLE,
    I2C_BUS,
    I2C_START,
    I2C_ADDRESS,
    I2C_REGISTER,
    I2C_RESTART,
    I2C_READ_ADDRESS,
    I2C_RECEIVE,
    I2C_TRANSMIT,
    I2C_STOP,
    I2C_FAILED
} i2c_step_t;

static i2c_step_t step;
static uint8_t device_address;
static uint8_t register_address;
static uint8_t transfer_value;
static uint8_t transfer_read;
static uint32_t started;
static uint32_t last_cause;
static uint8_t configured;
static pqk_i2c_failure_t failure;

static void _i2c_capture(uint32_t cause, uint16_t sr1)
{
    failure.tick = pqk_time_now();
    failure.cause = cause;
    failure.raw_status = sr1;
    failure.bus_phase = (uint8_t)step;
    failure.address = device_address;
    failure.reg = register_address;
    failure.read = transfer_read;
}

/**
 * @brief    Configure I2C1 at 100 kHz using a representable APB1 clock.
 */
void pqk_i2c_open(void)
{
    uint32_t pclk = HAL_RCC_GetPCLK1Freq();
    uint32_t mhz = pclk / 1000000U;
    pqk_board_i2c1_pins(1U);
    __HAL_RCC_I2C1_CLK_ENABLE();
    __HAL_RCC_I2C1_FORCE_RESET();
    __HAL_RCC_I2C1_RELEASE_RESET();
    configured = mhz >= 2U && mhz < 127U && pclk / 200000U <= I2C_CCR_CCR;
    if (configured == 0U)
    {
        I2C1->CR1 = 0U;
        step = I2C_FAILED;
        last_cause = 0x40000000UL | mhz;
        return;
    }
    /* Match the SDK standard-mode formulas without any blocking transfer. */
    I2C1->CR2 = mhz;
    I2C1->TRISE = mhz + 1U;
    I2C1->CCR = (pclk + 199999U) / 200000U;
    I2C1->CR1 = I2C_CR1_PE;
    step = I2C_IDLE;
}

/**
 * @brief    Disable I2C1 and release the powered bus lines.
 */
void pqk_i2c_close(void)
{
    I2C1->CR1 = 0U;
    __HAL_RCC_I2C1_CLK_DISABLE();
    pqk_board_i2c1_pins(0U);
    step = I2C_IDLE;
}

/**
 * @brief    Start a single register transfer owned by the device sequencer.
 *
 * @param    address is a seven bit device address.
 * @param    reg is the register address.
 * @param    value is the byte to write.
 * @param    read selects a read when nonzero.
 */
void pqk_i2c_start(uint8_t address, uint8_t reg, uint8_t value, uint8_t read)
{
    device_address = address;
    register_address = reg;
    transfer_value = value;
    transfer_read = read;
    if (configured == 0U)
    {
        _i2c_capture(last_cause, 0U);
        step = I2C_FAILED;
        return;
    }
    last_cause = 0U;
    started = pqk_time_now();
    step = I2C_BUS;
}

static pqk_io_result_t _i2c_fail(uint32_t cause, uint16_t sr1)
{
    _i2c_capture(cause, sr1);
    last_cause = cause;
    /* Reset on the next bounded retry; never wait for a stuck bus here. */
    SET_BIT(I2C1->CR1, I2C_CR1_STOP);
    step = I2C_FAILED;
    return PQK_IO_ERROR;
}

/**
 * @brief    Advance at most one bus phase per foreground pass.
 *
 * @param    value receives the byte on successful completion.
 *
 * @return   Pending, completed or failed.
 */
pqk_io_result_t pqk_i2c_poll(uint8_t *value)
{
    uint32_t sr1 = I2C1->SR1;
    if (step == I2C_FAILED)
    {
        return PQK_IO_ERROR;
    }
    if (step == I2C_IDLE)
    {
        return PQK_IO_DONE;
    }
    if ((sr1 & (I2C_SR1_AF | I2C_SR1_ARLO | I2C_SR1_BERR | I2C_SR1_OVR)) != 0U)
    {
        return _i2c_fail(sr1, (uint16_t)sr1);
    }
    if (pqk_time_elapsed(started, 10U) != 0U)
    {
        return _i2c_fail(0x80000000UL | ((uint32_t)step << 16) | sr1, (uint16_t)sr1);
    }
    switch (step)
    {
    case I2C_BUS:
        if ((I2C1->SR2 & I2C_SR2_BUSY) == 0U)
        {
            SET_BIT(I2C1->CR1, I2C_CR1_START);
            step = I2C_START;
        }
        break;
    case I2C_START:
        if ((sr1 & I2C_SR1_SB) != 0U)
        {
            I2C1->DR = (uint32_t)device_address << 1;
            step = I2C_ADDRESS;
        }
        break;
    case I2C_ADDRESS:
        if ((sr1 & I2C_SR1_ADDR) != 0U)
        {
            (void)I2C1->SR2;
            I2C1->DR = register_address;
            step = I2C_REGISTER;
        }
        break;
    case I2C_REGISTER:
        if ((sr1 & I2C_SR1_BTF) != 0U)
        {
            if (transfer_read != 0U)
            {
                SET_BIT(I2C1->CR1, I2C_CR1_START);
                step = I2C_RESTART;
            }
            else
            {
                I2C1->DR = transfer_value;
                step = I2C_TRANSMIT;
            }
        }
        break;
    case I2C_RESTART:
        if ((sr1 & I2C_SR1_SB) != 0U)
        {
            I2C1->DR = ((uint32_t)device_address << 1) | 1U;
            step = I2C_READ_ADDRESS;
        }
        break;
    case I2C_READ_ADDRESS:
        if ((sr1 & I2C_SR1_ADDR) != 0U)
        {
            uint32_t key = pqk_irq_lock();
            CLEAR_BIT(I2C1->CR1, I2C_CR1_ACK | I2C_CR1_POS);
            (void)I2C1->SR2;
            SET_BIT(I2C1->CR1, I2C_CR1_STOP);
            pqk_irq_unlock(key);
            step = I2C_RECEIVE;
        }
        break;
    case I2C_RECEIVE:
        if ((sr1 & I2C_SR1_RXNE) != 0U)
        {
            transfer_value = (uint8_t)I2C1->DR;
            step = I2C_STOP;
        }
        break;
    case I2C_TRANSMIT:
        if ((sr1 & I2C_SR1_BTF) != 0U)
        {
            SET_BIT(I2C1->CR1, I2C_CR1_STOP);
            step = I2C_STOP;
        }
        break;
    case I2C_STOP:
        if ((I2C1->CR1 & I2C_CR1_STOP) == 0U && (I2C1->SR2 & I2C_SR2_BUSY) == 0U)
        {
            *value = transfer_value;
            step = I2C_IDLE;
            return PQK_IO_DONE;
        }
        break;
    default:
        return _i2c_fail(0x40000000UL, (uint16_t)sr1);
    }
    return PQK_IO_PENDING;
}

/**
 * @brief    Read the last transfer failure including the timeout flag.
 *
 * @return   The raw status and failed phase.
 */
uint32_t pqk_i2c_cause(void)
{
    return last_cause;
}

/**
 * @brief    Read failure context captured before the bus state is changed.
 *
 * @return   The most recent failed physical attempt.
 */
const pqk_i2c_failure_t *pqk_i2c_failure(void)
{
    return &failure;
}
