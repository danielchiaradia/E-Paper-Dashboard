// Shared drawing helpers. Header-only: include from main.cpp only (see CLAUDE.md).
#pragma once
#include <Arduino.h>
#include "epd_driver.h"
#include "roboto12.h"
#include "roboto20.h"
#include "roboto30.h"
#include "Logger.h"

#define SEPERATOR_THICKNESS 4
#define STATUS_BAR_Y 32
#define STATUS_BAR_SEPERATOR_HEIGHT_OFFSET 12
#define STATUS_BAR_END_Y (STATUS_BAR_Y + STATUS_BAR_SEPERATOR_HEIGHT_OFFSET + SEPERATOR_THICKNESS)

#define COLOR_BLACK 0x00
#define COLOR_DARK_GRAY 0x66
#define COLOR_GRAY 0xAA
#define COLOR_LIGHT_GRAY 0xDD
#define COLOR_WHITE 0xFF

uint8_t *framebuffer = nullptr;

// epd_init() allocates buffers, so it must run only once per boot.
void displayInit()
{
    static bool initialized = false;
    if (!initialized)
    {
        epd_init();
        initialized = true;
    }
}

void beginFrame()
{
    displayInit();
    if (framebuffer == nullptr)
    {
        framebuffer = (uint8_t *)heap_caps_malloc(EPD_WIDTH * EPD_HEIGHT / 2, MALLOC_CAP_SPIRAM);
    }
    memset(framebuffer, 0xFF, EPD_WIDTH * EPD_HEIGHT / 2);
}

// Each pass takes ~1.2 s with LilyGo-EPD47 1.1.0. A second pass increases the contrast;
// set to 2 if a single pass looks too pale.
#ifndef DRAW_PASSES
#define DRAW_PASSES 1
#endif

void flushFrame()
{
    epd_poweron();
    epd_clear_area_cycles(epd_full_screen(), 1, 50);

    for (int i = 0; i < DRAW_PASSES; i++)
    {
        epd_draw_grayscale_image(epd_full_screen(), framebuffer);
    }

    epd_poweroff();
    epd_poweroff_all();
}

int textWidth(const GFXfont *font, const char *text)
{
    int x = 0, y = 0, x1, y1, w, h;
    get_text_bounds(font, text, &x, &y, &x1, &y1, &w, &h, NULL);
    return w;
}

// Draws text horizontally centered on cx, with its baseline at y.
void drawTextCentered(const GFXfont *font, const char *text, int cx, int y)
{
    int x = cx - textWidth(font, text) / 2;
    writeln(font, text, &x, &y, framebuffer);
}

// Draws text so that it ends at rightX, with its baseline at y.
void drawTextRight(const GFXfont *font, const char *text, int rightX, int y)
{
    int x = rightX - textWidth(font, text);
    writeln(font, text, &x, &y, framebuffer);
}

void drawHSeparator(int y)
{
    epd_fill_rect(0, y, EPD_WIDTH, SEPERATOR_THICKNESS, COLOR_BLACK, framebuffer);
}

// Li-ion discharge curve, linearly interpolated.
int batteryPercent(float voltage)
{
    struct VoltagePoint { float voltage; int percent; };
    static const VoltagePoint curve[] = {
        {4.05f, 100}, // actual full-charge voltage of this device
        {4.00f, 93},
        {3.95f, 85},
        {3.90f, 77},
        {3.85f, 68},
        {3.80f, 59},
        {3.75f, 51},
        {3.70f, 43}, // nominal voltage
        {3.65f, 35},
        {3.60f, 27},
        {3.55f, 19},
        {3.50f, 13},
        {3.45f, 8},
        {3.40f, 3},
        {3.00f, 0},
    };
    static const int curveLen = sizeof(curve) / sizeof(curve[0]);

    if (voltage >= curve[0].voltage)
        return 100;
    if (voltage <= curve[curveLen - 1].voltage)
        return 0;

    for (int i = 0; i < curveLen - 1; i++)
    {
        if (voltage <= curve[i].voltage && voltage >= curve[i + 1].voltage)
        {
            float t = (voltage - curve[i + 1].voltage) / (curve[i].voltage - curve[i + 1].voltage);
            return (int)(curve[i + 1].percent + t * (curve[i].percent - curve[i + 1].percent));
        }
    }
    return 0;
}

void drawBatteryIndicator(int y, float batteryVoltage)
{
    int batX = EPD_WIDTH - 70;
    int batY = y - 17;
    int batW = 50;
    int batH = 20;

    epd_draw_rect(batX, batY, batW, batH, COLOR_BLACK, framebuffer);
    int connectorH = 8;
    int connectorW = 4;
    epd_fill_rect(batX + batW, batY + batH / 2 - connectorH / 2, connectorW, connectorH, COLOR_BLACK, framebuffer);

    int level = batteryPercent(batteryVoltage);
    Logger.log("Battery voltage %f", batteryVoltage);
    Logger.log("Battery level %i", level);

    int levelW = (batW - 4) * level / 100;
    epd_fill_rect(batX + 2, batY + 2, levelW, batH - 4, COLOR_BLACK, framebuffer);

    char cstr[6];
    snprintf(cstr, sizeof(cstr), "%d%%", level);
    drawTextRight((GFXfont *)&Roboto12, cstr, batX - 12, y + 2);
}

