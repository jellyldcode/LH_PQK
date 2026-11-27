#include "drv_i2c.h"
#include <stddef.h>
#include "drv_irq.h"
#include "py32f4xx_hal.h"

#define TIMEOUT_MS 20U

/* 等硬件发完起始位或停止位的循环上限。正常十几微秒就到，128 MHz 下这个上限约 200 µs */
#define SPIN_MAX 4000U

#define IT_BITS  (I2C_CR2_ITEVTEN | I2C_CR2_ITBUFEN | I2C_CR2_ITERREN)
#define ERR_BITS (I2C_SR1_BERR | I2C_SR1_ARLO | I2C_SR1_AF | I2C_SR1_OVR | I2C_SR1_PECERR | I2C_SR1_TIMEOUT)

/* 能触发事件中断、不处理就一直为 1 的标志 */
#define EVT_BITS (I2C_SR1_SB | I2C_SR1_ADDR | I2C_SR1_ADD10 | I2C_SR1_STOPF | I2C_SR1_BTF)

typedef struct
{
    I2C_TypeDef *i2c;
    DMA_Channel_TypeDef *dma; /* 接收用的 DMA 通道 */
    GPIO_TypeDef *port;
    uint32_t rcc;       /* APB1ENR1 里的时钟使能位，也是 APB1RSTR1 里的复位位 */
    uint32_t speed_hz;
    uint32_t idle_mode; /* 关闭后的引脚模式和上下拉 */
    uint32_t idle_pull;
    uint16_t scl;
    uint16_t sda;
    uint8_t af;
    uint8_t dma_ch;  /* DMA 通道号，从 0 起。只用 0～3，它们的请求映射都在 SYSCFG->CFGR[2] */
    uint8_t dma_req; /* DMA 请求号 */
    uint8_t prio;
    IRQn_Type irq_ev;
    IRQn_Type irq_er;
    IRQn_Type irq_dma;
} hw_t;

/* 使能位和复位位在两个寄存器里位置相同，hw_t 里只存一份 */
typedef char rcc_bit_check[(RCC_APB1ENR1_I2C1EN == RCC_APB1RSTR1_I2C1RST && RCC_APB1ENR1_I2C2EN == RCC_APB1RSTR1_I2C2RST) ? 1 : -1];

static const hw_t hws[2] = {
    {
        /* PC0/PC1 的外部上拉与 MCU 共用电源。关闭后开漏输出高 */
        .i2c = I2C1,
        .dma = DMA1_Channel1,
        .port = GPIOC,
        .rcc = RCC_APB1ENR1_I2C1EN,
        .speed_hz = 400000U,
        .idle_mode = GPIO_MODE_OUTPUT_OD,
        .idle_pull = GPIO_PULLUP,
        .scl = GPIO_PIN_0,
        .sda = GPIO_PIN_1,
        .af = GPIO_AF8_I2C1,
        .dma_ch = 0U,
        .dma_req = DMA_CHANNEL_MAP_I2C1_RX,
        .prio = DRV_IRQ_PRIO_HIGH,
        .irq_ev = I2C1_EV_IRQn,
        .irq_er = I2C1_ER_IRQn,
        .irq_dma = DMA1_Channel1_IRQn,
    },
    {
        /* PD6/PD7 的外部上拉随 NFC/压感电源组。关闭后输入、无上下拉 */
        .i2c = I2C2,
        .dma = DMA1_Channel2,
        .port = GPIOD,
        .rcc = RCC_APB1ENR1_I2C2EN,
        .speed_hz = 100000U,
        .idle_mode = GPIO_MODE_INPUT,
        .idle_pull = GPIO_NOPULL,
        .scl = GPIO_PIN_6,
        .sda = GPIO_PIN_7,
        .af = GPIO_AF1_I2C2,
        .dma_ch = 1U,
        .dma_req = DMA_CHANNEL_MAP_I2C2_RX,
        .prio = DRV_IRQ_PRIO_LOW,
        .irq_ev = I2C2_EV_IRQn,
        .irq_er = I2C2_ER_IRQn,
        .irq_dma = DMA1_Channel2_IRQn,
    },
};

typedef struct
{
    drv_i2c_xfer_t *cur;  /* 进行中的事务 */
    drv_i2c_xfer_t *pend; /* 挂起的事务 */
    uint32_t t0;          /* 进行中的事务开始的时刻 */
    uint8_t wi;           /* 已经写出的字节数 */
    bool rx;              /* 已经转到读方向 */
    bool fault;           /* 进行中的事务出错了，等 10 ms 任务复位总线 */
    bool open;
} bus_t;

