// Native ST7789-i80 panel driver for the T-HMI (ESP32-S3, 320x240 ST7789
// over 8-bit parallel i80 DMA). Register-level port of the vendored fork:
// pins/sequence from User_Setups/Setup207_LilyGo_T_HMI.h +
// TFT_Drivers/ST7789_Init.h (first, non-INIT_SEQUENCE_3 variant), bus macros
// from the fork's ESP32-S3 processor header, pushRectI80 from the fork's
// main source.
#include "panel.hpp"

#if defined(ESP32) || defined(ESP_PLATFORM)

#include <Arduino.h>
#include "constants.h"

#include <esp_heap_caps.h>
#include <esp_lcd_io_i80.h>
#include <esp_lcd_panel_io.h>
#include <esp_rom_gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <soc/clk_tree_defs.h>
#include <soc/gpio_sig_map.h>
#include <driver/gpio.h>
#include <hal/gpio_ll.h>
#include <driver/spi_master.h>
#include <soc/spi_reg.h>

#include <cstring>
#include <mutex>

// This driver is the 8-bit parallel i80 panel (Setup207: TFT_PARALLEL_8_BIT);
// the define lets panelPresentRectI80 keep the fork's exact build conditional.
#define TFT_PARALLEL_8_BIT 1

// Pins: User_Setups/Setup207_LilyGo_T_HMI.h (ST7789, 8-bit parallel, no CS line)
#define PANEL_D0 48
#define PANEL_D1 47
#define PANEL_D2 39
#define PANEL_D3 40
#define PANEL_D4 41
#define PANEL_D5 42
#define PANEL_D6 45
#define PANEL_D7 46
#define PANEL_CS 6
#define PANEL_DC 7
#define PANEL_RST -1   // toggles on startup in the fork -> software reset
#define PANEL_WR 8
#define PANEL_RD -1
#define PANEL_BL 38

// ST7789 commands (TFT_Drivers/ST7789_Defines.h)
#define ST_SWRESET  0x01
#define ST_SLPIN    0x10
#define ST_SLPOUT   0x11
#define ST_NORON    0x13
#define ST_INVOFF   0x20
#define ST_INVON    0x21
#define ST_CASET    0x2A
#define ST_RASET    0x2B
#define ST_RAMWR    0x2C
#define ST_DISPON   0x29
#define ST_MADCTL   0x36
#define ST_COLMOD   0x3A
#define ST_RAMCTRL  0xB0
#define ST_PORCTRL  0xB2
#define ST_GCTRL    0xB7
#define ST_VCOMS    0xBB
#define ST_LCMCTRL  0xC0
#define ST_VDVVRHEN 0xC2
#define ST_VRHS     0xC3
#define ST_VDVSET   0xC4
#define ST_FRCTR2   0xC6
#define ST_PWCTRL1  0xD0
#define ST_PVGAM    0xE0
#define ST_NVGAM    0xE1
// TFT_MADCTL flags; Setup207 selects TFT_RGB_ORDER TFT_BGR
#define MAD_MY  0x80
#define MAD_MX  0x40
#define MAD_MV  0x20
#define MAD_BGR 0x08

/* ST7789 8080 write cycle: TWC min 66 ns (ST7789V) / 16 ns (ST7789V3) — the
 * old "450 ns" note was TRCFM (read from frame memory), not the write cycle.
 * LCD_CAM runs off PLL_F160M with the mandatory group /2 -> 80 MHz resolution;
 * I80_PCLK_HZ steps are 80/k: 40 (k=2), 26.7 (k=3), 20 (k=4). DEVICE VERDICT
 * 2026-12-29: 40 MHz (25 ns cycle) corrupts the panel — image doubled and
 * squished, colors broken, black blocks at chunk boundaries — this module
 * does not tolerate it; 20 MHz (50 ns) is the known-good operating point and
 * ships. The pre-upgrade "40-53 MB/s effective" was never a verified panel
 * operating point (likely an unapplied/default prescaler regime), so it is
 * not evidence of tolerance. 26.7 MHz (37.5 ns) is the only untested rung
 * between the two — a gamble, one flash to test. */
