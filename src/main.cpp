// Single translation unit: page and display modules are header-only and must only be
// included here (the font/icon headers and Logger.h define globals).
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include "epd_driver.h"
#include "esp_adc_cal.h"
#include "esp_wifi.h"
#include "Logger.h"
#include "Secrets.h"
#include "Defines.h"
#include "display.h"
#include "page_climate.h"
#include "page_energy.h"

// Top button (GPIO35) wakes the device and switches to the next page.
#define BUTTON_PIN 35
#define BUTTON_WAKEUP_PIN_BITMASK (1ULL << BUTTON_PIN)

// Default refresh interval; the backend overrides it with the "sleep" field.
#define DISPLAY_REFRESH_RATE_SECS 600
#define MIN_SLEEP_SECS 60
#define MAX_SLEEP_SECS (12 * 3600)
#define MAX_ERROR_BACKOFF_SECS 3600

#define BATT_PIN 36
// Below this the cell is protected: show a message once, then sleep until the button is pressed.
#define BATT_CUTOFF_VOLTAGE 3.3f
// Readings below this mean no battery is connected (e.g. USB only), so no cutoff.
#define BATT_ABSENT_VOLTAGE 2.5f

// The EPD driver's timings assume 240 MHz; WiFi runs fine at 80 MHz and uses less power.
// Core 2.x: the driver re-derives the WPA key on every wake (CPU-bound): 240 MHz connects in
// ~1.45 s vs ~4.2 s at 80 MHz, so the higher clock costs less energy overall.
#ifndef CPU_MHZ_NETWORK
#define CPU_MHZ_NETWORK 240
#endif
#define CPU_MHZ_DISPLAY 240

struct PageDef
{
    const char *title;
    const char *urlSuffix;
    void (*render)(JsonDocument &doc);
};

const PageDef pages[] = {
    {"Klima", "", renderClimatePage},
    {"Energie", "/energy", renderEnergyPage},
};
const uint8_t PAGE_COUNT = sizeof(pages) / sizeof(pages[0]);

// Kept across deep sleep, reset on power-on.
RTC_DATA_ATTR int32_t channel = -1;
RTC_DATA_ATTR uint8_t bssid[6];
RTC_DATA_ATTR uint8_t currentPage = 0;
RTC_DATA_ATTR uint8_t failCount = 0;
RTC_DATA_ATTR bool lowBatteryShown = false;
// Set when the button was pressed while awake; the next wake then counts as a button wake.
RTC_DATA_ATTR bool pendingPageAdvance = false;

// True if the WiFi driver's stored config already targets our AP (same SSID, password,
// channel and BSSID). WiFi.begin() in Arduino core 2.x always rewrites the config, which
// discards the driver's cached WPA key and costs ~2.5 s of key derivation at 80 MHz.
bool storedWifiConfigMatches()
{
    wifi_config_t conf;
    if (esp_wifi_get_config(WIFI_IF_STA, &conf) != ESP_OK)
        return false;
    return strncmp((const char *)conf.sta.ssid, WIFI_SSID, sizeof(conf.sta.ssid)) == 0 &&
           strncmp((const char *)conf.sta.password, WIFI_PASSWD, sizeof(conf.sta.password)) == 0 &&
           conf.sta.bssid_set && memcmp(conf.sta.bssid, bssid, sizeof(bssid)) == 0 &&
           conf.sta.channel == channel;
}

// The button only wakes the device from deep sleep. Presses during the awake phase
// (WiFi, fetch, panel refresh: several seconds) are caught by this interrupt instead.
volatile bool pressedWhileAwake = false;
void IRAM_ATTR onButtonPress()
{
    pressedWhileAwake = true;
}

float readBatteryVoltage()
{
    int vref = 1100;
    esp_adc_cal_characteristics_t adc_chars;
    esp_adc_cal_value_t val_type = esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_11, ADC_WIDTH_BIT_12, 1100, &adc_chars);
    if (val_type == ESP_ADC_CAL_VAL_EFUSE_VREF)
    {
        vref = adc_chars.vref;
    }

    // The battery divider is only powered while the EPD power is on (see LilyGo demo).
    epd_poweron();
    delay(10); // Make adc measurement more accurate
    uint16_t v = analogRead(BATT_PIN);
    epd_poweroff();

    return ((float)v / 4095.0) * 2.0 * 3.3 * (vref / 1000.0);
}

