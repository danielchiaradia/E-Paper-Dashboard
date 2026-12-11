// Page 1: room climate + hourly weather forecast. Header-only: include from main.cpp only.
#pragma once
#include <ArduinoJson.h>
#include "display.h"
#include "icons.h"
#include "weatherIcon72.h"

#define FORECAST_HOURS 5

// Maps WMO weather codes with a day/night suffix (e.g. "61n") to icons.
const uint8_t *translateIcon(String icon_id)
{
    if (icon_id == "0d")
        return wi_day_sunny_data;
    if (icon_id == "0n")
        return wi_night_clear_data;
    if (icon_id == "1d" || icon_id == "2d")
        return wi_day_sunny_overcast_data;
    if (icon_id == "1n" || icon_id == "2n")
        return wi_night_partly_cloudy_data;
    if (icon_id == "3d")
        return wi_day_cloudy_data;
    if (icon_id == "3n")
        return wi_night_cloudy_data;
    if (icon_id == "45d" || icon_id == "48d")
        return wi_day_fog_data;
    if (icon_id == "45n" || icon_id == "48n")
        return wi_night_fog_data;
    if (icon_id == "51d" || icon_id == "53d" || icon_id == "55d" || icon_id == "56d" || icon_id == "57d")
        return wi_day_sprinkle_data;
    if (icon_id == "51n" || icon_id == "53n" || icon_id == "55n" || icon_id == "56n" || icon_id == "57n")
        return wi_night_alt_sprinkle_data;
    if (icon_id == "61d" || icon_id == "63d" || icon_id == "65d" || icon_id == "66d" || icon_id == "67d")
        return wi_day_rain_data;
    if (icon_id == "61n" || icon_id == "63n" || icon_id == "65n" || icon_id == "66n" || icon_id == "67n")
        return wi_night_alt_rain_data;
    if (icon_id == "71d" || icon_id == "73d" || icon_id == "75d" || icon_id == "77d" || icon_id == "85d")
        return wi_day_snow_data;
    if (icon_id == "71n" || icon_id == "73n" || icon_id == "75n" || icon_id == "77n" || icon_id == "85n")
        return wi_night_snow_data;
    if (icon_id == "80d" || icon_id == "81d" || icon_id == "82d")
        return wi_day_showers_data;
    if (icon_id == "80n" || icon_id == "81n" || icon_id == "82n")
        return wi_night_alt_showers_data;
    if (icon_id == "95d" || icon_id == "96d" || icon_id == "99d")
        return wi_day_lightning_data;
    if (icon_id == "95n" || icon_id == "96n" || icon_id == "99n")
        return wi_night_alt_lightning_data;

    return wi_day_sunny_data;
}

void drawRoom(int x, int y, float humidity, float temperature, const char *title, bool windowOpen)
{
    int titleX = x + 50;
    int titleY = y - 20;
    writeln((GFXfont *)&Roboto20, title, &titleX, &titleY, framebuffer);

    Rect_t humidityArea = {
        .x = x,
        .y = y,
        .width = humidity_width,
        .height = humidity_height};
    epd_copy_to_framebuffer(humidityArea, (uint8_t *)humidity_data, framebuffer);

    int humValX = x + humidity_width + 10;
    int humValY = y + humidity_height / 2 + 15;
    char humidityChar[10];
    snprintf(humidityChar, sizeof(humidityChar), "%0.1f %%", humidity);
    writeln((GFXfont *)&Roboto20, humidityChar, &humValX, &humValY, framebuffer);

    Rect_t temperatureArea = {
        .x = x + 8,
        .y = y + humidity_height + 20,
        .width = temperature_width,
        .height = temperature_height};
    epd_copy_to_framebuffer(temperatureArea, (uint8_t *)temperature_data, framebuffer);
    // https://github.com/erikflowers/weather-icons/tree/master/svg
    int tempValX = x + humidity_width + 10;
    int tempValY = temperatureArea.y + temperature_height / 2 + 15;

    char tempChar[10];
    snprintf(tempChar, sizeof(tempChar), "%0.1f °C", temperature);
    writeln((GFXfont *)&Roboto20, tempChar, &tempValX, &tempValY, framebuffer);

    if (windowOpen)
    {
        Rect_t windowArea = {
            .x = titleX + 27,
            .y = titleY - 38,
            .width = open_window_width,
            .height = open_window_height};
        epd_copy_to_framebuffer(windowArea, (uint8_t *)open_window_data, framebuffer);
    }
}

void drawHourForecast(JsonArray hourly, int startY)
{
    // The forecast is missing until Node-RED has fetched it once after a restart.
    if (hourly.size() < FORECAST_HOURS)
    {
        Logger.log("Weather forecast missing, skipping");
        return;
    }

    int y = startY + 160;

    for (int i = 0; i < FORECAST_HOURS; i++)
    {
        int hourX = 40 + (i * 180);
        // Icon
        Rect_t iconArea = {
            .x = hourX + 5,
            .y = y - 110,
            .width = 142,
            .height = 142};

        const uint8_t *icon = translateIcon(hourly[i]["icon"] | "");
        epd_copy_to_framebuffer(iconArea, (uint8_t *)icon, framebuffer);

        // Time
        int timeY = startY + 50;
        int timeX = hourX + 28;
        writeln((GFXfont *)&Roboto20, hourly[i]["time"] | "", &timeX, &timeY, framebuffer);

        // Probability (the backend key is spelled "propability")
        int propY = startY + 210;
        int propX = hourX + 50;
        char propability[10];
        snprintf(propability, sizeof(propability), "%i %%", hourly[i]["propability"].as<int>());
        writeln((GFXfont *)&Roboto12, propability, &propX, &propY, framebuffer);
    }
}

void renderClimatePage(JsonDocument &doc)
{
    int x = 20;
    int width = (EPD_WIDTH - x) / 3;

    int roomSeperatorHeight = EPD_HEIGHT - STATUS_BAR_END_Y - 270;
    for (int i = 0; i < SEPERATOR_THICKNESS; i++)
    {
        epd_draw_vline(x + width - 20 - i, STATUS_BAR_END_Y, roomSeperatorHeight, COLOR_BLACK, framebuffer);
        epd_draw_vline(x + 2 * width - 20 - i, STATUS_BAR_END_Y, roomSeperatorHeight, COLOR_BLACK, framebuffer);
    }

    drawRoom(x + 40, 110, doc["outdoor-temp-sensor"]["humidity"].as<float>(), doc["outdoor-temp-sensor"]["temperature"].as<float>(), "Bad", false);
    drawRoom(x + width + 40, 110, doc["living-temp-sensor"]["humidity"].as<float>(), doc["living-temp-sensor"]["temperature"].as<float>(), "Wohn", false);
    drawRoom(x + width + width + 40, 110, doc["sleep-temp-sensor"]["humidity"].as<float>(), doc["sleep-temp-sensor"]["temperature"].as<float>(), "Schlaf", false);

    // Weather h separator
    drawHSeparator(roomSeperatorHeight + STATUS_BAR_END_Y);

    int weatherForecastY = roomSeperatorHeight + STATUS_BAR_END_Y + SEPERATOR_THICKNESS;
    drawHourForecast(doc["weather"]["hourly"], weatherForecastY);
}
