// SquachWatch-CYD — TFT_eSPI "user setup" for the Waveshare
// ESP32-S3-Touch-AMOLED-2.06, which describes a display that does not exist.
//
// The panel is a CO5300 AMOLED on a four-lane (QSPI) bus, which TFT_eSPI
// cannot drive. As on the Freenove 3.5", TFT_eSPI stays as a TYPE only: the
// app's sprite derives from it, and QspiTFT (qspi_display.h) hides every
// method that would reach a bus. co5300_qspi.cpp drives the panel through
// the IDF's SPI master in quad mode, and FramePush's QSPI route ships each
// frame (frame_push.h, SQW_PUSH_QSPI). tft.init() never reaches the library,
// so none of the pins below are ever touched.
//
// 240x264: the app's frame, which the driver stretches 1.5x onto a 360x396
// patch of the 410x502 glass, clear of its rounded corners. See
// co5300_qspi.h.
//
// Pulled in via -include in platformio.ini's [env:ws-amoled-206].
#pragma once

#define USER_SETUP_INFO "SquachWatch-CYD / Waveshare ESP32-S3-Touch-AMOLED-2.06 / CO5300 over QSPI"

// A driver has to be named for the library to compile; nothing is sent to it.
#define ST7789_DRIVER
#define TFT_WIDTH   240
#define TFT_HEIGHT  264

#define TFT_MISO  -1
#define TFT_MOSI  -1
#define TFT_SCLK  -1
#define TFT_CS    -1
#define TFT_DC    -1
#define TFT_RST   -1

// The same fonts every other CYD build loads, and no more.
#define LOAD_GLCD
#define LOAD_FONT2
#define LOAD_FONT4
#define SMOOTH_FONT

// Unused: the library never opens a bus here. The panel's own clock is
// Co5300's QSPI_HZ (co5300_qspi.cpp).
#ifndef SPI_FREQUENCY
#define SPI_FREQUENCY         20000000
#endif
#define SPI_READ_FREQUENCY    20000000
