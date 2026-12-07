// SquachWatch-CYD — the CO5300 AMOLED over QSPI. See co5300_qspi.h.
#include "co5300_qspi.h"
#if defined(WS_AMOLED_206)
#include <Arduino.h>
#include <string.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>

namespace Co5300 {

// 40 MHz to start: these pins go through the GPIO matrix, not the IO_MUX
// the ST77922 used. Waveshare's own examples run 80 MHz on the same pins;
// try -DSQW_QSPI_HZ=80000000 once the picture is right.
#ifndef SQW_QSPI_HZ
#define SQW_QSPI_HZ 40000000
#endif
static const uint32_t QSPI_HZ = SQW_QSPI_HZ;
static const uint8_t  CMD_1W = 0x02, CMD_4W = 0x32;
static const uint8_t  RAM_WRITE = 0x2C, RAM_CONTINUE = 0x3C;

static spi_device_handle_t   s_dev = nullptr;
static bool                  s_ready = false;
static bool                  s_inFlight = false;
static spi_transaction_ext_t s_tx;              // the one pixel transfer in flight
static uint16_t*             s_fill = nullptr;  // a DMA-capable run of one colour, for fillRect
static const size_t          FILL_PX = 2048;

// Arduino_GFX's co5300_init_operations, which Waveshare's examples use, as a
// stream: register, byte count, milliseconds to wait after, the bytes. Far
// shorter than the ST77922's: the AMOLED's timing and gamma live in the
// panel's own OTP. No 0x21 (inversion) here; the quadrant test decides.
static const uint8_t INIT[] = {
    0x11, 0, 120,          // sleep out
    0xFE, 1, 0,  0x00,     // command page 0 (user commands)
    0xC4, 1, 0,  0x80,     // SPI mode control: QSPI
    0x3A, 1, 0,  0x55,     // 16 bits a pixel
    0x53, 1, 0,  0x20,     // brightness control on
    0x63, 1, 0,  0xFF,     // high-brightness-mode ceiling
    0x29, 0, 0,            // display on
    0x51, 1, 0,  0xD0,     // brightness
    0x58, 1, 0,  0x00,     // sunlight contrast enhancement off
    0x36, 1, 0,  0x00,     // MADCTL: portrait, RGB
};

bool ready() { return s_ready; }

// The app draws only the inset frame, so the border around it is never
// written and would show whatever the panel's memory held at power-on (a
// green stripe down the right edge, seen 2026-12-06). The whole glass to
// black, once, before anything draws. Raw controller coordinates: columns
// GLASS_COL..GLASS_COL+409, rows 0..501, all even-aligned.
static void clearGlass() {
    if (!s_fill) return;
    for (size_t i = 0; i < FILL_PX; i++) s_fill[i] = 0;
    const int16_t x0 = GLASS_COL, x1 = GLASS_COL + GLASS_W - 1;
    const int16_t y0 = GLASS_ROW, y1 = GLASS_ROW + GLASS_H - 1;
    const uint8_t xs[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    const uint8_t ys[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
    writeReg(0x2A, xs, 4);
    writeReg(0x2B, ys, 4);
    size_t left = (size_t)GLASS_W * (size_t)GLASS_H;
    bool first = true;
    while (left) {
        const size_t n = left < FILL_PX ? left : FILL_PX;
        queuePixels(s_fill, n, first);
        first = false;
        left -= n;
    }
    wait();
}

void reinit() {
    if (!s_ready) return;
    for (size_t i = 0; i < sizeof INIT;) {
        const uint8_t reg = INIT[i], n = INIT[i + 1], ms = INIT[i + 2];
        writeReg(reg, INIT + i + 3, n);
        if (ms) delay(ms);
        i += 3 + n;
    }
}

// A one-lane command: `reg` in the address, `len` bytes after. Synchronous.
void writeReg(uint8_t reg, const uint8_t* data, size_t len) {
    if (!s_ready) return;
    wait();
    spi_transaction_ext_t t;
    memset(&t, 0, sizeof t);
    t.base.flags     = SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR;
    t.base.cmd       = CMD_1W;
    t.base.addr      = (uint32_t)reg << 8;
    t.command_bits   = 8;
    t.address_bits   = 24;
    // Small, and copied to the stack: INIT lives in flash, which DMA cannot
    // read, and the driver copies anything this short into its own space.
    uint8_t tmp[16];
    if (len) {
        if (len > sizeof tmp) len = sizeof tmp;
        memcpy(tmp, data, len);
        t.base.tx_buffer = tmp;
        t.base.length    = 8 * len;
    }
    spi_device_polling_transmit(s_dev, &t.base);
}

bool begin() {
    if (s_ready) return true;

    // Hardware reset first, with Arduino_CO5300's timing: high, low, high.
    pinMode(IO_RST, OUTPUT);
    digitalWrite(IO_RST, HIGH); delay(10);
    digitalWrite(IO_RST, LOW);  delay(200);
    digitalWrite(IO_RST, HIGH); delay(200);

    spi_bus_config_t bus;
    memset(&bus, 0, sizeof bus);
    bus.mosi_io_num     = IO_D0;
    bus.miso_io_num     = IO_D1;
    bus.sclk_io_num     = IO_SCLK;
    bus.quadwp_io_num   = IO_D2;
    bus.quadhd_io_num   = IO_D3;
    bus.data4_io_num    = -1;
    bus.data5_io_num    = -1;
    bus.data6_io_num    = -1;
    bus.data7_io_num    = -1;
    bus.max_transfer_sz = (int)(MAX_PIXELS * 2 + 8);
    // No SPICOMMON_BUSFLAG_IOMUX_PINS: these pins are not SPI2's IO_MUX
    // set, and asking for it would make the driver refuse to start.
    bus.flags           = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD;
    esp_err_t r = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (r != ESP_OK) { Serial.printf("[co5300] bus would not start: %d\n", (int)r); return false; }
    spi_device_interface_config_t dev;
    memset(&dev, 0, sizeof dev);
    dev.command_bits   = 0;      // set per transaction
    dev.address_bits   = 0;
    dev.mode           = 0;
    dev.clock_speed_hz = (int)QSPI_HZ;
    dev.spics_io_num   = IO_CS;
    dev.flags          = SPI_DEVICE_HALFDUPLEX;
    dev.queue_size     = 4;
    r = spi_bus_add_device(SPI2_HOST, &dev, &s_dev);
    if (r != ESP_OK) { Serial.printf("[co5300] device would not add: %d\n", (int)r); return false; }
    s_fill = (uint16_t*)heap_caps_malloc(FILL_PX * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_ready = true;
    reinit();
    clearGlass();
    Serial.printf("[co5300] up: %dx%d at glass +%d,+%d over QSPI at %lu MHz, fill run %s\n",
                  (int)PANEL_W, (int)PANEL_H, (int)INSET_X, (int)INSET_Y,
                  (unsigned long)(QSPI_HZ / 1000000), s_fill ? "ready" : "NOT allocated");
#if defined(SQW_QSPI_TEST)
    // Bring-up only (-DSQW_QSPI_TEST=1): four quadrants in the panel's own
    // frame, three seconds, before anything else draws. Top-left red,
    // top-right green, bottom-left blue, bottom-right white. Says whether
    // the direct path puts the right colour in the right place, with no
    // frame push in the picture. A quarter of the frame each: even edges.
    const int16_t hw = PANEL_W / 2, hh = PANEL_H / 2;
    fillRect(0,  0,  hw, hh, 0xF800);
    fillRect(hw, 0,  hw, hh, 0x07E0);
    fillRect(0,  hh, hw, hh, 0x001F);
    fillRect(hw, hh, hw, hh, 0xFFFF);
    Serial.println("[co5300] TEST: red | green over blue | white, portrait, for 3 s");
    delay(3000);
#endif
    return true;
}

void setWindow(int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    x0 += COL_OFF; x1 += COL_OFF;
    y0 += ROW_OFF; y1 += ROW_OFF;
    const uint8_t xs[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    const uint8_t ys[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
    writeReg(0x2A, xs, 4);
    writeReg(0x2B, ys, 4);
}

void wait() {
    if (!s_inFlight) return;
    spi_transaction_t* done = nullptr;
    spi_device_get_trans_result(s_dev, &done, portMAX_DELAY);
    s_inFlight = false;
}

bool queuePixels(const uint16_t* dma, size_t count, bool first) {
    if (!s_ready || !count) return false;
    if (count > MAX_PIXELS) count = MAX_PIXELS;
    // Memory write is opened with a bare 0x2C on one lane, and every run of
    // pixels after it goes behind 0x3C, continue: what Arduino_GFX does on
    // this panel too (writeAddrWindow ends with RAMWR; writePixels sends
    // 0x3C). If the first frame comes out wrong, try the first run behind
    // 0x2C instead.
    if (first) writeReg(RAM_WRITE, nullptr, 0);
    wait();
    memset(&s_tx, 0, sizeof s_tx);
    s_tx.base.flags     = SPI_TRANS_MODE_QIO | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR;
    s_tx.base.cmd       = CMD_4W;
    s_tx.base.addr      = (uint32_t)RAM_CONTINUE << 8;
    s_tx.command_bits   = 8;
    s_tx.address_bits   = 24;
    s_tx.base.tx_buffer = dma;
    s_tx.base.length    = count * 16;
    const esp_err_t r = spi_device_queue_trans(s_dev, &s_tx.base, portMAX_DELAY);
    if (r != ESP_OK) { Serial.printf("[co5300] queue failed: %d\n", (int)r); return false; }
    s_inFlight = true;
    return true;
}

void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t rgb565) {
    if (!s_ready || !s_fill || w <= 0 || h <= 0) return;
    // Even edges, or the panel smears the write: start rounded down, end
    // rounded up. PANEL_W and PANEL_H are even, so clipping keeps it so.
    int32_t x0 = x & ~1, y0 = y & ~1;
    int32_t x1 = (int32_t)x + w, y1 = (int32_t)y + h;   // exclusive
    x1 += x1 & 1; y1 += y1 & 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > PANEL_W) x1 = PANEL_W;
    if (y1 > PANEL_H) y1 = PANEL_H;
    if (x1 <= x0 || y1 <= y0) return;
    const uint16_t c = wire(rgb565);
    for (size_t i = 0; i < FILL_PX; i++) s_fill[i] = c;
    setWindow((int16_t)x0, (int16_t)y0, (int16_t)(x1 - 1), (int16_t)(y1 - 1));
    size_t left = (size_t)(x1 - x0) * (size_t)(y1 - y0);
    bool first = true;
    while (left) {
        const size_t n = left < FILL_PX ? left : FILL_PX;
        queuePixels(s_fill, n, first);
        first = false;
        left -= n;
    }
    wait();
}

void invert(bool on) { writeReg(on ? 0x21 : 0x20, nullptr, 0); }

void brightness(uint8_t level) { writeReg(0x51, &level, 1); }

void sleep(bool on) {
    if (on) {
        writeReg(0x28, nullptr, 0);   // display off
        writeReg(0x10, nullptr, 0);   // sleep in
        delay(120);
    } else {
        writeReg(0x11, nullptr, 0);   // sleep out
        delay(120);
        writeReg(0x29, nullptr, 0);   // display on
    }
}

}  // namespace Co5300
#endif  // WS_AMOLED_206
