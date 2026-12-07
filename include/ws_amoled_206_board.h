// SquachWatch-CYD -- the Waveshare ESP32-S3-Touch-AMOLED-2.06's board glue
// (env:ws-amoled-206). See docs/PORTING-AMOLED-206.md.
//
// One I2C bus, SDA 15 / SCL 14, carries the AXP2101 power chip (0x34), the
// FT3168 touch (0x38), the PCF85063 RTC, the QMI8658 IMU and both codecs.
//
// The AXP2101's rails (schematic V1.0, its rail table): DCDC1 3.3 V system,
// ALDO1 3.3 V, ALDO2 3.3 V, ALDO3 3.0 V, ALDO4 1.8 V, BLDO1 1.2 V, BLDO2
// 2.8 V. ALDO4/BLDO1/BLDO2 are the AMOLED's own supplies. ALDO2 also pulls
// up the panel's DSI_PWR_EN (connector pin 21, through R10): with ALDO2 off
// the panel takes every command and shows nothing.
//
// The chip keeps its settings while the battery is connected, so a rail
// another firmware switched off stays off across resets and reflashes.
// begin() puts ALDO2 back, and nothing else: it never changes a voltage.
#pragma once
#include <stdint.h>

namespace WsAmoled {

static const int PIN_SDA = 15, PIN_SCL = 14;

// The I2C bus, a read-only dump of the power chip's rails to the log, and
// ALDO2 switched on if it is off AND its voltage register already says
// 3.3 V. Before tft.init(): the panel needs DSI_PWR_EN high to light.
// False if the power chip did not answer.
bool begin();

}  // namespace WsAmoled
