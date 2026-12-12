/* lcdspi.cpp —— 给 LCD 提供 Arduino SPIClass 硬件 SPI（C 桥接）
 * 用 HSPI（Arduino 里叫 HSPI），引脚 SCK=14 MOSI=13，CS 手动。
 * display.c 是 C 文件，通过 extern "C" 接口调用这里。 */
#include <SPI.h>
#include "config.h"

static SPIClass lcd_spi(HSPI);
static int s_ok = 0;

extern "C" void lcd_spi_init(void)
{
    lcd_spi.begin(PIN_LCD_SCK, -1, PIN_LCD_MOSI, -1);
    lcd_spi.setFrequency(40000000);
    s_ok = 1;
}

extern "C" void lcd_spi_byte(uint8_t b)
{
    if (s_ok) {
        lcd_spi.transfer(b);
    }
}

extern "C" void lcd_spi_bytes(const uint8_t *p, int n)
{
    if (!s_ok) {
        return;
    }
    while (n > 0) {
        int c = n > 4096 ? 4096 : n;
        lcd_spi.writeBytes(p, c);
        p += c;
        n -= c;
    }
}