void waitForButtonRelease()
{
    // A button still held at sleep time would wake the device again right away.
    pinMode(BUTTON_PIN, INPUT);
    unsigned long start = millis();
    while (digitalRead(BUTTON_PIN) == LOW && millis() - start < 5000)
    {
        delay(20);
    }
}

void watchButton()
{
    // Let the press that woke us finish (incl. release bounce) before listening for new ones.
    waitForButtonRelease();
    delay(50);
    attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), onButtonPress, FALLING);
}

void goToSleep(uint32_t seconds)
{
    waitForButtonRelease();
    epd_poweroff_all();
    if (pressedWhileAwake)
    {
        // Wake again right away and show the next page.
        Logger.log("Button pressed while awake");
        pendingPageAdvance = true;
        seconds = 1;
    }
    Logger.log("Awake for %l ms, going to deep sleep for %i s", (long)millis(), (int)seconds);
    esp_sleep_enable_ext1_wakeup(BUTTON_WAKEUP_PIN_BITMASK, ESP_EXT1_WAKEUP_ALL_LOW);
    if (seconds > 0)
    {
        esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);
    }
    esp_deep_sleep_start();
}

void radioOff()
{
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
}

// On repeated failures the display is only redrawn for the first failure or a button press,
// and the retry interval doubles, so an offline backend does not drain the battery.
void failAndSleep(const char *message, bool buttonWake)
{
    Logger.log("Failure: %s", message);
    radioOff();
    setCpuFrequencyMhz(CPU_MHZ_DISPLAY);

    if (failCount == 0 || buttonWake)
    {
        drawMessage(message);
    }

    uint32_t backoff = min((uint32_t)DISPLAY_REFRESH_RATE_SECS << min((int)failCount, 8), (uint32_t)MAX_ERROR_BACKOFF_SECS);
    if (failCount < 255)
        failCount++;
    goToSleep(backoff);
}

// Starts connecting and returns immediately: the connect runs in the WiFi driver task on
// core 0, so the caller can draw the loading indicator meanwhile. Call finishWifi() next.
void startWifi()
{
    WiFi.hostname(HOSTNAME);
    WiFi.mode(WIFI_STA);

    IPAddress local_IP(192, 168, 178, 56);
    IPAddress gateway(192, 168, 178, 1);
    IPAddress subnet(255, 255, 255, 0);
    WiFi.config(local_IP, gateway, subnet);
    WiFi.setAutoConnect(true);
    WiFi.setAutoReconnect(true);
    WiFi.persistent(true);

    if (channel < 0)
    {
        WiFi.begin(WIFI_SSID, WIFI_PASSWD);
    }
    else if (storedWifiConfigMatches())
    {
        // Same config as last time: connect directly so the driver keeps its cached WPA key.
        Logger.log("Connect with stored config, channel %i", channel);
        esp_wifi_connect();
    }
    else
    {
        // Reusing channel and BSSID from the last wake skips the scan.
        Logger.log("Connect with channel %i", channel);
        WiFi.begin(WIFI_SSID, WIFI_PASSWD, channel, bssid);
    }
}

// Waits for the connect started by startWifi(), with a plain retry if the AP moved channel.
bool finishWifi()
{
    if (WiFi.waitForConnectResult() != WL_CONNECTED)
    {
        Logger.log("Could not connect to WiFi. Channel changed?");
        channel = -1;
        WiFi.begin(WIFI_SSID, WIFI_PASSWD);

        if (WiFi.waitForConnectResult() != WL_CONNECTED)
        {
            return false;
        }
    }

    if (channel == -1)
    {
        channel = WiFi.channel();
        memcpy(bssid, WiFi.BSSID(), sizeof(bssid));
    }

    Logger.log("...Connected! IP Address: %s", WiFi.localIP().toString().c_str());
    Logger.log("Signal strength: %i", WiFi.RSSI());
    return true;
}