#define I80_PCLK_HZ    20000000
#define I80_MAX_CHUNK  8192      // GDMA chunk size and bounce buffer size. 24576 cost ~97.5KB
                                 // internal (2x bounce + GDMA) at first present and starved the
                                 // BLE controller+NimBLE host on IDF 5.5.5; present is bus-bound.

static int32_t panelW = 240;  // set by panelSetRotation (init runs portrait first)
static int32_t panelH = 320;
static bool panelLocked = true;          // CS idle-high bookkeeping (fork: locked)
static bool panelInTransaction = false;
static bool panelLockTransaction = false;
static std::mutex panelBusMutex;

// Data-bus set-mask lookup table (fork: PARALLEL_INIT_TFT_DATA_BUS; D0 >= 32
// so all data bits live in the out1 register)
static uint32_t xset_mask[256];

#define MASK_OFFSET 32
#define GPIO_CLR_REG GPIO.out1_w1tc.val
#define GPIO_SET_REG GPIO.out1_w1ts.val

#define DC_C GPIO.out_w1tc = (1 << PANEL_DC)
#define DC_D GPIO.out_w1ts = (1 << PANEL_DC)
#define CS_L GPIO.out_w1tc = (1 << PANEL_CS)
#define CS_H GPIO.out_w1ts = (1 << PANEL_CS)
#define WR_L GPIO.out_w1tc = (1 << PANEL_WR)
#define WR_H GPIO.out_w1ts = (1 << PANEL_WR)

#define GPIO_DIR_MASK ((1 << (PANEL_D0-MASK_OFFSET)) | (1 << (PANEL_D1-MASK_OFFSET)) | \
                       (1 << (PANEL_D2-MASK_OFFSET)) | (1 << (PANEL_D3-MASK_OFFSET)) | \
                       (1 << (PANEL_D4-MASK_OFFSET)) | (1 << (PANEL_D5-MASK_OFFSET)) | \
                       (1 << (PANEL_D6-MASK_OFFSET)) | (1 << (PANEL_D7-MASK_OFFSET)))

// WR < 32 while D0 >= 32: fork clears the data bits and then the write line
// sequentially (GPIO_OUT_CLR_MASK expands to "(GPIO_DIR_MASK); WR_L")
#define GPIO_OUT_CLR_MASK (GPIO_DIR_MASK); WR_L

#define set_mask(C) xset_mask[C]

#define tft_Write_8(C)  GPIO_CLR_REG =  GPIO_OUT_CLR_MASK; GPIO_SET_REG = set_mask((uint8_t)(C)); WR_H

#define tft_Write_16(C) GPIO_CLR_REG = GPIO_OUT_CLR_MASK; GPIO_SET_REG = set_mask((uint8_t) ((C) >> 8)); WR_H; \
                        GPIO_CLR_REG = GPIO_OUT_CLR_MASK; GPIO_SET_REG = set_mask((uint8_t) ((C) >> 0)); WR_H

#define tft_Write_32C(C,D) GPIO_CLR_REG = GPIO_OUT_CLR_MASK; GPIO_SET_REG = set_mask((uint8_t) ((C) >> 8)); WR_H; \
                           GPIO_CLR_REG = GPIO_OUT_CLR_MASK; GPIO_SET_REG = set_mask((uint8_t) ((C) >> 0)); WR_H; \
                           GPIO_CLR_REG = GPIO_OUT_CLR_MASK; GPIO_SET_REG = set_mask((uint8_t) ((D) >> 8)); WR_H; \
                           GPIO_CLR_REG = GPIO_OUT_CLR_MASK; GPIO_SET_REG = set_mask((uint8_t) ((D) >> 0)); WR_H

static inline void begin_tft_write(void) {
  if (panelLocked) {
    panelLocked = false;
    CS_L;
  }
}

static inline void end_tft_write(void) {
  if (!panelInTransaction) {
    if (!panelLocked) {
      panelLocked = true;
      CS_H;
    }
  }
}

static void panelWriteCommand(uint8_t c) {
  begin_tft_write();
  DC_C;
  tft_Write_8(c);
  DC_D;
  end_tft_write();
}

static void panelWriteData(uint8_t d) {
  begin_tft_write();
  DC_D;
  tft_Write_8(d);
  CS_L;  // fork: allow more hold time for low VDI rail
  end_tft_write();
}