static bus_t buses[2];

/* 等寄存器里的一位变成要的值，到上限还没变返回 false */
static bool wait_bit(volatile uint32_t *reg, uint32_t bit, bool set)
{
    uint32_t n = SPIN_MAX;

    while (((*reg & bit) != 0U) != set)
    {
        if (--n == 0U)
        {
            return false;
        }
    }
    return true;
}

/* 手动送时钟用的半个位时间，约 10 µs，不要求准 */
static void half_bit(void)
{
    volatile uint32_t n = 150U;

    while (n != 0U)
    {
        n--;
    }
}

static void pins_set(const hw_t *hw, uint32_t mode, uint32_t pull, uint32_t speed)
{
    GPIO_InitTypeDef gpio = { 0 };

    gpio.Pin = (uint32_t)hw->scl | hw->sda;
    gpio.Mode = mode;
    gpio.Pull = pull;
    gpio.Speed = speed;
    gpio.Alternate = hw->af;
    HAL_GPIO_Init(hw->port, &gpio);
}

/* 引脚改成开漏输出，按需手动放开总线。
   从机正在送数据时主机被复位，从机会一直拉着 SDA，复位 I2C 外设放不开它。
   本板每条总线只有这一台主机：最多送 9 个时钟让从机把这个字节送完，再补一个停止位 */
static void lines_release(const hw_t *hw)
{
    uint32_t pins = (uint32_t)hw->scl | hw->sda;
    uint8_t i;

    HAL_GPIO_WritePin(hw->port, pins, GPIO_PIN_SET);
    pins_set(hw, GPIO_MODE_OUTPUT_OD, GPIO_PULLUP, GPIO_SPEED_FREQ_HIGH);
    half_bit();

    /* Do not generate an extra STOP on an idle I2C1 bus. */
    if (hw->i2c == I2C1 && (hw->port->IDR & pins) == pins)
    {
        return;
    }

    for (i = 0U; i < 9U && HAL_GPIO_ReadPin(hw->port, hw->sda) == GPIO_PIN_RESET; i++)
    {
        HAL_GPIO_WritePin(hw->port, hw->scl, GPIO_PIN_RESET);
        half_bit();
        HAL_GPIO_WritePin(hw->port, hw->scl, GPIO_PIN_SET);
        half_bit();
    }

    HAL_GPIO_WritePin(hw->port, hw->scl, GPIO_PIN_RESET);
    half_bit();
    HAL_GPIO_WritePin(hw->port, hw->sda, GPIO_PIN_RESET);
    half_bit();
    HAL_GPIO_WritePin(hw->port, hw->scl, GPIO_PIN_SET);
    half_bit();
    HAL_GPIO_WritePin(hw->port, hw->sda, GPIO_PIN_SET);
    half_bit();
}

/* Configure the timing for the selected I2C bus speed. */
static void hw_config(const hw_t *hw)
{
    uint32_t pclk = HAL_RCC_GetPCLK1Freq();
    uint32_t mhz = pclk / 1000000U;
    uint32_t ccr;
    uint32_t trise;

    if (hw->speed_hz <= 100000U)
    {
        ccr = pclk / (2U * hw->speed_hz);
        trise = mhz + 1U;
    }
    else
    {
        uint32_t divisor = 3U * hw->speed_hz;

        ccr = I2C_CCR_FS | ((pclk + divisor - 1U) / divisor);
        trise = (mhz * 300U) / 1000U + 1U;
    }

    hw->i2c->CR1 = 0U;
    hw->i2c->CR2 = mhz;
    hw->i2c->CCR = ccr;
    MODIFY_REG(hw->i2c->TRISE, I2C_TRISE_TRISE, trise);
    hw->i2c->CR1 = I2C_CR1_PE;
}