// Page title plus one dot per page (filled = current), centered in the status bar.
void drawPageIndicator(int y, const char *title, int page, int pageCount)
{
    const int dotR = 6;
    const int dotGap = 20;
    const int titleGap = 16;
    int titleW = textWidth((GFXfont *)&Roboto12, title);
    int dotsW = (pageCount - 1) * dotGap + 2 * dotR;
    int startX = EPD_WIDTH / 2 - (titleW + titleGap + dotsW) / 2;

    int titleX = startX;
    int titleY = y;
    writeln((GFXfont *)&Roboto12, title, &titleX, &titleY, framebuffer);

    int dotY = y - 7;
    for (int i = 0; i < pageCount; i++)
    {
        int cx = startX + titleW + titleGap + dotR + i * dotGap;
        if (i == page)
            epd_fill_circle(cx, dotY, dotR, COLOR_BLACK, framebuffer);
        else
            epd_draw_circle(cx, dotY, dotR, COLOR_BLACK, framebuffer);
    }
}

void drawStatusBar(const char *updated, float batteryVoltage, const char *title, int page, int pageCount)
{
    int y = STATUS_BAR_Y;
    int x = 20;
    String updatedText = String("Updated: ") + updated;
    writeln((GFXfont *)&Roboto12, updatedText.c_str(), &x, &y, framebuffer);

    drawPageIndicator(STATUS_BAR_Y, title, page, pageCount);
    drawBatteryIndicator(STATUS_BAR_Y, batteryVoltage);
    drawHSeparator(STATUS_BAR_Y + STATUS_BAR_SEPERATOR_HEIGHT_OFFSET);
}

#ifndef INDICATOR_FRAMES
#define INDICATOR_FRAMES 6 // 1-bit frames for the pill; more = darker
#endif
#ifndef INDICATOR_FRAME_TIME
#define INDICATOR_FRAME_TIME 200 // row hold per frame (the 15 grayscale frames sum to ~1050)
#endif

// Partial update shown right after a button press while WiFi connects in the background:
// a black pill with white "> <page title>" in the status bar, between the page dots and the
// battery. It is drawn as a few 1-bit frames (epd_draw_frame_1bit), which only darken pixels
// (whole indicator: ~370 ms measured), instead of the 15 grayscale frames of epd_draw_image(). The area must
// span the full panel height: the library's 1-bit path never resets its row-skip state, so
// rows skipped after the area may be clocked with stale row data (from reading the code). Rows
// outside the pill are all-zero (no-op) instead. The pill sits where both pages leave the status bar empty; the old page
// stays visible until the full redraw replaces everything.
void drawLoadingIndicator(const char *targetTitle)
{
    const int pillX = 576; // multiple of 16 (8 pixels per byte, bytes swapped in pairs)
    const int pillY = 2;
    const int pillW = 224; // multiple of 16
    const int pillH = 40;

    char text[24];
    snprintf(text, sizeof(text), "> %s", targetTitle);

    // Render black text on white with the normal font code; the pill is everything that is
    // NOT text, so pixels that stay white become black below.
    beginFrame();
    drawTextCentered((GFXfont *)&Roboto12, text, pillX + pillW / 2, pillY + 28);

    // 1-bit buffer for columns pillX..pillX+pillW over the full height: bit set = darken.
    // LSB is the leftmost pixel of each byte.
    const int rowBytes = pillW / 8;
    uint8_t *buf = (uint8_t *)calloc(rowBytes * EPD_HEIGHT, 1);
    if (buf == nullptr)
        return;
    const int r = 6; // corner radius
    for (int y = 0; y < pillH; y++)
    {
        // Rounded corners: skip `cut` pixels at both ends of the top and bottom rows.
        int cut = 0;
        int dy = y < r ? r - y : (y >= pillH - r ? y - (pillH - r - 1) : 0);
        if (dy > 0)
            cut = r - (int)sqrtf((float)(r * r - dy * dy));

        const uint8_t *src = framebuffer + (pillY + y) * EPD_WIDTH / 2 + pillX / 2;
        for (int x = cut; x < pillW - cut; x++)
        {
            uint8_t nibble = (x & 1) ? (src[x / 2] >> 4) : (src[x / 2] & 0x0F);
            // White in the framebuffer -> black pill. The library's 1-bit path swaps each
            // pair of bytes (8-pixel groups) on output, a leftover from an older I2S byte
            // order that the 4-bit path no longer uses; pre-swap with `^ 1` to cancel it.
            // This needs pillX / 8 to be even.
            if (nibble >= 8)
                buf[(pillY + y) * rowBytes + ((x / 8) ^ 1)] |= 1 << (x % 8);
        }
    }

    Rect_t area = {.x = pillX, .y = 0, .width = pillW, .height = EPD_HEIGHT};
    epd_poweron();
    for (int i = 0; i < INDICATOR_FRAMES; i++)
        epd_draw_frame_1bit(area, buf, BLACK_ON_WHITE, INDICATOR_FRAME_TIME);
    epd_poweroff();
    free(buf);
}

// Full-screen message, used for errors and the low-battery screen.
void drawMessage(const char *message, const char *detail = nullptr)
{
    beginFrame();
    drawTextCentered((GFXfont *)&Roboto20, message, EPD_WIDTH / 2, EPD_HEIGHT / 2);
    if (detail)
        drawTextCentered((GFXfont *)&Roboto12, detail, EPD_WIDTH / 2, EPD_HEIGHT / 2 + 50);
    flushFrame();
}
