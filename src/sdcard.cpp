/* ==========================================================================
 * sdcard.cpp —— TF 卡（MicroSD，SPI 模式）
 *
 *   引脚（官方规格书）：
 *     CS=IO5  SCK=IO18  MOSI=IO23  MISO=IO19
 *   挂载到 /sd，文字存成 /sd/text.txt —— 不限量 + 断电不丢。
 *   这个文件必须是 .cpp：Arduino 的 SD 库是 C++ 类。
 * ========================================================================== */
#include "sdcard.h"
#include "config.h"

#include <stdio.h>

#include "SD.h"

static int s_ok = 0;
static SPIClass s_sdspi(VSPI);   /* SD 引脚 18/23/19 是 VSPI 的 IOMUX，用 VSPI 外设 */

void sd_init(void)
{
    s_sdspi.begin(PIN_SD_SCK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);

    if (!SD.begin(PIN_SD_CS, s_sdspi)) {
        printf("TF 卡：没插或挂载失败（文字仍可用，只是不落卡、有字数上限）\n");
        s_ok = 0;
        return;
    }
    s_ok = 1;

    uint64_t total = SD.totalBytes();
    uint64_t used = SD.usedBytes();
    printf("TF 卡已挂载：共 %.1f GB，已用 %.1f MB\n",
           total / 1e9, used / 1e6);
}

int sd_available(void)
{
    return s_ok;
}
