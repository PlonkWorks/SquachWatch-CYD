// SquachWatch-CYD — the Waveshare ESP32-S3-Touch-AMOLED-2.06's panel: a
// CO5300 AMOLED driver, 410x502 glass, on a four-lane QSPI bus.
//
// The same shape as st77922_qspi.h, so qspi_display.h can make it the
// QspiPanel and FramePush's QSPI route (hashing, dirty-row spans, the DMA
// push task, rotation) drives it unchanged. See docs/PORTING-AMOLED-206.md.
//
// The wire protocol is the ST77922's: a register write is command 0x02 on
// one lane with the register in the middle byte of a 24-bit address, then
// its bytes on one lane; pixels are command 0x32 with 0x2C (memory write)
// or 0x3C (continue) in that address, then the data on all four lanes, 16
// bits a pixel, high byte first. The init stream and the reset timing are
// Arduino_GFX's Arduino_CO5300, which is what Waveshare's examples run.
//
// Two things this glass wants that the ST77922 did not:
//  - A column offset. The 410 visible columns are 22..431 of the
//    controller's 480-column RAM; rows start at 0. setWindow() adds it.
//  - Even windows. Every window must start on an even pixel and end on an
//    odd one, on both axes, or the write smears. FramePush's spans already
//    come four rows at a time (frame_push.cpp, `align`); fillRect() rounds.
//
// The frame on the glass is 360x396, inset from the 410x502 glass, whose corners are
// rounded with a radius of about 110-123 px (a corner ruler on the board,
// 2026-12-06: a 45-degree inset of 32 px was clipped, 36 px was not). A
// frame corner (x, y) in from the glass's corner is visible when
// (R - x)^2 + (R - y)^2 <= R^2; with R = 123, 24 px in from the sides and
// 52 px from the top and bottom clears it, giving width to a portrait
// watch at the cost of height. The border stays black, which on an AMOLED
// is unlit. A native watch layout that uses the whole glass is Phase 3
// (docs/PORTING-AMOLED-206.md).
//
// The app draws at 2/3 of that, 240x264, and this driver stretches it 1.5x
// on the way to the glass. The glass packs about 314 pixels an inch, and the
// app's pixel fonts drawn 1:1 came out half the size they are on the boards
// they were tuned for; 1.5x lands near the T-Watch S3's 220 ppi. Every
// logical PAIR of pixels becomes three on the glass, the first once and the
// second twice, on both axes. So setWindow() and queuePixels() take the
// app's logical pixels, and the push never knows. FramePush wants a width
// that is a multiple of 4 and a pixel count that is a multiple of 32
// (240x264 is both), and its windows start on multiples of 4, which 1.5x
// turns into multiples of 6: still even, as the panel wants.
//
// No backlight: brightness is the panel's own register 0x51, and a black
// pixel is an unlit one.
//
// Only ever called from one task at a time: the push task owns the bus while
// a frame goes out, and the direct draws take FramePush::busLock() first.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace Co5300 {

static const int16_t GLASS_W = 410, GLASS_H = 502;
static const int16_t GLASS_COL = 22;  // glass column 0 in controller RAM
static const int16_t GLASS_ROW = 0;   // glass row 0
static const int16_t INSET_X = 24;    // from the left; the right gets 26
static const int16_t INSET_Y = 52;    // from the top; the bottom gets 54
static const int16_t PHYS_W  = 360;   // the frame on the glass
static const int16_t PHYS_H  = 396;
static const int16_t PANEL_W = 240;   // what the app draws: PHYS_W / 1.5
static const int16_t PANEL_H = 264;   // PHYS_H / 1.5
static const int16_t CORNER_R = 123;  // the glass's corner radius, the cautious end of the ruler
// The app's frame in controller RAM. Not exactly centred: the glass's odd
// leftovers would make an odd offset, and the panel wants every window to
// start on an even pixel.
static const int16_t COL_OFF = GLASS_COL + INSET_X;
static const int16_t ROW_OFF = GLASS_ROW + INSET_Y;
static_assert(COL_OFF % 2 == 0 && ROW_OFF % 2 == 0, "the CO5300 wants windows on even pixels");
static_assert(PANEL_W % 4 == 0 && ((long)PANEL_W * PANEL_H) % 32 == 0 && PANEL_H % 4 == 0,
              "FramePush: width a multiple of 4, pixels a multiple of 32, rows in spans of 4");
static_assert(PHYS_W == PANEL_W * 3 / 2 && PHYS_H == PANEL_H * 3 / 2 && PANEL_W % 2 == 0 && PANEL_H % 2 == 0,
              "the glass frame is the app's frame at 1.5x");
static_assert(2 * INSET_X + PHYS_W <= GLASS_W && 2 * INSET_Y + PHYS_H <= GLASS_H,
              "the frame must fit the glass, at least INSET_X/INSET_Y in from every edge");
static_assert((CORNER_R - INSET_X) * (CORNER_R - INSET_X) + (CORNER_R - INSET_Y) * (CORNER_R - INSET_Y)
                  <= CORNER_R * CORNER_R,
              "a frame corner would fall outside the glass's rounded corner");

// Pins, from Waveshare's pin_config.h and the V1.0 schematic. Not the S3's
// FSPI IO_MUX pins, so the bus goes through the GPIO matrix. (IO_ rather
// than PIN_: TFT_eSPI's setup header owns PIN_D0 and friends.)
static const int IO_SCLK = 11, IO_D0 = 4, IO_D1 = 5, IO_D2 = 6, IO_D3 = 7;
static const int IO_CS   = 12;
static const int IO_RST  = 8;
// TE (tearing effect) is GPIO13; unused for now.

// The largest single transfer, in pixels: under the driver's 64 KB DMA cap.
static const size_t MAX_PIXELS = 0x4000;

// The bus, a hardware reset and the panel's initialisation sequence. False
// if the SPI driver would not start, in which case every call below does
// nothing and the screen stays dark.
bool begin();
bool ready();

// The initialisation sequence again, without the reset.
void reinit();

// A register write: `reg`, then `len` bytes (0 for none).
void writeReg(uint8_t reg, const uint8_t* data, size_t len);

// The write window, in the app's logical PANEL pixels (0..239, 0..263),
// inclusive corners: stretched 1.5x and offset onto the glass here. The
// caller starts it on multiples of 4 and ends it just before one, which
// keeps the stretched window even.
void setWindow(int16_t x0, int16_t y0, int16_t x1, int16_t y1);

// `count` logical pixels in wire order (high byte first in memory), row by
// row across the window, into it. `first` starts the write at the window's
// origin; false carries on from where the last one stopped. The pixels are
// stretched into the driver's own DMA buffers, so the caller's buffer is
// free again as soon as this returns. The last transfer is queued and this
// returns at once; the next call, or wait(), blocks until it has gone.
bool queuePixels(const uint16_t* dma, size_t count, bool first);
void wait();

// A solid rectangle in logical PANEL pixels, synchronously: the direct
// draws. Stretched 1.5x and widened to even edges on the glass.
void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t rgb565);

// Display inversion on or off: the panel's 0x21 / 0x20.
void invert(bool on);

// Brightness, 0..255: the panel's register 0x51. 0 is dark but awake.
void brightness(uint8_t level);

// Sleep: display off and sleep in (true), or sleep out and display on
// (false). Each waits the 120 ms the panel needs.
void sleep(bool on);

// One RGB565 colour as the panel wants it in memory: high byte first.
inline uint16_t wire(uint16_t rgb565) { return (uint16_t)((rgb565 << 8) | (rgb565 >> 8)); }

}  // namespace Co5300
