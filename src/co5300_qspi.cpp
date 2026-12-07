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
static uint16_t*             s_fill = nullptr;  // a DMA-capable run of one colour, for fills
static const size_t          FILL_PX = 2048;

// The stretch's output: two DMA buffers of glass pixels, one filling while
// the other is on the wire. 24 glass rows of the widest window each.
static const size_t OUT_PX = (size_t)PHYS_W * 24;
static_assert(OUT_PX <= MAX_PIXELS, "one transfer per buffer");
static uint16_t* s_out[2] = { nullptr, nullptr };
static size_t    s_outN = 0;                    // glass pixels waiting in s_out[s_outK]
static int       s_outK = 0;
// The open window, in logical pixels, and where the write has got to.
static int16_t   s_wx0 = 0, s_ww = 0;           // first column, width
static int16_t   s_wy = 0;                      // the logical row the next pixels belong to
static uint16_t  s_row[PANEL_W];                // a row that arrived in pieces
static int16_t   s_rowN = 0;

// Logical to glass-frame coordinate at 1.5x: pixel v starts at v + v/2.
static inline int16_t up(int16_t v) { return (int16_t)(v + v / 2); }

// Arduino_GFX's co5300_init_operations, which Waveshare's examples use, as a
// stream: register, byte count, milliseconds to wait after, the bytes. Far
// shorter than the ST77922's: the AMOLED's timing and gamma live in the
// panel's own OTP. No 0x21 (inversion) here: the quadrant test showed the
// colours right without it.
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

void reinit() {
    if (!s_ready) return;
    for (size_t i = 0; i < sizeof INIT;) {
        const uint8_t reg = INIT[i], n = INIT[i + 1], ms = INIT[i + 2];
        writeReg(reg, INIT + i + 3, n);
        if (ms) delay(ms);
        i += 3 + n;
    }
}

void wait() {
    if (!s_inFlight) return;
    spi_transaction_t* done = nullptr;
    spi_device_get_trans_result(s_dev, &done, portMAX_DELAY);
    s_inFlight = false;
}

