#include "ssd1680_native.h"
#include <Arduino.h>

namespace {

constexpr UWORD kWidth = SSD1680_NATIVE_WIDTH;
constexpr UWORD kHeight = SSD1680_NATIVE_HEIGHT;
constexpr UWORD kLineBytes = kWidth / 8;

// Official MCU-LUT skeleton from DEPG0213RH.pdf / DKE reference sequence.
// Fast path keeps the documented full-transition phases.
constexpr UBYTE kFastLut[76] = {
    0x80, 0x60, 0x40, 0x00, 0x00, 0x00, 0x00,
    0x10, 0x60, 0x20, 0x00, 0x00, 0x00, 0x00,
    0x80, 0x60, 0x40, 0x00, 0x00, 0x00, 0x00,
    0x10, 0x60, 0x20, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x03, 0x00, 0x00, 0x02,
    0x09, 0x09, 0x00, 0x00, 0x02,
    0x09, 0x09, 0x00, 0x00, 0x02,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x15, 0x41, 0xA8, 0x32, 0x30, 0x0A,
};

// Symmetric lighter LUT: preserves both BW and WB transitions so black can
// return to white, but shortens the phase strength to reduce visible flashing.
constexpr UBYTE kSoftLut[76] = {
    0x40, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x20, 0x04, 0x00, 0x00, 0x00, 0x00,
    0x40, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x20, 0x04, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x02, 0x02, 0x00, 0x00, 0x01,
    0x04, 0x04, 0x00, 0x00, 0x01,
    0x04, 0x04, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x15, 0x41, 0xA8, 0x32, 0x18, 0x08,
};

inline UBYTE reverseBits(UBYTE value) {
    value = static_cast<UBYTE>(((value & 0xF0) >> 4) | ((value & 0x0F) << 4));
    value = static_cast<UBYTE>(((value & 0xCC) >> 2) | ((value & 0x33) << 2));
    value = static_cast<UBYTE>(((value & 0xAA) >> 1) | ((value & 0x55) << 1));
    return value;
}

void sendCommand(UBYTE command) {
    DEV_Digital_Write(EPD_DC_PIN, 0);
    DEV_Digital_Write(EPD_CS_PIN, 0);
    DEV_SPI_WriteByte(command);
    DEV_Digital_Write(EPD_CS_PIN, 1);
}

void sendData(UBYTE data) {
    DEV_Digital_Write(EPD_DC_PIN, 1);
    DEV_Digital_Write(EPD_CS_PIN, 0);
    DEV_SPI_WriteByte(data);
    DEV_Digital_Write(EPD_CS_PIN, 1);
}

unsigned long waitBusy() {
    const unsigned long start = millis();
    while (DEV_Digital_Read(EPD_BUSY_PIN) == 1) {
        DEV_Delay_ms(50);
    }
    return millis() - start;
}

void resetPanel() {
    DEV_Digital_Write(EPD_RST_PIN, 1);
    DEV_Delay_ms(2);
    DEV_Digital_Write(EPD_RST_PIN, 0);
    DEV_Delay_ms(2);
    DEV_Digital_Write(EPD_RST_PIN, 1);
    DEV_Delay_ms(2);
}

void setCursorOrigin() {
    sendCommand(0x4E);
    sendData(0x00);

    sendCommand(0x4F);
    sendData((kHeight - 1) & 0xFF);
    sendData(((kHeight - 1) >> 8) & 0xFF);
}

void loadLut(const UBYTE* lut) {
    sendCommand(0x2C);
    sendData(0x5A);

    sendCommand(0x03);
    sendData(lut[70]);

    sendCommand(0x04);
    sendData(lut[71]);
    sendData(lut[72]);
    sendData(lut[73]);

    sendCommand(0x3A);
    sendData(lut[74]);

    sendCommand(0x3B);
    sendData(lut[75]);

    sendCommand(0x32);
    for (int i = 0; i < 70; ++i) {
        sendData(lut[i]);
    }
}

void initPanel(const UBYTE* lut, const char* tag) {
    resetPanel();
    const unsigned long resetBusy = waitBusy();

    sendCommand(0x12);
    const unsigned long softResetBusy = waitBusy();

    sendCommand(0x74);
    sendData(0x54);

    sendCommand(0x7E);
    sendData(0x3B);

    sendCommand(0x01);
    sendData((kHeight - 1) & 0xFF);
    sendData(((kHeight - 1) >> 8) & 0xFF);
    sendData(0x00);

    // Match the official reference flow: X++, Y-- with RAM cursor starting at
    // bottom-left. We then rotate 180 in software when writing image bytes.
    sendCommand(0x11);
    sendData(0x01);

    sendCommand(0x44);
    sendData(0x00);
    sendData(kLineBytes - 1);

    sendCommand(0x45);
    sendData((kHeight - 1) & 0xFF);
    sendData(((kHeight - 1) >> 8) & 0xFF);
    sendData(0x00);
    sendData(0x00);

    sendCommand(0x3C);
    sendData(0x01);

    loadLut(lut);
    setCursorOrigin();
    DEV_Delay_ms(10);

    printf("%s init busy reset=%lums soft_reset=%lums\r\n", tag, resetBusy, softResetBusy);
}

void writeBwPlaneRotated180(const UBYTE* image) {
    setCursorOrigin();
    sendCommand(0x24);
    for (int srcRow = kHeight - 1; srcRow >= 0; --srcRow) {
        const UBYTE* row = image + (srcRow * kLineBytes);
        for (int srcByte = kLineBytes - 1; srcByte >= 0; --srcByte) {
            sendData(reverseBits(row[srcByte]));
        }
    }
}

void writeColorPlaneWhite() {
    setCursorOrigin();
    sendCommand(0x26);
    for (UWORD y = 0; y < kHeight; ++y) {
        for (UWORD x = 0; x < kLineBytes; ++x) {
            sendData(0xFF);
        }
    }
}

unsigned long triggerDisplay() {
    sendCommand(0x22);
    sendData(0xC7);
    sendCommand(0x20);
    const unsigned long busy = waitBusy();
    DEV_Delay_ms(100);
    return busy;
}

void enterSleep() {
    sendCommand(0x10);
    sendData(0x01);
    DEV_Delay_ms(100);
}

void displayFullFrame(const UBYTE* image, const UBYTE* lut, const char* initTag, const char* displayTag) {
    initPanel(lut, initTag);
    writeBwPlaneRotated180(image);
    writeColorPlaneWhite();
    const unsigned long busy = triggerDisplay();
    printf("%s display busy(c7)=%lums\r\n", displayTag, busy);
    enterSleep();
}

}  // namespace

void SSD1680_Native_InitBWFast(void) {
    initPanel(kFastLut, "FAST");
}

void SSD1680_Native_DisplayBWFast(const UBYTE* image) {
    displayFullFrame(image, kFastLut, "FAST", "FAST");
}

void SSD1680_Native_DisplayBWSoft(const UBYTE* image) {
    displayFullFrame(image, kSoftLut, "SOFT", "SOFT");
}

void SSD1680_Native_DisplayBWPartial(const UBYTE* image, UWORD xStart, UWORD yStart, UWORD xEnd, UWORD yEnd) {
    (void)image;
    (void)xStart;
    (void)yStart;
    (void)xEnd;
    (void)yEnd;
    printf("PARTIAL path disabled; use SOFT full-frame refresh instead\r\n");
}

void SSD1680_Native_Sleep(void) {
    enterSleep();
}