/* 复位 I2C 外设，放开总线，重新配置。只在主循环里调用：这里要改 GPIO 和 RCC 里多处共用的寄存器 */
static void hw_reset(const hw_t *hw)
{
    hw->dma->CCR = 0U;
    DMA1->IFCR = 0xFUL << (4U * hw->dma_ch);

    SET_BIT(RCC->APB1RSTR1, hw->rcc);
    lines_release(hw);
    pins_set(hw, GPIO_MODE_AF_OD, GPIO_PULLUP, GPIO_SPEED_FREQ_HIGH);
    CLEAR_BIT(RCC->APB1RSTR1, hw->rcc);
    hw_config(hw);

    /* 复位之前已经挂上的中断不再有意义，留着会被当成新事务的事件 */
    NVIC_ClearPendingIRQ(hw->irq_ev);
    NVIC_ClearPendingIRQ(hw->irq_er);
    NVIC_ClearPendingIRQ(hw->irq_dma);
}

/* 中断里发现事务走不下去：关掉这条总线的中断和 DMA，留给 10 ms 任务复位总线并按失败完成 */
static void fault(uint8_t bus)
{
    CLEAR_BIT(hws[bus].i2c->CR2, IT_BITS | I2C_CR2_DMAEN | I2C_CR2_LAST);
    hws[bus].dma->CCR = 0U;
    buses[bus].fault = true;
}

static void begin(uint8_t bus, drv_i2c_xfer_t *x)
{
    bus_t *b = &buses[bus];
    I2C_TypeDef *i2c = hws[bus].i2c;
    volatile uint32_t dr;

    b->cur = x;
    b->wi = 0U;
    b->rx = (x->wlen == 0U);
    b->t0 = HAL_GetTick();

    /* 上一个事务的停止位可能还没发完。STOP 清零之前不能再写 CR1 */
    if (!wait_bit(&i2c->CR1, I2C_CR1_STOP, false))
    {
        fault(bus);
        return;
    }

    /* 上一次读若多收了一个字节，丢掉 */
    dr = i2c->DR;
    (void)dr;

    SET_BIT(i2c->CR2, I2C_CR2_ITEVTEN | I2C_CR2_ITERREN);
    i2c->CR1 = I2C_CR1_PE | I2C_CR1_ACK | I2C_CR1_START;
}

/* 调用时 cur 不为空 */
static void finish(uint8_t bus, bool ok)
{
    bus_t *b = &buses[bus];
    drv_i2c_xfer_t *x = b->cur;

    CLEAR_BIT(hws[bus].i2c->CR2, IT_BITS | I2C_CR2_DMAEN | I2C_CR2_LAST);
    b->cur = NULL;
    x->state = ok ? DRV_I2C_OK : DRV_I2C_FAIL;
    if (x->done != NULL)
    {
        x->done(ok);
    }

    /* 回调里可能已经开始了下一个事务。没有的话，接着发挂起的那个 */
    if (b->cur == NULL && b->pend != NULL)
    {
        x = b->pend;
        b->pend = NULL;
        begin(bus, x);
    }
}

/* 读 SR1 之后读 SR2，清地址标志 */
static void addr_clear(I2C_TypeDef *i2c)
{
    volatile uint32_t sr;

    sr = i2c->SR1;
    sr = i2c->SR2;
    (void)sr;
}

/* 器件地址已经应答 */
static void addr_event(uint8_t bus, drv_i2c_xfer_t *x)
{
    bus_t *b = &buses[bus];
    I2C_TypeDef *i2c = hws[bus].i2c;
    DMA_Channel_TypeDef *dma = hws[bus].dma;
    uint32_t pm;

    if (!b->rx)
    {
        /* 写方向：清掉地址标志就可以写第 1 个字节，后面每个字节等 BTF */
        addr_clear(i2c);
        i2c->DR = x->w[0];
        b->wi = 1U;
        return;
    }

    if (x->rlen == 1U)
    {
        /* 只读 1 字节：先关应答，清地址标志，随即发停止位，然后等 RXNE。
           这三步之间插进别的中断，停止位就会晚于这个字节 */
        pm = __get_PRIMASK();
        __disable_irq();
        CLEAR_BIT(i2c->CR1, I2C_CR1_ACK);
        addr_clear(i2c);
        SET_BIT(i2c->CR1, I2C_CR1_STOP);
        __set_PRIMASK(pm);
        SET_BIT(i2c->CR2, I2C_CR2_ITBUFEN);
        return;
    }

    /* 读 2 字节以上：数据段交给 DMA，最后一个字节由 LAST 位自动回 NACK，停止位在 DMA 完成中断里发。
       这一段不再需要事件中断，只留错误中断 */
    dma->CCR = 0U;
    DMA1->IFCR = 0xFUL << (4U * hws[bus].dma_ch);
    dma->CMAR = (uint32_t)x->r;
    dma->CNDTR = x->rlen;
    dma->CCR = DMA_CCR_MINC_0 | DMA_CCR_TCIE | DMA_CCR_TEIE | DMA_CCR_EN;
    MODIFY_REG(i2c->CR2, I2C_CR2_ITEVTEN, I2C_CR2_DMAEN | I2C_CR2_LAST);

    if (x->rlen == 2U)
    {
        /* 正好 2 字节时按厂商 HAL 的顺序：置 POS，清地址标志，再关应答，NACK 落在第 2 个字节上 */
        pm = __get_PRIMASK();
        __disable_irq();
        SET_BIT(i2c->CR1, I2C_CR1_POS);
        addr_clear(i2c);
        CLEAR_BIT(i2c->CR1, I2C_CR1_ACK);
        __set_PRIMASK(pm);
    }
    else
    {
        addr_clear(i2c);
    }
}