// The window in raw controller coordinates, inclusive, and memory write
// opened with a bare 0x2C: every run of pixels after it goes behind 0x3C,
// continue, which is what Arduino_GFX does on this panel too.
static void rawWindow(int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    const uint8_t xs[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    const uint8_t ys[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
    writeReg(0x2A, xs, 4);
    writeReg(0x2B, ys, 4);
    writeReg(RAM_WRITE, nullptr, 0);
}

// `count` glass pixels from a DMA buffer, queued; returns once the one
// before it has gone.
static bool rawQueue(const uint16_t* dma, size_t count) {
    if (!s_ready || !count) return false;
    if (count > MAX_PIXELS) count = MAX_PIXELS;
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

// One colour over a raw window's `count` pixels, synchronously.
static void rawFill(size_t count, uint16_t wireColour) {
    if (!s_fill) return;
    for (size_t i = 0; i < FILL_PX; i++) s_fill[i] = wireColour;
    while (count) {
        const size_t n = count < FILL_PX ? count : FILL_PX;
        rawQueue(s_fill, n);
        count -= n;
    }
    wait();
}

// The app draws only the inset frame, so the border around it is never
// written and would show whatever the panel's memory held at power-on (a
// green stripe down the right edge, seen 2026-12-06). The whole glass to
// black, once, before anything draws.
static void clearGlass() {
    rawWindow(GLASS_COL, GLASS_ROW, GLASS_COL + GLASS_W - 1, GLASS_ROW + GLASS_H - 1);
    rawFill((size_t)GLASS_W * (size_t)GLASS_H, 0);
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
    for (int k = 0; k < 2; k++)
        s_out[k] = (uint16_t*)heap_caps_malloc(OUT_PX * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_out[0] || !s_out[1]) {
        Serial.println("[co5300] no room for the stretch buffers: no picture");
        return false;
    }
    s_ready = true;
    reinit();
    clearGlass();
    Serial.printf("[co5300] up: app %dx%d at 1.5x = %dx%d at glass +%d,+%d over QSPI at %lu MHz, fill run %s\n",
                  (int)PANEL_W, (int)PANEL_H, (int)PHYS_W, (int)PHYS_H, (int)INSET_X, (int)INSET_Y,
                  (unsigned long)(QSPI_HZ / 1000000), s_fill ? "ready" : "NOT allocated");
#if defined(SQW_QSPI_TEST)
    // Bring-up only (-DSQW_QSPI_TEST=1): four quadrants in the panel's own
    // frame, three seconds, before anything else draws. Top-left red,
    // top-right green, bottom-left blue, bottom-right white. Says whether
    // the direct path puts the right colour in the right place, with no
    // frame push in the picture. A quarter of the frame each.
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
    s_wx0 = x0; s_ww = (int16_t)(x1 - x0 + 1);
    s_wy  = y0; s_rowN = 0;
    if (s_ww > PANEL_W) s_ww = PANEL_W;
    // The glass window: logical [x0, x1] covers glass [up(x0), up(x1 + 1)).
    const int16_t gx0 = up(x0), gx1 = (int16_t)(up((int16_t)(x1 + 1)) - 1);
    const int16_t gy0 = up(y0), gy1 = (int16_t)(up((int16_t)(y1 + 1)) - 1);
    if ((gx0 | gy0) & 1 || !(gx1 & gy1 & 1)) {
        static bool said = false;
        if (!said) { said = true; Serial.printf("[co5300] odd window %d,%d..%d,%d: it may smear\n", gx0, gy0, gx1, gy1); }
    }
    rawWindow((int16_t)(COL_OFF + gx0), (int16_t)(ROW_OFF + gy0), (int16_t)(COL_OFF + gx1), (int16_t)(ROW_OFF + gy1));
}

// The waiting glass pixels onto the wire, and the other buffer to fill.
static void flushOut() {
    if (!s_outN) return;
    rawQueue(s_out[s_outK], s_outN);   // waits for the other buffer to go first
    s_outK ^= 1;
    s_outN = 0;
}

// One logical row of the window, stretched: each odd column twice, and the
// whole row twice when it is an odd row. Odd by ABSOLUTE position, so the
// pattern is the same whatever window the row arrives in.
static void emitRow(const uint16_t* row) {
    const int16_t gw = (int16_t)(up((int16_t)(s_wx0 + s_ww)) - up(s_wx0));
    const int copies = (s_wy & 1) ? 2 : 1;
    s_wy++;
    if (s_outN + (size_t)gw * copies > OUT_PX) flushOut();
    uint16_t* d = s_out[s_outK] + s_outN;
    uint16_t* const start = d;
    for (int16_t i = 0, x = s_wx0; i < s_ww; i++, x++) {
        const uint16_t p = row[i];
        *d++ = p;
        if (x & 1) *d++ = p;
    }
    if (copies == 2) memcpy(d, start, (size_t)gw * sizeof(uint16_t));
    s_outN += (size_t)gw * copies;
}

bool queuePixels(const uint16_t* src, size_t count, bool first) {
    if (!s_ready || !count || s_ww <= 0) return false;
    if (first) { s_rowN = 0; s_outN = 0; }
    while (count) {
        if (s_rowN == 0 && count >= (size_t)s_ww) {
            emitRow(src);
            src += s_ww; count -= s_ww;
        } else {
            // A row split across calls: gather it first.
            size_t take = (size_t)(s_ww - s_rowN);
            if (take > count) take = count;
            memcpy(s_row + s_rowN, src, take * sizeof(uint16_t));
            s_rowN += (int16_t)take; src += take; count -= take;
            if (s_rowN == s_ww) { emitRow(s_row); s_rowN = 0; }
        }
    }
    flushOut();
    return true;
}

void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t rgb565) {
    if (!s_ready || w <= 0 || h <= 0) return;
    // Clip in logical pixels, stretch, then widen to even edges on the glass:
    // start rounded down, end rounded up.
    int32_t x0 = x, y0 = y, x1 = (int32_t)x + w, y1 = (int32_t)y + h;   // exclusive
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > PANEL_W) x1 = PANEL_W;
    if (y1 > PANEL_H) y1 = PANEL_H;
    if (x1 <= x0 || y1 <= y0) return;
    int32_t gx0 = up((int16_t)x0) & ~1, gy0 = up((int16_t)y0) & ~1;
    int32_t gx1 = up((int16_t)x1), gy1 = up((int16_t)y1);
    gx1 += gx1 & 1; gy1 += gy1 & 1;
    if (gx1 > PHYS_W) gx1 = PHYS_W;
    if (gy1 > PHYS_H) gy1 = PHYS_H;
    rawWindow((int16_t)(COL_OFF + gx0), (int16_t)(ROW_OFF + gy0), (int16_t)(COL_OFF + gx1 - 1), (int16_t)(ROW_OFF + gy1 - 1));
    rawFill((size_t)(gx1 - gx0) * (size_t)(gy1 - gy0), wire(rgb565));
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