// Chip select stays low, call begin_tft_write first (fork: setWindow)
static void panelSetWindow(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
  DC_C; tft_Write_8(ST_CASET);
  DC_D; tft_Write_32C(x0, x1);
  DC_C; tft_Write_8(ST_RASET);
  DC_D; tft_Write_32C(y0, y1);
  DC_C; tft_Write_8(ST_RAMWR);
  DC_D;
}

// fork: pushBlock (8-bit parallel variant)
static void panelPushBlock(uint16_t color, uint32_t len) {
  if ((color >> 8) == (color & 0x00FF)) {
    if (!len) return;
    tft_Write_16(color);
    while (--len) {WR_L; WR_H; WR_L; WR_H;}
  } else {
    while (len--) {tft_Write_16(color);}
  }
}

// fork: fillRect clipped to the (full) viewport
static void panelFillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
  if (x >= panelW || y >= panelH) return;
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if ((x + w) > panelW) w = panelW - x;
  if ((y + h) > panelH) h = panelH - y;
  if ((w < 1) || (h < 1)) return;

  begin_tft_write();
  panelSetWindow(x, y, x + w - 1, y + h - 1);
  panelPushBlock((uint16_t)color, (uint32_t)(w * h));
  end_tft_write();
}

void panelFillScreen(uint32_t color) {
  panelFillRect(0, 0, panelW, panelH, color);
}

void panelSleepIn() {
  panelWriteCommand(ST_SLPIN);
}

void panelSleepOut() {
  panelWriteCommand(ST_SLPOUT);
}

void panelInvert(bool invert) {
  // fork: invertDisplay sends the command twice
  panelWriteCommand(invert ? ST_INVON : ST_INVOFF);
  panelWriteCommand(invert ? ST_INVON : ST_INVOFF);
}

// fork: setRotation, ST7789 variant (Setup207: no CGRAM_OFFSET)
static void panelSetRotation(uint8_t m) {
  begin_tft_write();
  panelWriteCommand(ST_MADCTL);
  switch (m % 4) {
    case 0:
      panelWriteData(MAD_BGR);
      panelW = 240; panelH = 320;
      break;
    case 1:
      panelWriteData(MAD_MX | MAD_MV | MAD_BGR);
      panelW = 320; panelH = 240;
      break;
    case 2:
      panelWriteData(MAD_MX | MAD_MY | MAD_BGR);
      panelW = 240; panelH = 320;
      break;
    case 3:
      panelWriteData(MAD_MV | MAD_MY | MAD_BGR);
      panelW = 320; panelH = 240;
      break;
  }
  end_tft_write();
}

// fork: i80 LCD_CAM + GDMA bus (fork pushRectI80 block). The fork
// gates the whole i80 path + pushRectI80 on this exact conditional; the #else
// stub (fork ~6627) is the non-i80 fallback.
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(TFT_PARALLEL_8_BIT)
static esp_lcd_i80_bus_handle_t  i80Bus = nullptr;
static esp_lcd_panel_io_handle_t i80Io = nullptr;
static uint8_t* i80Bounce[2] = { nullptr, nullptr };
static size_t i80ChunkBytes = 0;
static SemaphoreHandle_t i80DoneSem = nullptr;
static uint32_t i80InitLastTryMs = 0;
static bool i80Broken = false; // a half-finished transfer leaves the bus unusable, disable further attempts
static bool i80TransferPending = false;
static bool i80TransferOk = true;
static bool i80TransactionPending = false;
static bool i80PinsRouted = false;
static size_t i80BounceNext = 0;

static bool IRAM_ATTR i80TransDoneCb(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t* edata, void* ctx) {
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(i80DoneSem, &woken);
  return woken == pdTRUE;
}

static void i80RoutePins(bool toPeripheral) {
  const int pins[10] = { PANEL_D0, PANEL_D1, PANEL_D2, PANEL_D3, PANEL_D4, PANEL_D5, PANEL_D6, PANEL_D7, PANEL_DC, PANEL_WR };
  const uint32_t sigs[10] = { LCD_DATA_OUT0_IDX, LCD_DATA_OUT1_IDX, LCD_DATA_OUT2_IDX, LCD_DATA_OUT3_IDX,
                              LCD_DATA_OUT4_IDX, LCD_DATA_OUT5_IDX, LCD_DATA_OUT6_IDX, LCD_DATA_OUT7_IDX,
                              LCD_DC_IDX, LCD_PCLK_IDX };
  for (int i = 0; i < 10; i++) {
    if (pins[i] < 0) continue;
    esp_rom_gpio_connect_out_signal(pins[i], toPeripheral ? sigs[i] : SIG_GPIO_OUT_IDX, false, false);
  }
}

