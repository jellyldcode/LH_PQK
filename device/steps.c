#include "steps.h"
#include <stddef.h>
#include "py32f4xx_hal.h"

#define PH_READ    0U /* 要发读事务 */
#define PH_READING 1U /* 读事务进行中 */
#define PH_WRITE   2U /* 要发写事务 */
#define PH_WRITING 3U /* 写事务进行中 */
#define PH_WAIT    4U /* 这一步后面的等待 */
#define PH_OK      5U
#define PH_FAIL    6U

/* 准备第 i 步。表走完了就是成功 */
static void step_begin(steps_t *s)
{
    const step_t *st;

    if (s->i >= s->n)
    {
        s->phase = PH_OK;
        return;
    }

    st = &s->tab[s->i];
    s->buf[0] = st->reg;
    if (st->keep == 0U && st->verify == 0U)
    {
        s->buf[1] = st->value;
        s->phase = PH_WRITE;
    }
    else
    {
        s->phase = PH_READ;
    }
}

/* 第 i 步的读写已经做完 */
static void step_end(steps_t *s)
{
    if (s->tab[s->i].wait_ms != 0U)
    {
        s->t0 = HAL_GetTick();
        s->phase = PH_WAIT;
    }
    else
    {
        s->i++;
        step_begin(s);
    }
}

void steps_start(steps_t *s, uint8_t bus, uint8_t addr, const step_t *tab, uint8_t n)
{
    s->x.addr = addr;
    s->x.w = s->buf;
    s->x.r = &s->rd;
    s->x.done = NULL;
    s->x.state = DRV_I2C_IDLE;
    s->tab = tab;
    s->n = n;
    s->i = 0U;
    s->bus = bus;
    step_begin(s);
}

uint8_t steps_poll(steps_t *s)
{
    const step_t *st;

    for (;;)
    {
        switch (s->phase)
        {
        case PH_READ:
            /* 写寄存器地址，再读 1 字节 */
            s->x.wlen = 1U;
            s->x.rlen = 1U;
            if (!drv_i2c_start(s->bus, &s->x, false))
            {
                return STEPS_BUSY; /* 总线正忙，下一轮再发 */
            }
            s->phase = PH_READING;
            break;

        case PH_WRITE:
            /* 写寄存器地址和值 */
            s->x.wlen = 2U;
            s->x.rlen = 0U;
            if (!drv_i2c_start(s->bus, &s->x, false))
            {
                return STEPS_BUSY;
            }
            s->phase = PH_WRITING;
            break;

        case PH_READING:
            if (s->x.state == DRV_I2C_BUSY)
            {
                return STEPS_BUSY;
            }
            st = &s->tab[s->i];
            if (s->x.state != DRV_I2C_OK)
            {
                s->phase = PH_FAIL;
            }
            else if (st->verify == 0U)
            {
                s->buf[1] = (uint8_t)((s->rd & st->keep) | st->value);
                s->phase = PH_WRITE;
            }
            else if ((s->rd & st->keep) != st->value)
            {
                s->phase = PH_FAIL;
            }
            else
            {
                step_end(s);
            }
            break;

        case PH_WRITING:
            if (s->x.state == DRV_I2C_BUSY)
            {
                return STEPS_BUSY;
            }
            if (s->x.state != DRV_I2C_OK)
            {
                s->phase = PH_FAIL;
            }
            else
            {
                step_end(s);
            }
            break;

        case PH_WAIT:
            /* 节拍是 1 ms 一跳，差值大于 wait_ms 才是等满了 */
            if ((uint32_t)(HAL_GetTick() - s->t0) <= s->tab[s->i].wait_ms)
            {
                return STEPS_BUSY;
            }
            s->i++;
            step_begin(s);
            break;

        case PH_OK:
            return STEPS_OK;

        default:
            return STEPS_FAIL;
        }
    }
}
