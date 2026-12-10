/* STM32F411 Black Pill та OLED SSD1306 128x64 на шині I2C1 - ініціалізація OLED SSD1306. */
#include "stm32f4xx_hal.h"
#include <string.h>

#define I2C_SPEED_HZ 400000U /* 400 кГц: швидкий режим (Fast-mode) */
#define I2C_TIMEOUT_MS 50U   /* якщо передача триває довше, шина вважається завислою */

/* 7-бітні адреси. HAL чекає адресу, зсунуту на 1 біт вліво (там біт R/W),
   тому в функціях нижче скрізь (addr << 1). */
#define OLED_ADDR 0x3C

I2C_HandleTypeDef hi2c1;

enum
{
    I2C_BUSY, /* передача триває */
    I2C_OK,   /* завершилась успішно (є ACK) */
    I2C_FAIL  /* NACK або помилка шини */
};
static volatile uint8_t i2c_state = I2C_OK;

/* ====================== ініціалізація периферії ====================== */

static void GPIO_Init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();

    GPIO_InitTypeDef g = {0};

    /* I2C1: PB6 = SCL, PB7 = SDA. */
    g.Pin = GPIO_PIN_6 | GPIO_PIN_7;
    g.Mode = GPIO_MODE_AF_OD;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_HIGH;
    g.Alternate = GPIO_AF4_I2C1;
    HAL_GPIO_Init(GPIOB, &g);
}

static bool I2C1_Init(void)
{
    __HAL_RCC_I2C1_CLK_ENABLE();

    hi2c1.Instance = I2C1;
    hi2c1.Init.ClockSpeed = I2C_SPEED_HZ;
    hi2c1.Init.DutyCycle = I2C_DUTYCYCLE_2; /* співвідношення low/high тактів SCL у Fast-mode */
    hi2c1.Init.OwnAddress1 = 0;             /* ми тільки master, власна адреса не потрібна */
    hi2c1.Init.OwnAddress2 = 0;
    hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
    hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
    hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
    hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
    if (HAL_I2C_Init(&hi2c1) != HAL_OK)
    {
        return false;
    }

    /* Два вектори переривань I2C:
       EV (events) = подія передачі: START відправлено, адресу відправлено, байт готовий...
       ER (errors) = помилка: NACK, втрата арбітражу, помилка шини. */
    HAL_NVIC_SetPriority(I2C1_EV_IRQn, 2, 0);
    HAL_NVIC_EnableIRQ(I2C1_EV_IRQn);
    HAL_NVIC_SetPriority(I2C1_ER_IRQn, 2, 0);
    HAL_NVIC_EnableIRQ(I2C1_ER_IRQn);
    return true;
}

/* Чекає, поки callback виставить I2C_OK або I2C_FAIL.
   Поки чекаємо, процесор спить у __WFI() і прокидається від будь-якого
   переривання (SysTick будить щонайменше раз на 1 мс).
   Повертає true, якщо передача пройшла без помилок. */
static bool i2c_wait(void)
{
    uint32_t start = HAL_GetTick();

    while (i2c_state == I2C_BUSY)
    {
        if ((HAL_GetTick() - start) >= I2C_TIMEOUT_MS)
        {
            i2c_state = I2C_FAIL;
            return false;
        }
        __WFI();
    }
    return (i2c_state == I2C_OK);
}

/* Простий запис: надсилає buf як є.
   На шині: S | addr+W | ACK | buf[0] | ACK | ... | buf[len-1] | ACK | P
   Використовується для OLED (перший байт буфера це керувальний байт). */
static bool i2c_write(uint8_t addr, uint8_t *buf, uint16_t len)
{
    i2c_state = I2C_BUSY;
    if (HAL_I2C_Master_Transmit_IT(&hi2c1, (uint16_t)(addr << 1), buf, len) != HAL_OK)
    {
        i2c_state = I2C_FAIL;
        return false;
    }
    return i2c_wait();
}