// Retry instead of latch: a transient internal-heap squeeze at the first
// present must not kill the display permanently (black-screen forensics).
static bool i80InitBus() {
  if (i80Io) return true;
  const uint32_t nowMs = millis();
  if (i80InitLastTryMs != 0 && nowMs - i80InitLastTryMs < 1000) return false;
  i80InitLastTryMs = nowMs;
  if (!i80DoneSem) i80DoneSem = xSemaphoreCreateCounting(16, 0); // one credit per completed chunk
  if (!i80DoneSem) { Serial.println("panel i80: done semaphore alloc failed"); return false; }
  esp_lcd_i80_bus_config_t bus_cfg = {};
  bus_cfg.dc_gpio_num = PANEL_DC;
  bus_cfg.wr_gpio_num = PANEL_WR;
  bus_cfg.clk_src = LCD_CLK_SRC_DEFAULT;
  bus_cfg.bus_width = 8;
  bus_cfg.max_transfer_bytes = I80_MAX_CHUNK;
  const int dataPins[8] = { PANEL_D0, PANEL_D1, PANEL_D2, PANEL_D3, PANEL_D4, PANEL_D5, PANEL_D6, PANEL_D7 };
  for (int i = 0; i < 8; i++) bus_cfg.data_gpio_nums[i] = dataPins[i];
  esp_err_t err = esp_lcd_new_i80_bus(&bus_cfg, &i80Bus);
  i80RoutePins(false); // bus creation ends by routing the pads to peripheral signals; restore so bit-banging works no matter what
  if (err != ESP_OK) {
    i80Bus = nullptr;
    Serial.printf("panel i80: i80 bus create failed (%s)\n", esp_err_to_name(err));
    return false;
  }
  esp_lcd_panel_io_i80_config_t io_cfg = {};
  io_cfg.cs_gpio_num = -1;            // CS stays under manual control
  io_cfg.pclk_hz = I80_PCLK_HZ;
  io_cfg.trans_queue_depth = 2;       // lets the CPU keep one chunk queued ahead of the DMA
  io_cfg.on_color_trans_done = i80TransDoneCb;
  io_cfg.lcd_cmd_bits = 8;
  io_cfg.lcd_param_bits = 8;
  io_cfg.dc_levels.dc_data_level = 1; // D/C high while color data streams
  err = esp_lcd_new_panel_io_i80(i80Bus, &io_cfg, &i80Io);
  if (err != ESP_OK) {
    esp_lcd_del_i80_bus(i80Bus); i80Bus = nullptr; i80Io = nullptr;
    i80RoutePins(false);
    Serial.printf("panel i80: panel io create failed (%s)\n", esp_err_to_name(err));
    return false;
  }
  const size_t chunkSizes[3] = { I80_MAX_CHUNK, 4096, 2048 }; // smaller fallbacks for a fragmented internal heap
  for (int c = 0; c < 3 && !i80Bounce[0]; c++) {
    i80ChunkBytes = chunkSizes[c];
    i80Bounce[0] = (uint8_t*)esp_lcd_i80_alloc_draw_buffer(i80Io, i80ChunkBytes, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    i80Bounce[1] = (uint8_t*)esp_lcd_i80_alloc_draw_buffer(i80Io, i80ChunkBytes, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    if (!i80Bounce[0] || !i80Bounce[1]) {
      free(i80Bounce[0]); free(i80Bounce[1]); i80Bounce[0] = i80Bounce[1] = nullptr;
    }
  }
  if (!i80Bounce[0]) {
    // Teardown for a safe retry: keeping the bus would double-create it next attempt.
    esp_lcd_del_i80_bus(i80Bus); i80Bus = nullptr;
    i80Io = nullptr;
    Serial.println("panel i80: bounce buffer alloc failed");
    return false;
  }
  Serial.printf("panel i80: LCD_CAM bus ready (pclk %d Hz, chunk %d)\n", I80_PCLK_HZ, (int)i80ChunkBytes);
  return true;
}

static bool panelPresentRectI80WaitLocked() {
  if (!i80TransferPending) return i80TransferOk;
  if (xSemaphoreTake(i80DoneSem, pdMS_TO_TICKS(500)) != pdTRUE) {
    i80TransferOk = false;
    return false;
  }
  i80TransferPending = false;
  if (i80PinsRouted) {
    i80RoutePins(false);
    i80PinsRouted = false;
  }
  return true;
}

static void panelPresentRectI80EndTransactionLocked() {
  if (!i80TransactionPending) return;
  if (i80PinsRouted) {
    i80RoutePins(false);
    i80PinsRouted = false;
  }
  panelInTransaction = panelLockTransaction;
  end_tft_write();
  i80TransactionPending = false;
}

static bool panelPresentRectI80FailLocked() {
  panelPresentRectI80EndTransactionLocked();
  Serial.println("panel i80: transfer stalled, re-init panel and retry i80");
  panelInit();
  i80TransferPending = false;
  i80PinsRouted = false;
  i80TransactionPending = false;
  i80TransferOk = true;
  i80BounceNext = 0;
  return false;
}

static bool panelPresentRectI80Finalize() {
  if (!panelPresentRectI80WaitLocked()) return panelPresentRectI80FailLocked();
  panelPresentRectI80EndTransactionLocked();
  i80TransferOk = true;
  return true;
}

extern "C" bool panelPresentRectI80Async(int32_t x, int32_t y, int32_t w, int32_t h,
                                         const uint16_t* pixels) {
  const uint16_t* data = pixels;
  if (!data || w <= 0 || h <= 0 || x < 0 || y < 0) return false;
  if (x + w > panelW || y + h > panelH) return false;
  std::lock_guard<std::mutex> busLock(panelBusMutex);
  if (i80Broken || !i80InitBus()) return false;
  if (!i80TransferPending) i80BounceNext = 0;

  size_t rowBytes = (size_t)w * 2;
  int rows = 0;
  for (int g = (int)(i80ChunkBytes / rowBytes); g >= 1; g--) {
    if (((size_t)g * rowBytes % 64) == 0 && h % g == 0) { rows = g; break; }
  }
  if (!rows) return false;
  size_t chunk = (size_t)rows * rowBytes;
  size_t nchunks = (size_t)h / rows;
  const uint8_t* src = (const uint8_t*)data;

  begin_tft_write();
  panelInTransaction = true;
  i80TransactionPending = true;

  for (size_t ci = 0; ci < nchunks; ci++) {
    uint8_t* buf = i80Bounce[i80BounceNext];
    memcpy(buf, src + ci * chunk, chunk);
    i80BounceNext ^= 1;
    if (ci || i80TransferPending) {
      if (!panelPresentRectI80WaitLocked()) return panelPresentRectI80FailLocked();
    }
    panelSetWindow(x, y + (int32_t)ci * rows, x + w - 1, y + (int32_t)ci * rows + rows - 1);
    i80RoutePins(true);
    i80PinsRouted = true;
    if (esp_lcd_panel_io_tx_color(i80Io, ST_RAMWR, buf, chunk) != ESP_OK) {
      i80TransferOk = false;
      return panelPresentRectI80FailLocked();
    }
    i80TransferPending = true;
  }
  return true;
}

extern "C" bool panelPresentRectI80Drain() {
  std::lock_guard<std::mutex> busLock(panelBusMutex);
  return panelPresentRectI80Finalize();
}

extern "C" bool panelPresentRectI80(int32_t x, int32_t y, int32_t w, int32_t h,
                                    const uint16_t* pixels) {
  if (!panelPresentRectI80Async(x, y, w, h, pixels)) return false;
  return panelPresentRectI80Drain();
}
#else
// fork pushRectI80 #else variant (~6627): non-i80 target, present unavailable.
extern "C" bool panelPresentRectI80(int32_t x, int32_t y, int32_t w, int32_t h,
                                    const uint16_t* pixels) {
  (void)x; (void)y; (void)w; (void)h; (void)pixels;
  return false;
}
extern "C" bool panelPresentRectI80Async(int32_t x, int32_t y, int32_t w, int32_t h,
                                         const uint16_t* pixels) {
  return panelPresentRectI80(x, y, w, h, pixels);
}
extern "C" bool panelPresentRectI80Drain() { return true; }
#endif

void panelInit() {
  // fork: initBus()
  pinMode(PANEL_CS, OUTPUT);
  digitalWrite(PANEL_CS, HIGH); // Chip select high (inactive)
  pinMode(PANEL_WR, OUTPUT);
  digitalWrite(PANEL_WR, HIGH); // Set write strobe high (inactive)
  pinMode(PANEL_DC, OUTPUT);
  digitalWrite(PANEL_DC, HIGH); // Data/Command high = data mode
  // TFT_RST / TFT_RD are -1 on this panel: skipped
  pinMode(PANEL_D0, OUTPUT); digitalWrite(PANEL_D0, HIGH);
  pinMode(PANEL_D1, OUTPUT); digitalWrite(PANEL_D1, HIGH);
  pinMode(PANEL_D2, OUTPUT); digitalWrite(PANEL_D2, HIGH);
  pinMode(PANEL_D3, OUTPUT); digitalWrite(PANEL_D3, HIGH);
  pinMode(PANEL_D4, OUTPUT); digitalWrite(PANEL_D4, HIGH);
  pinMode(PANEL_D5, OUTPUT); digitalWrite(PANEL_D5, HIGH);
  pinMode(PANEL_D6, OUTPUT); digitalWrite(PANEL_D6, HIGH);
  pinMode(PANEL_D7, OUTPUT); digitalWrite(PANEL_D7, HIGH);

  // fork: PARALLEL_INIT_TFT_DATA_BUS
  for (int32_t c = 0; c < 256; c++) {
    xset_mask[c] = 0;
    if (c & 0x01) xset_mask[c] |= (1 << (PANEL_D0 - MASK_OFFSET));
    if (c & 0x02) xset_mask[c] |= (1 << (PANEL_D1 - MASK_OFFSET));
    if (c & 0x04) xset_mask[c] |= (1 << (PANEL_D2 - MASK_OFFSET));
    if (c & 0x08) xset_mask[c] |= (1 << (PANEL_D3 - MASK_OFFSET));
    if (c & 0x10) xset_mask[c] |= (1 << (PANEL_D4 - MASK_OFFSET));
    if (c & 0x20) xset_mask[c] |= (1 << (PANEL_D5 - MASK_OFFSET));
    if (c & 0x40) xset_mask[c] |= (1 << (PANEL_D6 - MASK_OFFSET));
    if (c & 0x80) xset_mask[c] |= (1 << (PANEL_D7 - MASK_OFFSET));
  }

  panelLockTransaction = false;
  panelInTransaction = false;
  panelLocked = true;

  // fork: init() — TFT_RST is -1, so software reset
  panelWriteCommand(ST_SWRESET);
  delay(150); // Wait for reset to complete
  begin_tft_write();

  // Ported verbatim from TFT_Drivers/ST7789_Init.h (first variant; the
  // INIT_SEQUENCE_3 variant belongs to Setup206/T-Display-S3, not this board)
  panelFillScreen(0xF800); // fillScreen(TFT_RED), portrait frame as in the fork
  panelWriteCommand(ST_SLPOUT);   // Sleep out
  delay(120);

  panelWriteCommand(ST_NORON);    // Normal display mode on

  panelWriteCommand(ST_MADCTL);
  panelWriteData(MAD_BGR);

  // JLX240 display datasheet
  panelWriteCommand(0xB6);
  panelWriteData(0x0A);
  panelWriteData(0x82);

  panelWriteCommand(ST_RAMCTRL);
  panelWriteData(0x00);
  panelWriteData(0xE0); // 5 to 6-bit conversion: r0 = r5, b0 = b5

  panelWriteCommand(ST_COLMOD);
  panelWriteData(0x55);
  delay(10);

  panelWriteCommand(ST_PORCTRL);
  panelWriteData(0x0c);
  panelWriteData(0x0c);
  panelWriteData(0x00);
  panelWriteData(0x33);
  panelWriteData(0x33);

  panelWriteCommand(ST_GCTRL);      // Voltages: VGH / VGL
  panelWriteData(0x35);

  panelWriteCommand(ST_VCOMS);
  panelWriteData(0x28);             // JLX240 display datasheet

  panelWriteCommand(ST_LCMCTRL);
  panelWriteData(0x0C);

  panelWriteCommand(ST_VDVVRHEN);
  panelWriteData(0x01);
  panelWriteData(0xFF);

  panelWriteCommand(ST_VRHS);       // voltage VRHS
  panelWriteData(0x10);

  panelWriteCommand(ST_VDVSET);
  panelWriteData(0x20);

  panelWriteCommand(ST_FRCTR2);
  panelWriteData(0x0f);

  panelWriteCommand(ST_PWCTRL1);
  panelWriteData(0xa4);
  panelWriteData(0xa1);

  panelWriteCommand(ST_PVGAM);
  panelWriteData(0xd0);
  panelWriteData(0x00);
  panelWriteData(0x02);
  panelWriteData(0x07);
  panelWriteData(0x0a);
  panelWriteData(0x28);
  panelWriteData(0x32);
  panelWriteData(0x44);
  panelWriteData(0x42);
  panelWriteData(0x06);
  panelWriteData(0x0e);
  panelWriteData(0x12);
  panelWriteData(0x14);
  panelWriteData(0x17);

  panelWriteCommand(ST_NVGAM);
  panelWriteData(0xd0);
  panelWriteData(0x00);
  panelWriteData(0x02);
  panelWriteData(0x07);
  panelWriteData(0x0a);
  panelWriteData(0x28);
  panelWriteData(0x31);
  panelWriteData(0x54);
  panelWriteData(0x47);
  panelWriteData(0x0e);
  panelWriteData(0x1c);
  panelWriteData(0x17);
  panelWriteData(0x1b);
  panelWriteData(0x1e);

  panelWriteCommand(ST_INVON);

  panelWriteCommand(ST_CASET);    // Column address set
  panelWriteData(0x00);
  panelWriteData(0x00);
  panelWriteData(0x00);
  panelWriteData(0xEF);           // 239

  panelWriteCommand(ST_RASET);    // Row address set
  panelWriteData(0x00);
  panelWriteData(0x00);
  panelWriteData(0x01);
  panelWriteData(0x3F);           // 319

  end_tft_write();
  delay(120);
  begin_tft_write();

  panelWriteCommand(ST_DISPON);   // Display on
  delay(120);

  // Turn on the back-light LED (fork: ST7789_Init.h TFT_BL block)
  digitalWrite(PANEL_BL, HIGH);
  pinMode(PANEL_BL, OUTPUT);

  // fork: init() — Setup207 defines TFT_INVERSION_OFF
  panelWriteCommand(ST_INVOFF);

  end_tft_write();

  // fork: init() ends with setRotation(rotation) (default 0), then the sketch
  // applies SCREEN_ROTATION (3) — both preserved.
  panelSetRotation(0);
  panelSetRotation(SCREEN_ROTATION);
}

#else  // host (PEPitCompat): minimal seam, present path lives in gfx_backend.cpp

#include <cstring>

extern uint16_t* sdl_tft_buffer;  // shim/sdl_panel.hpp (host panel driver)
extern bool sdl_invert;

extern "C" bool panelPresentRectI80(int32_t x, int32_t y, int32_t w, int32_t h,
                                    const uint16_t* pixels) {
  (void)x; (void)y; (void)w; (void)h; (void)pixels;
  return false;  // host presents via gfxBackendPresentStrip -> sdl_tft_buffer
}

extern "C" bool panelPresentRectI80Async(int32_t x, int32_t y, int32_t w, int32_t h,
                                         const uint16_t* pixels) {
  return panelPresentRectI80(x, y, w, h, pixels);
}

extern "C" bool panelPresentRectI80Drain() { return true; }

void panelInit() {}

void panelFillScreen(uint32_t color) {
  if (!sdl_tft_buffer) return;
  // sdl_tft_buffer holds PANEL byte order (flushSDL stages the swap to native)
  uint16_t c = __builtin_bswap16((uint16_t)color);
  for (size_t i = 0; i < 320u * 240u; i++) sdl_tft_buffer[i] = c;
}

void panelSleepIn() {}

void panelSleepOut() {}

void panelInvert(bool invert) { sdl_invert = invert; }

#endif