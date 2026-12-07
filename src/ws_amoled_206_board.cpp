// SquachWatch-CYD -- the Waveshare AMOLED 2.06's board glue. See
// ws_amoled_206_board.h.
#include "ws_amoled_206_board.h"
#if defined(WS_AMOLED_206)
#include <Arduino.h>
#include <Wire.h>

namespace WsAmoled {

// AXP2101 registers, from XPowersLib's REG_AXP2101.h.
static const uint8_t AXP_ADDR      = 0x34;
static const uint8_t REG_STATUS1   = 0x00;
static const uint8_t REG_STATUS2   = 0x01;
static const uint8_t REG_CHIP_ID   = 0x03;   // 0x4A on an AXP2101
static const uint8_t REG_DC_ONOFF  = 0x80;
static const uint8_t REG_DC1_VOLT  = 0x82;   // 1500 mV + 100 mV a step
static const uint8_t REG_LDO_ONOFF = 0x90;   // bit 0..5: ALDO1-4, BLDO1-2
static const uint8_t REG_ALDO1_V   = 0x92;   // ALDO1..BLDO2 follow: 500 mV + 100 mV a step
static const uint8_t CHIP_ID       = 0x4A;
static const uint8_t ALDO2_BIT     = 1 << 1;
static const uint8_t V_3300        = (3300 - 500) / 100;   // 28 = 0x1C

static int rd(uint8_t reg) {
    Wire.beginTransmission(AXP_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return -1;
    if (Wire.requestFrom(AXP_ADDR, (uint8_t)1) != 1) return -1;
    return Wire.read();
}

static bool wr(uint8_t reg, uint8_t v) {
    Wire.beginTransmission(AXP_ADDR);
    Wire.write(reg);
    Wire.write(v);
    return Wire.endTransmission() == 0;
}

static void dumpRails(const char* when) {
    const int dc = rd(REG_DC_ONOFF), dc1 = rd(REG_DC1_VOLT), ldo = rd(REG_LDO_ONOFF);
    Serial.printf("[pmu] %s: DCDC en 0x%02X, DC1 %d mV, LDO en 0x%02X, status 0x%02X 0x%02X\n",
                  when, dc, dc1 < 0 ? -1 : 1500 + (dc1 & 0x1F) * 100, ldo, rd(REG_STATUS1), rd(REG_STATUS2));
    static const char* const names[6] = { "ALDO1", "ALDO2", "ALDO3", "ALDO4", "BLDO1", "BLDO2" };
    for (int i = 0; i < 6; i++) {
        const int v = rd((uint8_t)(REG_ALDO1_V + i));
        Serial.printf("[pmu]   %s %s %d mV\n", names[i], ldo >= 0 && (ldo >> i & 1) ? "ON " : "off",
                      v < 0 ? -1 : 500 + (v & 0x1F) * 100);
    }
}

bool begin() {
    // 400 kHz: every chip on this bus is rated for it, and Waveshare's own
    // examples run the touch there. CapTouch::begin() later finds it started.
    Wire.begin(PIN_SDA, PIN_SCL, 400000);
    const int id = rd(REG_CHIP_ID);
    if (id != CHIP_ID) {
        Serial.printf("[pmu] AXP2101 did not answer (id %d); rails left alone\n", id);
        return false;
    }
    dumpRails("boot");

    // ALDO2: the panel's DSI_PWR_EN pull-up. Switched on only if its voltage
    // register already holds the schematic's 3.3 V, so this can only ever
    // restore the board's designed state, never set a new voltage. Read,
    // modify one bit, write: the other rails' enables are kept as they are.
    const int ldo = rd(REG_LDO_ONOFF), v = rd(REG_ALDO1_V + 1);
    if (ldo >= 0 && !(ldo & ALDO2_BIT)) {
        if (v >= 0 && (v & 0x1F) == V_3300) {
            const bool ok = wr(REG_LDO_ONOFF, (uint8_t)(ldo | ALDO2_BIT));
            delay(10);   // the rail up and DSI_PWR_EN with it, before the panel's reset
            Serial.printf("[pmu] ALDO2 was OFF (the panel's DSI_PWR_EN): switched on at 3.3 V%s\n",
                          ok ? "" : " -- WRITE FAILED");
            dumpRails("after");
        } else {
            Serial.printf("[pmu] ALDO2 is OFF but its voltage register is 0x%02X, not 3.3 V: left alone. "
                          "Expect no picture.\n", v);
        }
    }
    return true;
}

}  // namespace WsAmoled
#endif  // WS_AMOLED_206