void drv_i2c_open(uint8_t bus)
{
    const hw_t *hw = &hws[bus];
    bus_t *b = &buses[bus];
    volatile uint32_t tmp;

    __HAL_RCC_DMA1_CLK_ENABLE();
    SET_BIT(RCC->APB1ENR1, hw->rcc);
    tmp = READ_BIT(RCC->APB1ENR1, hw->rcc); /* 打开时钟后隔一次访问再用外设 */
    (void)tmp;

    /* 接收请求映射到 DMA 通道。SYSCFG 的时钟在 HAL_MspInit() 里已经打开 */
    MODIFY_REG(SYSCFG->CFGR[2], 0x7FUL << (8U * hw->dma_ch), (uint32_t)hw->dma_req << (8U * hw->dma_ch));
    hw->dma->CCR = 0U;
    hw->dma->CNBTR = 0U;
    hw->dma->CPAR = (uint32_t)&hw->i2c->DR;

    b->cur = NULL;
    b->pend = NULL;
    b->fault = false;
    hw_reset(hw);

    HAL_NVIC_SetPriority(hw->irq_ev, hw->prio, 0U);
    HAL_NVIC_SetPriority(hw->irq_er, hw->prio, 0U);
    HAL_NVIC_SetPriority(hw->irq_dma, hw->prio, 0U);
    HAL_NVIC_EnableIRQ(hw->irq_ev);
    HAL_NVIC_EnableIRQ(hw->irq_er);
    HAL_NVIC_EnableIRQ(hw->irq_dma);
    b->open = true;
}

void drv_i2c_close(uint8_t bus)
{
    const hw_t *hw = &hws[bus];
    bus_t *b = &buses[bus];

    HAL_NVIC_DisableIRQ(hw->irq_ev);
    HAL_NVIC_DisableIRQ(hw->irq_er);
    HAL_NVIC_DisableIRQ(hw->irq_dma);
    b->open = false;
    b->cur = NULL;
    b->pend = NULL;

    hw->dma->CCR = 0U;
    hw->i2c->CR1 = 0U;
    HAL_GPIO_WritePin(hw->port, hw->scl | hw->sda, GPIO_PIN_SET);
    pins_set(hw, hw->idle_mode, hw->idle_pull, GPIO_SPEED_FREQ_LOW);
    CLEAR_BIT(RCC->APB1ENR1, hw->rcc);
}

bool drv_i2c_idle(uint8_t bus)
{
    uint32_t primask = __get_PRIMASK();
    bool idle;

    __disable_irq();
    idle = buses[bus].cur == NULL && buses[bus].pend == NULL &&
           (!buses[bus].open || (hws[bus].i2c->CR1 & I2C_CR1_STOP) == 0U);
    __set_PRIMASK(primask);
    return idle;
}

bool drv_i2c_start(uint8_t bus, drv_i2c_xfer_t *x, bool pend)
{
    bus_t *b = &buses[bus];
    bool ok = true;
    uint32_t pm = __get_PRIMASK();

    /* 主循环和中断都会调用，查空闲和占用之间不能被打断 */
    __disable_irq();
    if (!b->open)
    {
        ok = false;
    }
    else if (b->cur == NULL)
    {
        x->state = DRV_I2C_BUSY;
        begin(bus, x);
    }
    else if (pend && b->pend == NULL)
    {
        x->state = DRV_I2C_BUSY;
        b->pend = x;
    }
    else
    {
        ok = false;
    }
    __set_PRIMASK(pm);

    return ok;
}