/* ====================== OLED (SSD1306) ======================
 *
 * Кожна передача на OLED починається з керувального байта:
 *   0x00 -> далі йдуть КОМАНДИ
 *   0x40 -> далі йдуть ДАНІ для екрана
 *
 * Пам'ять екрана 128x64 поділена на 8 сторінок по 8 рядків пікселів.
 * Один байт даних це 8 пікселів одного СТОВПЧИКА сторінки,
 * молодший біт (біт 0) це верхній піксель.
 * Тому шрифт нижче теж зберігається стовпчиками й копіюється без перетворень.
 */

/* Шрифт 5x7: кожен символ це 5 стовпчиків. Біт 0 це верхній піксель.
   Тут лише символи, які виводить програма (цифри, пробіл, '-', ':', '.', 'T', 'C').
   Щоб додати символ, додайте рядок {'x', {c0, c1, c2, c3, c4}}. */
static const struct
{
    char c;
    uint8_t col[5];
} font[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00}},
    {'~', {0b00000000, 0b00000110, 0b00001001, 0b00001001, 0b00000110}}, // смвол °
    {'-', {0x08, 0x08, 0x08, 0x08, 0x08}},
    {'.', {0x00, 0x60, 0x60, 0x00, 0x00}},
    {':', {0x00, 0x36, 0x36, 0x00, 0x00}},
    {'0', {0x3E, 0x51, 0x49, 0x45, 0x3E}},
    {'1', {0x00, 0x42, 0x7F, 0x40, 0x00}},
    {'2', {0x42, 0x61, 0x51, 0x49, 0x46}},
    {'3', {0x21, 0x41, 0x45, 0x4B, 0x31}},
    {'4', {0x18, 0x14, 0x12, 0x7F, 0x10}},
    {'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
    {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}},
    {'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
    {'8', {0x36, 0x49, 0x49, 0x49, 0x36}},
    {'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
    {'C', {0x3E, 0x41, 0x41, 0x41, 0x22}},
    {'T', {0x01, 0x01, 0x7F, 0x01, 0x01}},
};

static uint8_t oled_cbuf[40];      /* [0] = 0x00 (команди), далі самі команди */
static uint8_t oled_dbuf[1 + 128]; /* [0] = 0x40 (дані), далі одна сторінка 128 байтів */

/* Надсилає одну або кілька команд.
   На шині: S | 0x78 | ACK | 0x00 | cmd0 | cmd1 | ... | P  (0x78 = 0x3C << 1) */
static bool oled_cmd(const uint8_t *cmd, uint8_t len)
{
    if (len > sizeof(oled_cbuf) - 1)
    {
        return false;
    }
    oled_cbuf[0] = 0x00; /* керувальний байт: далі команди */
    memcpy(&oled_cbuf[1], cmd, len);
    return i2c_write(OLED_ADDR, oled_cbuf, (uint16_t)(len + 1));
}

/* Вибирає сторінку (0..7) і ставить колонку на початок.
   0xB0|page = номер сторінки, 0x00|low і 0x10|high = молодша і старша
   частини номера колонки. */
static bool oled_set_page(uint8_t page)
{
    uint8_t c[3] = {
        (uint8_t)(0xB0 | page),
        0x00,
        0x10};
    return oled_cmd(c, sizeof(c));
}

/* Очищає весь екран: записує нулі в усі 8 сторінок. */
static bool oled_clear(void)
{
    oled_dbuf[0] = 0x40; /* керувальний байт: далі дані */
    memset(&oled_dbuf[1], 0, 128);
 
    for (uint8_t page = 0; page < 8; page++)
    {
        if (!oled_set_page(page) || !i2c_write(OLED_ADDR, oled_dbuf, sizeof(oled_dbuf)))
        {
            return false;
        }
    }
    return true;
}

/* Налаштовує контролер SSD1306 однією послідовністю команд і вмикає екран. */
static bool oled_init(void)
{
    static const uint8_t init[] = {
        0xAE,       /* вимкнути дисплей на час налаштування */
        0xD5, 0x80, /* частота внутрішнього генератора (за замовчуванням) */
        0xA8, 0x3F, /* кількість рядків: 64 */
        0xD3, 0x00, /* вертикальний зсув зображення: немає */
        0x40,       /* перший рядок пам'яті відображається зверху */
        0x8D, 0x14, /* увімкнути внутрішній перетворювач напруги для OLED (без нього екран темний) */
        0x20, 0x02, /* режим адресації: по сторінках */
        0xA1,       /* віддзеркалити колонки (щоб текст не був дзеркальним) */
        0xC8,       /* перевернути порядок рядків (разом з 0xA1 це поворот на 180°) */
        0xDA, 0x12, /* схема підключення рядків для 128x64 */
        0x81, 0xCF, /* яскравість */
        0xD9, 0xF1, /* тривалість попереднього заряду пікселів */
        0xDB, 0x20, /* рівень напруги VCOMH */
        0xA4,       /* показувати вміст пам'яті (0xA5 засвітило б усі пікселі) */
        0xA6,       /* нормальні кольори (0xA7 інвертує) */
        0x2E,       /* вимкнути апаратну прокрутку */
        0xAF        /* увімкнути дисплей */
    };

    if (!oled_cmd(init, sizeof(init)))
    {
        return false;
    }
    return oled_clear();
}

/* Виводить рядок тексту в рядок екрана line = 0..3.
   Рядки тексту лежать на парних сторінках 0, 2, 4, 6, а непарні
   лишаються порожніми як відступ між рядками.
   Кожен символ займає 6 пікселів: 5 стовпчиків шрифту й 1 порожній.
   У рядок вміщується 21 символ (128 / 6). */
static bool oled_print_line(uint8_t line, const char *s)
{
    if (line >= 4)
    {
        return false;
    }
    oled_dbuf[0] = 0x40;           /* керувальний байт: далі дані */
    memset(&oled_dbuf[1], 0, 128); /* спочатку чорна сторінка, старий текст стирається */

    uint8_t x = 0; /* поточна колонка */
    for (; *s && (x + 6) <= 128; s++, x += 6)
    {
        /* шукаємо символ у таблиці шрифту; якщо його там немає, лишається порожнє місце */
        for (uint32_t i = 0; i < sizeof(font) / sizeof(font[0]); i++)
        {
            if (font[i].c == *s)
            {
                memcpy(&oled_dbuf[1 + x], font[i].col, 5);
                break;
            }
        }
    }

    /* вибираємо сторінку й відправляємо 128 байтів даних */
    return oled_set_page((uint8_t)(line * 2)) &&
           i2c_write(OLED_ADDR, oled_dbuf, sizeof(oled_dbuf));
}

extern "C"
{
    void SysTick_Handler(void)
    {
        HAL_IncTick();
    }

    /* Події I2C (START, адреса, байт готовий...) обробляє HAL */
    void I2C1_EV_IRQHandler(void)
    {
        HAL_I2C_EV_IRQHandler(&hi2c1);
    }

    /* Помилки I2C (NACK, помилка шини...) обробляє HAL */
    void I2C1_ER_IRQHandler(void)
    {
        HAL_I2C_ER_IRQHandler(&hi2c1);
    }

    /* завершився простий запис (i2c_write, тобто OLED) */
    void HAL_I2C_MasterTxCpltCallback(I2C_HandleTypeDef *hi2c)
    {
        if (hi2c->Instance == I2C1)
        {
            i2c_state = I2C_OK;
        }
    }

    /* пристрій не відповів (NACK) або сталася помилка шини */
    void HAL_I2C_ErrorCallback(I2C_HandleTypeDef *hi2c)
    {
        if (hi2c->Instance == I2C1)
        {
            i2c_state = I2C_FAIL;
        }
    }
}

void Error_Handler(void)
{
    __disable_irq();
    while (1)
    {
    }
}

int main(void)
{
    HAL_Init();
    GPIO_Init();
    if (!I2C1_Init())
    {
        Error_Handler();
    }
    
if (!oled_init())
{
    Error_Handler();
}

if (!oled_print_line(0, " ~-.:0123456789CT"))
{
    Error_Handler();
}
    while (1)
    {
        __WFI();
    }
}