void reportError(const char *error)
{
    HTTPClient http;
    http.setTimeout(5000);
    http.begin(DASHBOARD_LOG_URL);
    http.POST(error);
    http.end();
}

bool retrieveData(const String &url, JsonDocument &doc)
{
    HTTPClient http;
    http.setTimeout(10000);
    http.begin(url);
    int httpCode = http.GET();

    if (httpCode != HTTP_CODE_OK)
    {
        Logger.log("HTTP error %i", httpCode);
        http.end();
        return false;
    }

    String payload = http.getString();
    http.end();
    Logger.log("Payload: %s", payload.c_str());

    DeserializationError error = deserializeJson(doc, payload);
    if (error)
    {
        reportError(error.c_str());
        return false;
    }
    if (doc.isNull())
    {
        reportError("document is null");
        return false;
    }
    return true;
}

void setup()
{
    Serial.begin(115200);
#ifdef DEBUG_LOG
    Logger.setEnable(true);
#endif

    esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
    bool buttonWake = wakeCause == ESP_SLEEP_WAKEUP_EXT1 || pendingPageAdvance;
    pendingPageAdvance = false;
    Logger.log("Setup at %l ms, wake cause %i, button %T", (long)millis(), (int)wakeCause, buttonWake);


    if (currentPage >= PAGE_COUNT)
        currentPage = 0;
    if (buttonWake)
    {
        currentPage = (currentPage + 1) % PAGE_COUNT;
    }
    Logger.log("Page %i", currentPage);
    const PageDef &page = pages[currentPage];
    watchButton();

    // Read the battery before WiFi so the voltage does not sag under radio load.
    displayInit();
    float batteryVoltage = readBatteryVoltage();
    if (batteryVoltage > BATT_ABSENT_VOLTAGE && batteryVoltage < BATT_CUTOFF_VOLTAGE)
    {
        Logger.log("Battery low: %f V", batteryVoltage);
        if (!lowBatteryShown)
        {
            drawMessage("Akku leer - bitte laden", "Nach dem Laden die Taste druecken");
            lowBatteryShown = true;
        }
        goToSleep(0); // button wake only
    }
    lowBatteryShown = false;

    long wifiStart = millis();
    startWifi();

    // Visual feedback for a button press, drawn while WiFi connects in the background.
    // Still at 240 MHz here, which the EPD timings need. Timer wakes skip it to save energy.
    if (buttonWake)
    {
        long indicatorStart = millis();
        drawLoadingIndicator(page.title);
        Logger.log("Indicator shown at %l ms, took %i ms", (long)millis(), (int)(millis() - indicatorStart));
    }

    setCpuFrequencyMhz(CPU_MHZ_NETWORK);
    if (!finishWifi())
    {
        failAndSleep("Keine WLAN-Verbindung", buttonWake);
    }
    Logger.log("Wifi connect took %i ms.", (int)(millis() - wifiStart));

    long fetchStart = millis();
    DynamicJsonDocument doc(64 * 1024);
    if (!retrieveData(String(DASHBOARD_URL) + page.urlSuffix, doc))
    {
        failAndSleep("Keine Daten vom Server", buttonWake);
    }
    Logger.log("Fetch took %i ms.", (int)(millis() - fetchStart));

    // Radio off before the panel refresh, which takes a few seconds.
    radioOff();
    setCpuFrequencyMhz(CPU_MHZ_DISPLAY);
    failCount = 0;

    int sleepSecs = doc["sleep"] | DISPLAY_REFRESH_RATE_SECS;
    sleepSecs = constrain(sleepSecs, MIN_SLEEP_SECS, MAX_SLEEP_SECS);
#ifdef DEBUG_SLEEP_SECS
    sleepSecs = DEBUG_SLEEP_SECS; // fast wake cycles for timing measurements
#endif

    long drawStart = millis();
    beginFrame();
    drawStatusBar(doc["updated"] | "", batteryVoltage, page.title, currentPage, PAGE_COUNT);
    page.render(doc);
    flushFrame();
    Logger.log("Draw took %i ms.", (int)(millis() - drawStart));

    goToSleep(sleepSecs);
}

void loop()
{
    // Never reached: setup() always ends in deep sleep.
    delay(3000);
}