void drv_i2c_task_10ms(void)
{
    uint8_t bus;
    uint32_t pm;

    for (bus = 0U; bus < 2U; bus++)
    {
        bus_t *b = &buses[bus];

        /* 复位总线和失败回调都关着中断做，约 100 µs，只在出错时发生 */
        pm = __get_PRIMASK();
        __disable_irq();
        if (b->cur != NULL && (b->fault || (uint32_t)(HAL_GetTick() - b->t0) >= TIMEOUT_MS))
        {
            hw_reset(&hws[bus]);
            b->fault = false;
            finish(bus, false);
        }
        __set_PRIMASK(pm);
    }
}

void drv_i2c_ev_isr(uint8_t bus)
{
    bus_t *b = &buses[bus];
    I2C_TypeDef *i2c = hws[bus].i2c;
    drv_i2c_xfer_t *x = b->cur;
    uint32_t sr1 = i2c->SR1;

    /* 没有事务，或者事务已经判了出错在等复位：这次中断是之前挂上的，不再推进 */
    if (x == NULL || b->fault)
    {
        CLEAR_BIT(i2c->CR2, IT_BITS);
        return;
    }

    /* 起始位已发出：送器件地址，最低位是方向 */
    if ((sr1 & I2C_SR1_SB) != 0U)
    {
        i2c->DR = ((uint32_t)x->addr << 1) | (b->rx ? 1U : 0U);
        return;
    }

    if ((sr1 & I2C_SR1_ADDR) != 0U)
    {
        addr_event(bus, x);
        return;
    }

    /* 写方向，一个字节已经发完 */
    if (!b->rx && (sr1 & I2C_SR1_BTF) != 0U)
    {
        if (b->wi < x->wlen)
        {
            i2c->DR = x->w[b->wi++];
        }
        else if (x->rlen == 0U)
        {
            SET_BIT(i2c->CR1, I2C_CR1_STOP);
            finish(bus, true);
        }
        else
        {
            /* 写完接着读：发重复起始。起始位出现之前 BTF 一直为 1，退出去会立刻再进中断，
               所以就在这里等起始位，100 kHz 下约 10 µs */
            b->rx = true;
            SET_BIT(i2c->CR1, I2C_CR1_START);
            if (wait_bit(&i2c->SR1, I2C_SR1_SB, true))
            {
                i2c->DR = ((uint32_t)x->addr << 1) | 1U;
            }
            else
            {
                fault(bus);
            }
        }
        return;
    }

    /* 只读 1 字节的那个字节 */
    if (b->rx && x->rlen == 1U && (sr1 & I2C_SR1_RXNE) != 0U)
    {
        x->r[0] = (uint8_t)i2c->DR;
        finish(bus, true);
        return;
    }

    /* 走到这里是没认出来的事件。这些标志不处理就一直为 1，中断会反复进入，
       把主循环和 SysTick 都堵住，所以按出错收场。一个标志都没有，只是多进了一次，不管它 */
    if ((sr1 & EVT_BITS) != 0U)
    {
        fault(bus);
    }
}

void drv_i2c_er_isr(uint8_t bus)
{
    I2C_TypeDef *i2c = hws[bus].i2c;

    if (buses[bus].cur == NULL || buses[bus].fault)
    {
        CLEAR_BIT(i2c->CR2, IT_BITS);
    }
    else if ((i2c->SR1 & ERR_BITS) != 0U)
    {
        fault(bus);
    }
}

void drv_i2c_dma_isr(uint8_t bus)
{
    const hw_t *hw = &hws[bus];
    uint32_t flags = (DMA1->ISR >> (4U * hw->dma_ch)) & 0xFU;

    DMA1->IFCR = 0xFUL << (4U * hw->dma_ch);

    if (buses[bus].cur == NULL || buses[bus].fault)
    {
        hw->dma->CCR = 0U;
    }
    else if ((flags & DMA_FLAG_TE1) != 0U)
    {
        fault(bus);
    }
    else if ((flags & DMA_FLAG_TC1) != 0U)
    {
        /* 数据已经全部进了调用方给的地址 */
        hw->dma->CCR = 0U;
        SET_BIT(hw->i2c->CR1, I2C_CR1_STOP);
        finish(bus, true);
    }
}
