// Page 2: live solar/grid/battery values, today's totals and hourly bars for today.
// Header-only: include from main.cpp only. Data contract: GET <DASHBOARD_URL>/energy, see CLAUDE.md.
// The fonts only contain ASCII and the degree sign, so labels avoid umlauts.
#pragma once
#include <ArduinoJson.h>
#include "display.h"

#define ENERGY_LIVE_ROW_BOTTOM 190
#define ENERGY_TODAY_ROW_BOTTOM 278

#define GRAPH_PLOT_X 76
#define GRAPH_SLOT_W 36 // 24 slots * 36 px = 864 px
#define GRAPH_BAR_W 14
#define GRAPH_TOP 330
#define GRAPH_BOTTOM 505

// Below this many watts, grid/battery flow counts as idle.
#define POWER_IDLE_THRESHOLD_W 10

// Formats a float with one decimal and a German decimal comma.
void formatDecimal(char *buf, size_t len, float value, int decimals, const char *unit)
{
    snprintf(buf, len, "%.*f%s", decimals, value, unit);
    for (char *c = buf; *c; c++)
    {
        if (*c == '.')
            *c = ',';
    }
}

void formatPower(char *buf, size_t len, float watts)
{
    float w = fabsf(watts);
    if (w < 1000)
        snprintf(buf, len, "%d W", (int)roundf(w));
    else
        formatDecimal(buf, len, w / 1000.0f, 1, " kW");
}

// Label (small) and value (large) centered in a column, plus an optional sub-label.
void drawTile(int cx, const char *label, const char *value, const char *sub)
{
    drawTextCentered((GFXfont *)&Roboto12, label, cx, 88);
    drawTextCentered((GFXfont *)&Roboto30, value, cx, 145);
    if (sub && *sub)
        drawTextCentered((GFXfont *)&Roboto12, sub, cx, 178);
}

void drawLiveRow(JsonObject now)
{
    const int tileW = EPD_WIDTH / 4;
    char value[16];
    char sub[32];

    // PV
    if (now["solar"].isNull())
        strcpy(value, "--");
    else
        formatPower(value, sizeof(value), now["solar"].as<float>());
    drawTile(tileW / 2, "PV", value, "");

    // Consumption
    if (now["consumption"].isNull())
        strcpy(value, "--");
    else
        formatPower(value, sizeof(value), now["consumption"].as<float>());
    drawTile(tileW + tileW / 2, "Verbrauch", value, "");

    // Grid: positive = import
    sub[0] = '\0';
    if (now["grid"].isNull())
    {
        strcpy(value, "--");
    }
    else
    {
        float grid = now["grid"].as<float>();
        formatPower(value, sizeof(value), grid);
        if (grid > POWER_IDLE_THRESHOLD_W)
            strcpy(sub, "Bezug");
        else if (grid < -POWER_IDLE_THRESHOLD_W)
            strcpy(sub, "Einspeisung");
    }
    drawTile(2 * tileW + tileW / 2, "Netz", value, sub);

    // Battery: positive = charging
    sub[0] = '\0';
    if (now["battery_soc"].isNull())
        strcpy(value, "--");
    else
        snprintf(value, sizeof(value), "%d %%", (int)roundf(now["battery_soc"].as<float>()));
    if (!now["battery"].isNull())
    {
        float battery = now["battery"].as<float>();
        char power[16];
        formatPower(power, sizeof(power), battery);
        if (battery > POWER_IDLE_THRESHOLD_W)
            snprintf(sub, sizeof(sub), "Laden %s", power);
        else if (battery < -POWER_IDLE_THRESHOLD_W)
            snprintf(sub, sizeof(sub), "Entladen %s", power);
        else
            strcpy(sub, "Standby");
    }
    drawTile(3 * tileW + tileW / 2, "Akku", value, sub);

    for (int i = 1; i < 4; i++)
    {
        epd_fill_rect(i * tileW - 1, STATUS_BAR_END_Y + 14, 2, ENERGY_LIVE_ROW_BOTTOM - STATUS_BAR_END_Y - 24, COLOR_GRAY, framebuffer);
    }
    drawHSeparator(ENERGY_LIVE_ROW_BOTTOM);
}

void drawTodayItem(int cx, const char *label, JsonVariant value, int decimals, const char *unit)
{
    char buf[20];
    if (value.isNull())
        strcpy(buf, "--");
    else
        formatDecimal(buf, sizeof(buf), value.as<float>(), decimals, unit);

    drawTextCentered((GFXfont *)&Roboto12, label, cx, ENERGY_LIVE_ROW_BOTTOM + 34);
    drawTextCentered((GFXfont *)&Roboto20, buf, cx, ENERGY_LIVE_ROW_BOTTOM + 72);
}

