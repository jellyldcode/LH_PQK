#include "drv_rtt.h"

#define UP_SIZE   1024U /* 上行环，必须是 2 的幂。放得下两次 100 ms 的写出，上位机读取间隔 200 ms 以内不丢行 */
#define DOWN_SIZE 128U /* 下行环，必须是 2 的幂 */

/* 布局与 SEGGER RTT 相同：环描述 24 字节，控制块 72 字节。
   读写位置相等表示空，环里最多放「大小减 1」个字符 */
typedef struct
{
    const char *name;
    char *buf;
    uint32_t size;
    uint32_t wr;    /* 上行环由设备写，下行环由探针写 */
    uint32_t rd;    /* 上行环由探针写，下行环由设备写 */
    uint32_t flags; /* 0 为不阻塞 */
} rtt_ring_t;

typedef struct
{
    char id[16];
    int32_t up_count;
    int32_t down_count;
    rtt_ring_t up;
    rtt_ring_t down;
} rtt_cb_t;

/* 符号名与官方实现相同，按 AXF 符号找控制块的工具也能找到。
   整体 volatile：探针随时读写，每次访问都要落到内存上。
   必须带非零初值，这一段才是 RW。零初始化时绝对地址段是 ZI，占住
   RW_IRAM1 的起点，就放不下 SystemCoreClock 这类 .data。
   初值会被 drv_rtt_init 整块覆盖，标识仍然最后写入。 */
volatile rtt_cb_t _SEGGER_RTT __attribute__((at(DRV_RTT_CB_ADDR))) = {
    .up_count = -1,
};

static char up_buf[UP_SIZE];
static char down_buf[DOWN_SIZE];
static uint16_t up_wr; /* 正在写的这一行的本地写位置，提交时才写回控制块 */
static bool down_skip; /* 正在丢弃一条超长行，直到下一个换行 */

void drv_rtt_init(void)
{
    static const char name[] = "Terminal";
    static const char id[16] = "SEGGER RTT";
    uint8_t i;

    _SEGGER_RTT.up_count = 1;
    _SEGGER_RTT.down_count = 1;

    _SEGGER_RTT.up.name = name;
    _SEGGER_RTT.up.buf = up_buf;
    _SEGGER_RTT.up.size = UP_SIZE;
    _SEGGER_RTT.up.wr = 0U;
    _SEGGER_RTT.up.rd = 0U;
    _SEGGER_RTT.up.flags = 0U;

    _SEGGER_RTT.down.name = name;
    _SEGGER_RTT.down.buf = down_buf;
    _SEGGER_RTT.down.size = DOWN_SIZE;
    _SEGGER_RTT.down.wr = 0U;
    _SEGGER_RTT.down.rd = 0U;
    _SEGGER_RTT.down.flags = 0U;

    /* 标识最后写，探针不会识别到没初始化完的控制块 */
    for (i = 0U; i < sizeof(id); i++)
    {
        _SEGGER_RTT.id[i] = id[i];
    }
}

static void up_put(char c)
{
    up_buf[up_wr] = c;
    up_wr = (uint16_t)((up_wr + 1U) & (UP_SIZE - 1U));
}

static char hex_char(uint8_t nibble)
{
    return (char)(nibble + ((nibble < 10U) ? '0' : ('A' - 10)));
}

bool drv_rtt_line_begin(uint16_t chars)
{
    uint32_t wr = _SEGGER_RTT.up.wr;
    uint32_t space = (_SEGGER_RTT.up.rd - wr - 1U) & (UP_SIZE - 1U);

    /* 除了 chars 个字符，还要放得下一个换行符 */
    if (chars >= space)
    {
        return false;
    }
    up_wr = (uint16_t)wr;
    return true;
}

void drv_rtt_line_write(const void *data, uint16_t len)
{
    const uint8_t *p = data;

    while (len-- != 0U)
    {
        up_put(hex_char(*p >> 4));
        up_put(hex_char(*p & 0x0FU));
        p++;
    }
}

void drv_rtt_line_commit(void)
{
    up_put('\n');
    _SEGGER_RTT.up.wr = up_wr;
}

uint8_t drv_rtt_line_take(uint8_t *buf, uint8_t size)
{
    uint32_t wr = _SEGGER_RTT.down.wr & (DOWN_SIZE - 1U); /* 探针在写，只读一次 */
    uint32_t start = _SEGGER_RTT.down.rd;
    uint32_t rd = start;
    uint16_t chars = 0U; /* 已解码的十六进制字符数 */
    bool bad = down_skip;
    uint8_t c;

    while (rd != wr)
    {
        c = (uint8_t)down_buf[rd];
        rd = (rd + 1U) & (DOWN_SIZE - 1U);

        if (c == '\n')
        {
            _SEGGER_RTT.down.rd = rd;
            down_skip = false;
            return (bad || (chars & 1U) != 0U) ? 0U : (uint8_t)(chars / 2U);
        }
        if (c == '\r' || bad)
        {
            continue;
        }

        if (c >= '0' && c <= '9')
        {
            c -= '0';
        }
        else if (c >= 'A' && c <= 'F')
        {
            c -= 'A' - 10;
        }
        else
        {
            c = 0xFFU;
        }

        if (c > 0x0FU || chars >= 2U * size)
        {
            bad = true;
        }
        else
        {
            if ((chars & 1U) == 0U)
            {
                buf[chars / 2U] = (uint8_t)(c << 4);
            }
            else
            {
                buf[chars / 2U] |= c;
            }
            chars++;
        }
    }

    /* 没有换行，留到下一次再看。环已经满了，或者正在丢超长行时，
       这些字符不可能成为合格的一行，直接丢掉，免得把下行环堵死 */
    if (down_skip || ((wr - start) & (DOWN_SIZE - 1U)) == DOWN_SIZE - 1U)
    {
        _SEGGER_RTT.down.rd = wr;
        down_skip = true;
    }
    return 0U;
}
