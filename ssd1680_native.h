#ifndef SSD1680_NATIVE_H
#define SSD1680_NATIVE_H

#include "DEV_Config.h"

#define SSD1680_NATIVE_WIDTH 400
#define SSD1680_NATIVE_HEIGHT 300

void SSD1680_Native_InitBWFast(void);
void SSD1680_Native_DisplayBWFast(const UBYTE *image);
void SSD1680_Native_DisplayBWSoft(const UBYTE *image);
void SSD1680_Native_DisplayBWPartial(const UBYTE *image, UWORD xStart, UWORD yStart, UWORD xEnd, UWORD yEnd);
void SSD1680_Native_Sleep(void);

#endif