void drawTodayRow(JsonObject today)
{
    const int itemW = EPD_WIDTH / 5;
    drawTodayItem(itemW / 2, "PV heute", today["solar"], 1, " kWh");
    drawTodayItem(itemW + itemW / 2, "Verbrauch heute", today["consumption"], 1, " kWh");
    drawTodayItem(2 * itemW + itemW / 2, "Bezug", today["grid_import"], 1, " kWh");
    drawTodayItem(3 * itemW + itemW / 2, "Einspeisung", today["grid_export"], 1, " kWh");
    drawTodayItem(4 * itemW + itemW / 2, "Autarkie", today["autarky"], 0, " %");

    drawHSeparator(ENERGY_TODAY_ROW_BOTTOM);
}

// Picks a gridline step so that the axis has about 2-4 ticks.
float niceStep(float maxValue)
{
    static const float steps[] = {0.1f, 0.2f, 0.25f, 0.5f, 1.0f, 2.0f, 2.5f, 5.0f, 10.0f, 20.0f};
    for (float step : steps)
    {
        if (maxValue / step <= 4)
            return step;
    }
    return 50.0f;
}

void drawLegendItem(int x, int y, uint8_t color, const char *label)
{
    epd_fill_rect(x, y - 14, 16, 16, color, framebuffer);
    epd_draw_rect(x, y - 14, 16, 16, COLOR_BLACK, framebuffer);
    int tx = x + 24;
    int ty = y;
    writeln((GFXfont *)&Roboto12, label, &tx, &ty, framebuffer);
}

// Two bars per hour of today: PV (gray) and consumption (black). Hours still to come stay empty.
void drawHourlyGraph(JsonArray hourly)
{
    float maxValue = 0;
    for (JsonObject hour : hourly)
    {
        maxValue = max(maxValue, hour["solar"].as<float>());
        maxValue = max(maxValue, hour["consumption"].as<float>());
    }

    float step = niceStep(maxValue);
    int ticks = max(1, (int)ceilf(maxValue / step));
    float axisMax = ticks * step;
    const int plotH = GRAPH_BOTTOM - GRAPH_TOP;
    const int plotW = 24 * GRAPH_SLOT_W;

    // Title and legend
    int titleX = 20;
    int titleY = GRAPH_TOP - 22;
    writeln((GFXfont *)&Roboto12, "Heute (kWh)", &titleX, &titleY, framebuffer);
    drawLegendItem(EPD_WIDTH - 330, GRAPH_TOP - 22, COLOR_GRAY, "PV");
    drawLegendItem(EPD_WIDTH - 220, GRAPH_TOP - 22, COLOR_BLACK, "Verbrauch");

    // Gridlines with labels
    for (int t = 1; t <= ticks; t++)
    {
        int y = GRAPH_BOTTOM - (int)(plotH * (t * step) / axisMax);
        epd_draw_hline(GRAPH_PLOT_X, y, plotW, COLOR_LIGHT_GRAY, framebuffer);
        char label[10];
        formatDecimal(label, sizeof(label), t * step, step < 1.0f ? 1 : 0, "");
        drawTextRight((GFXfont *)&Roboto12, label, GRAPH_PLOT_X - 10, y + 8);
    }

    // Bars
    int hour = 0;
    for (JsonObject entry : hourly)
    {
        if (hour >= 24)
            break;
        int slotX = GRAPH_PLOT_X + hour * GRAPH_SLOT_W;
        int solarH = (int)(plotH * entry["solar"].as<float>() / axisMax);
        int consH = (int)(plotH * entry["consumption"].as<float>() / axisMax);
        if (solarH > 0)
            epd_fill_rect(slotX + 3, GRAPH_BOTTOM - solarH, GRAPH_BAR_W, solarH, COLOR_GRAY, framebuffer);
        if (consH > 0)
            epd_fill_rect(slotX + 3 + GRAPH_BAR_W + 2, GRAPH_BOTTOM - consH, GRAPH_BAR_W, consH, COLOR_BLACK, framebuffer);
        hour++;
    }

    // Baseline and hour labels
    epd_fill_rect(GRAPH_PLOT_X, GRAPH_BOTTOM, plotW, 2, COLOR_BLACK, framebuffer);
    for (int h = 0; h < 24; h += 3)
    {
        int slotX = GRAPH_PLOT_X + h * GRAPH_SLOT_W;
        char label[4];
        snprintf(label, sizeof(label), "%d", h);
        drawTextCentered((GFXfont *)&Roboto12, label, slotX + GRAPH_SLOT_W / 2, GRAPH_BOTTOM + 28);
    }
}

void renderEnergyPage(JsonDocument &doc)
{
    drawLiveRow(doc["now"]);
    drawTodayRow(doc["today"]);
    drawHourlyGraph(doc["hourly"]);
}
