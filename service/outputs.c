/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 * 2026-12-02                  The lamps are numbered by their windows, not by their places on the chain.
 */
#include "outputs.h"
#include "drv_gpio.h"
#include "drv_pwm.h"
#include "drv_spi_led.h"
#include "drv_voice.h"
#include "py32f4xx_hal.h"
#include <string.h>

#define BOOST_SETTLE_MS 151U /* Leave at least 150 ms after tick quantization. */
#define LED_SYMBOL_BITS 10U
#define VOICE_QUEUE_LEN 8U
#define VOICE_GAP_TICKS 18U
#define PUMP_RAMP_MS 2000U

static bool boost_requested;
static bool boost_powered;
static bool led_dirty;
static bool led_sending;
static bool led_off_frame;
static uint32_t boost_at;
static uint8_t colors[OUTPUTS_LED_RGB_BYTES];
static uint8_t encoded[OUTPUTS_LED_RGB_BYTES * LED_SYMBOL_BITS];
static bool pump_ramping;
static uint8_t pump_target;
static uint8_t pump_duty;
static uint32_t pump_at;
static bool voice_sending;
static uint8_t voice_queue[VOICE_QUEUE_LEN];
static uint8_t voice_read;
static uint8_t voice_count;
static uint32_t voice_finished;
static bool voice_gap;
static bool charge;

static void _outputs_encode(void)
{
    static const uint8_t channel_order[] = {1U, 0U, 2U};
    /* The lamps are numbered by their windows, 1 to 3 along the top row and 4 to 6 along the bottom
       one, and colors[] is kept in that order. The chain runs another way: through the bottom row
       from window 6 back to 4, then through the top row from 1 on to 3. This is the lamp, counted
       from 0, at each place on the chain. */
    static const uint8_t chain_lamp[] = {5U, 4U, 3U, 0U, 1U, 2U};
    uint32_t bits = 0U;
    uint8_t count = 0U;
    uint8_t i;
    uint8_t bit;
    uint8_t value;
    uint8_t *out = encoded;

    for (i = 0U; i < sizeof(colors); i++)
    {
        value = colors[chain_lamp[i / 3U] * 3U + channel_order[i % 3U]];
        for (bit = 0x80U; bit != 0U; bit >>= 1U)
        {
            bits = (bits << LED_SYMBOL_BITS) | ((value & bit) != 0U ? 0x3E0U : 0x300U);
            count += LED_SYMBOL_BITS;
            while (count >= 8U)
            {
                count -= 8U;
                *out++ = (uint8_t)(bits >> count);
            }
        }
    }
}

static void _outputs_led_task(uint32_t now)
{
    uint8_t result;

    if (!boost_powered)
    {
        return;
    }
    if (led_sending)
    {
        result = drv_spi_led_result();
        if (result == 0U)
        {
            return;
        }
        led_sending = false;
        if (led_off_frame && !boost_requested)
        {
            drv_gpio_boost(false);
            boost_powered = false;
            return;
        }
        led_dirty |= result != 1U;
    }
    if ((uint32_t)(now - boost_at) >= BOOST_SETTLE_MS && (led_dirty || !boost_requested))
    {
        _outputs_encode();
        if (drv_spi_led_start(encoded, sizeof(encoded)))
        {
            led_sending = true;
            led_off_frame = !boost_requested;
            led_dirty = false;
        }
    }
}

static void _outputs_voice_task(uint32_t now)
{
    if (voice_sending)
    {
        if (drv_voice_busy())
        {
            return;
        }
        voice_sending = false;
        voice_finished = now;
        voice_gap = true;
    }
    if (voice_gap && (uint32_t)(now - voice_finished) < VOICE_GAP_TICKS)
    {
        return;
    }
    voice_gap = false;
    if (voice_count != 0U && drv_voice_start(voice_queue[voice_read]))
    {
        voice_read = (voice_read + 1U) % VOICE_QUEUE_LEN;
        voice_count--;
        voice_sending = true;
    }
}

static void _outputs_pump_task(uint32_t now)
{
    uint32_t elapsed;
    uint8_t duty;

    if (pump_ramping)
    {
        elapsed = now - pump_at;
        duty = elapsed >= PUMP_RAMP_MS ? pump_target : (uint8_t)(elapsed * pump_target / PUMP_RAMP_MS);
        if (duty != pump_duty)
        {
            pump_duty = duty;
            drv_pwm_pump(duty);
        }
        pump_ramping = elapsed < PUMP_RAMP_MS;
    }
}

void outputs_task_10ms(void)
{
    uint32_t now = HAL_GetTick();

    _outputs_led_task(now);
    _outputs_voice_task(now);
    _outputs_pump_task(now);
}

bool outputs_idle(void)
{
    return !boost_powered && !pump_ramping && pump_duty == 0U && !voice_sending && voice_count == 0U && !charge;
}

void outputs_stop(void)
{
    outputs_boost(false);
    outputs_pump(0U, false);
    outputs_charge(false);
    (void)outputs_voice(0U);
}

void outputs_boost(bool on)
{
    if (boost_requested == on)
    {
        return;
    }
    boost_requested = on;
    led_dirty = true;
    if (on && !boost_powered)
    {
        drv_gpio_boost(true);
        boost_at = HAL_GetTick();
        boost_powered = true;
    }
    else if (!on)
    {
        memset(colors, 0, sizeof(colors));
    }
}

bool outputs_boost_on(void)
{
    return boost_powered;
}

bool outputs_boost_ready(void)
{
    return boost_requested && (uint32_t)(HAL_GetTick() - boost_at) >= BOOST_SETTLE_MS;
}

void outputs_led_set(uint8_t mask, const uint8_t rgb[3])
{
    uint8_t i;

    for (i = 0U; i < sizeof(colors) / 3U; i++)
    {
        if ((mask & (1U << i)) != 0U)
        {
            if (memcmp(&colors[3U * i], rgb, 3U) != 0)
            {
                memcpy(&colors[3U * i], rgb, 3U);
                led_dirty = true;
            }
        }
    }
}

void outputs_led_get(uint8_t rgb[OUTPUTS_LED_RGB_BYTES])
{
    memcpy(rgb, colors, sizeof(colors));
}

void outputs_pump(uint8_t duty, bool ramp)
{
    if (duty > 100U)
    {
        return;
    }
    pump_ramping = ramp && duty != 0U;
    pump_target = duty;
    pump_at = HAL_GetTick();
    pump_duty = pump_ramping ? 0U : duty;
    drv_pwm_pump(pump_duty);
}

uint8_t outputs_pump_duty(void)
{
    return pump_duty;
}

bool outputs_voice(uint8_t command)
{
    uint8_t pos;

    if (command == 0U)
    {
        voice_count = 0U;
    }
    if (voice_count == VOICE_QUEUE_LEN)
    {
        return false;
    }
    pos = (voice_read + voice_count) % VOICE_QUEUE_LEN;
    voice_queue[pos] = command;
    voice_count++;
    return true;
}

void outputs_charge(bool on)
{
    charge = on;
    drv_gpio_charge(on);
}

bool outputs_charge_on(void)
{
    return charge;
}
