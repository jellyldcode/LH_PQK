#include "key.h"
#include "drv_gpio.h"
#include "py32f4xx.h"

#define DEBOUNCE_MS 20U
#define LONG_3S_MS  3000U
#define LONG_5S_MS  5000U

static volatile bool pressed;        /* 已接受的电平 */
static volatile uint8_t debounce_ms; /* 新电平已经连续保持的毫秒数 */
static uint16_t held_ms;             /* 自接受按下起的毫秒数，到 5 秒停住 */
static volatile uint8_t events;

void key_tick_1ms(void)
{
    bool raw = drv_gpio_key_down();

    if (raw == pressed)
    {
        debounce_ms = 0U;
    }
    else if (++debounce_ms >= DEBOUNCE_MS)
    {
        debounce_ms = 0U;
        pressed = raw;
        if (raw)
        {
            held_ms = 0U;
        }
        else if (held_ms < LONG_3S_MS)
        {
            events |= KEY_EVT_SHORT;
        }
    }

    if (pressed && held_ms < LONG_5S_MS)
    {
        ++held_ms;
        if (held_ms == LONG_3S_MS)
        {
            events |= KEY_EVT_LONG_3S;
        }
        else if (held_ms == LONG_5S_MS)
        {
            events |= KEY_EVT_LONG_5S;
        }
    }
}

uint8_t key_take_events(void)
{
    uint8_t taken;

    __disable_irq();
    taken = events;
    events = 0U;
    __enable_irq();

    return taken;
}

bool key_busy(void)
{
    return pressed || debounce_ms != 0U;
}

bool key_is_down(void)
{
    return pressed;
}
