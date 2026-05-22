/* 包含文件 ------------------------------------------------------------------*/
#include "DEV_Config.h"
#include "EPD.h"
#include "GUI_Paint.h"
#include "ssd1680_native.h"
#include "imagedata.h"
#include "fonts.h"
#include "font_new_cn.h"
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <Wire.h>
#include <math.h>
#include <string.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoOTA.h>
#include <LittleFS.h>
#include <FS.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <miniz.h>
#include <memory>
#include <new>
#include <vector>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// 解压 Gzip 数据的辅助函数
bool gzip_decode(uint8_t* input, size_t inputLen, String &output) {
    printf("gzip start. Free Heap: %u\r\n", ESP.getFreeHeap());
    tinfl_decompressor* inflator = (tinfl_decompressor*)malloc(sizeof(tinfl_decompressor));
    if (!inflator) {
        printf("Failed to allocate inflator. Free Heap: %u\r\n", ESP.getFreeHeap());
        return false;
    }
    tinfl_init(inflator);

    const size_t MAX_OUT = 24576; // 减小缓冲区以节省内存 (原 48000)
    uint8_t* outBuf = (uint8_t*)malloc(MAX_OUT);
    if (!outBuf) {
        printf("miniz malloc failed. Need %u, Free %u\r\n", MAX_OUT, ESP.getFreeHeap());
        free(inflator);
        return false;
    }

    size_t in_bytes = inputLen;
    size_t out_bytes = MAX_OUT;
    int flags = TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF;

    size_t offset = 0;
    if (inputLen > 10 && input[0] == 0x1F && input[1] == 0x8B) {
        offset = 10; 
        flags = TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF;
    }

    int status = tinfl_decompress(inflator, (const uint8_t*)(input + offset), &in_bytes, outBuf, (uint8_t*)outBuf, &out_bytes, flags);

    if (status != TINFL_STATUS_FAILED) {
        output = String((char*)outBuf, out_bytes);
        free(outBuf);
        free(inflator);
        return true;
    }
    
    printf("miniz inflate error: %d\r\n", status);
    free(outBuf);
    free(inflator);
    return false;
}

// I2C 引脚
#define PIN_I2C_SDA 5
#define PIN_I2C_SCL 4
#define SHT4X_I2C_ADDR 0x44

UBYTE *BlackImage = NULL;
UBYTE *PrevBlackImage = NULL;

// 按键
#define BUTTON_PIN 15
const unsigned long BTN_DEBOUNCE_MS = 10;
const unsigned long BTN_DBLCLICK_MS = 500;
const unsigned long BTN_LONG2_MS = 2000;
const unsigned long BTN_MINPRESS_MS = 15;
 
const unsigned long BTN_REFRESH_MIN_MS = 20000;
int btnStableState = HIGH;
int btnLastStableState = HIGH;
unsigned long btnLastChangeMs = 0;
bool btnPressedActive = false;
unsigned long btnPressedStartMs = 0;
bool btnLong2Sent = false;
bool btnClickPending = false;
unsigned long btnClickPendingMs = 0;
bool btnEventResetPending = false;
unsigned long btnEventResetAtMs = 0;
bool refreshInProgress = false;
unsigned long lastEpdRefreshMs = 0;
int btnEventSeq = 0;
bool epdPanelInitialized = false;

typedef struct {
    int raw;
    TickType_t tick;
} BtnEdge;
static QueueHandle_t btnQueue = NULL;
static volatile int btnIsrLastRaw = HIGH;
static void IRAM_ATTR onButtonChange();
static void ButtonTask(void* pv);

static inline void epdSpiBegin() {
}

static inline void epdSpiEnd() {
}

// 存储变量
float last_indoor_temp = -999.0;
int last_indoor_humi = -1;
float realtime_indoor_temp = -999.0;
int realtime_indoor_humi = -1;
unsigned long lastSensorSampleMs = 0;
float lastSensorTemp = 0;
int lastSensorHumi = 0;
double indoorTempWeightedSumMs = 0;
double indoorHumiWeightedSumMs = 0;
double indoorWeightTotalMs = 0;

const float TEMP_UPDATE_THRESHOLD = 0.3f;
const int HUMI_UPDATE_THRESHOLD = 2;
int lastDisplayMinute = -1;
int lastNtpSyncYday = -1;
int lastHaUpdateYday = -1;
int toggleIcon = 1;
unsigned long lastMinuteTickMs = 0;

// 天气和 HA 数据
struct DailyForecast {
    String date;
    String tempMax;
    String tempMin;
    String iconDay;
    String textDay;
    String precip; // 降水量
};
std::vector<DailyForecast> forecasts;

struct HAData {
    String lunar_year;  // 乙巳蛇年
    String lunar_date;  // 冬月廿七
    String shujiu;      // 三九 第8天
    String birthday_summary; // 滚动显示的生日信息
};
HAData haData;

struct CurrentWeather {
    String temp;
    String icon;
    String text;
    String windDir;
    String windScale;
    String windSpeed;
    String humidity;
    String pressure;
    String feelsLike;
};
CurrentWeather currentKw;

static String strTrim(const String& s) {
    int start = 0;
    int end = (int)s.length() - 1;
    while (start <= end && (s[start] == ' ' || s[start] == '\r' || s[start] == '\n' || s[start] == '\t')) start++;
    while (end >= start && (s[end] == ' ' || s[end] == '\r' || s[end] == '\n' || s[end] == '\t')) end--;
    if (end < start) return "";
    return s.substring(start, end + 1);
}

static bool mqttEnsureConnected(bool force);
static void mqttPublishKV(const String& sub, const String& payload);
static void mqttPublishButtonEvent(const char* payload, bool retained);
static void mqttPublishButtonEventSeq(const char* kind);

 

static void mqttPublishButtonEventSeq(const char* kind);

// handleButton 已被 ButtonTask 取代，保留空定义或删除
static void handleButton() {}

static void IRAM_ATTR onButtonChange() {
    if (!btnQueue) return;
    BtnEdge e;
    int r = digitalRead(BUTTON_PIN);
    if (r != btnIsrLastRaw) {
        btnIsrLastRaw = r;
        e.raw = r;
        e.tick = xTaskGetTickCountFromISR();
        BaseType_t hpw = pdFALSE;
        xQueueSendFromISR(btnQueue, &e, &hpw);
        if (hpw == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    }
}

static void ButtonTask(void* pv) {
    for (;;) {
        BtnEdge e;
        bool got = (xQueueReceive(btnQueue, &e, 10 / portTICK_PERIOD_MS) == pdTRUE);
        TickType_t nowTick = xTaskGetTickCount();
        unsigned long now = (unsigned long)nowTick * portTICK_PERIOD_MS;
        if (got) {
            int raw = e.raw;
            unsigned long e_ms = (unsigned long)e.tick * portTICK_PERIOD_MS;
            if (raw != btnStableState && (e_ms - btnLastChangeMs) >= BTN_DEBOUNCE_MS) {
                btnLastStableState = btnStableState;
                btnStableState = raw;
                btnLastChangeMs = e_ms;
                if (btnStableState == LOW) {
                    btnPressedActive = true;
                    btnPressedStartMs = e_ms;
                    btnLong2Sent = false;
                } else {
                    if (btnPressedActive) {
                        btnPressedActive = false;
                        unsigned long held = e_ms - btnPressedStartMs;
                        if (btnLong2Sent) {
                            btnClickPending = false;
                        } else {
                            if (held >= BTN_MINPRESS_MS) {
                                if (btnClickPending && (e_ms - btnClickPendingMs) <= BTN_DBLCLICK_MS) {
                                    btnClickPending = false;
                                    mqttEnsureConnected(true);
                                    mqttPublishButtonEventSeq("double");
                                } else {
                                    btnClickPending = true;
                                    btnClickPendingMs = e_ms;
                                }
                            } else {
                                btnClickPending = false;
                            }
                        }
                    }
                }
            }
        }
        if (btnPressedActive) {
            unsigned long held = now - btnPressedStartMs;
            int cur = digitalRead(BUTTON_PIN);
            if (!btnLong2Sent && held >= BTN_LONG2_MS) {
                btnLong2Sent = true;
                mqttEnsureConnected(true);
                mqttPublishButtonEventSeq("long_2s");
                btnClickPending = false;
            }
            // 释放回退：当前为HIGH且持续时间超过15ms（比防抖稍长，容忍按住时的微小接触不良）
            if (cur == HIGH && (now - btnLastChangeMs) >= 15) {
                btnLastStableState = btnStableState;
                btnStableState = HIGH;
                btnLastChangeMs = now;
                btnPressedActive = false;
                unsigned long held2 = now - btnPressedStartMs;
                if (btnLong2Sent) {
                    btnClickPending = false;
                } else {
                    if (held2 >= BTN_MINPRESS_MS) {
                        if (btnClickPending && (now - btnClickPendingMs) <= BTN_DBLCLICK_MS) {
                            btnClickPending = false;
                            mqttEnsureConnected(true);
                            mqttPublishButtonEventSeq("double");
                        } else {
                            btnClickPending = true;
                            btnClickPendingMs = now;
                        }
                    } else {
                        btnClickPending = false;
                    }
                }
            }
        }
        if (btnClickPending && (now - btnClickPendingMs) > BTN_DBLCLICK_MS && !btnPressedActive) {
            btnClickPending = false;
            mqttEnsureConnected(true);
            mqttPublishButtonEventSeq("single");
        }
        vTaskDelay(1);
    }
}

static String normalizeWindDir(const String& s) {
    if (s.indexOf("无持续风向") >= 0) return "VAR";
    bool hasN = s.indexOf("北") >= 0;
    bool hasS = s.indexOf("南") >= 0;
    bool hasE = s.indexOf("东") >= 0;
    bool hasW = s.indexOf("西") >= 0;
    if (hasN && hasE) return "NE";
    if (hasN && hasW) return "NW";
    if (hasS && hasE) return "SE";
    if (hasS && hasW) return "SW";
    if (hasN) return "N";
    if (hasS) return "S";
    if (hasE) return "E";
    if (hasW) return "W";
    return s;
}

static bool extractValueFromMultiline(const String& text, const String& key, String& out) {
    int pos = text.indexOf(key + ":");
    int colon = -1;
    if (pos >= 0) {
        colon = text.indexOf(':', pos);
    } else {
        pos = text.indexOf(key + "：");
        if (pos >= 0) {
            colon = text.indexOf('：', pos);
        }
    }
    if (pos < 0) return false;
    if (colon < 0) return false;
    int lineEnd = text.indexOf('\n', colon + 1);
    if (lineEnd < 0) lineEnd = (int)text.length();
    out = strTrim(text.substring(colon + 1, lineEnd));
    return out.length() > 0;
}

static bool extractFirstInt(const String& s, int* out) {
    int n = 0;
    bool has = false;
    for (size_t i = 0; i < s.length(); i++) {
        char c = s.charAt(i);
        if (c >= '0' && c <= '9') {
            has = true;
            n = n * 10 + (c - '0');
        } else if (has) {
            break;
        }
    }
    if (has) { *out = n; return true; }
    return false;
}

static bool extractFestivalDays(const String& s, int* out) {
    if (s.indexOf("今天") >= 0 || s.indexOf("今日") >= 0) {
        *out = 0;
        return true;
    }
    return extractFirstInt(s, out);
}

static bool extractBirthdayDays(const String& s, int* out) {
    if (s.indexOf("今天") >= 0 || s.indexOf("今日") >= 0) {
        *out = 0;
        return true;
    }
    return extractFirstInt(s, out);
}

static String extractNameByDigitsOrToday(const String& seg) {
    int idxDigit = -1;
    for (size_t i = 0; i < seg.length(); i++) {
        char c = seg.charAt(i);
        if (c >= '0' && c <= '9') { idxDigit = (int)i; break; }
    }
    if (idxDigit > 0) return strTrim(seg.substring(0, idxDigit));
    String t = seg;
    t.replace("今天", "");
    t.replace("今日", "");
    t.replace("距离", "");
    return strTrim(t);
}

static bool httpGetBodyToString(HTTPClient& http, String& out) {
    out = "";
    int size = http.getSize();
    WiFiClient* stream = http.getStreamPtr();
    if (!stream) return false;

    if (size > 0) {
        std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[size]);
        if (!buf) return false;
        int readn = stream->readBytes(buf.get(), size);
        if (readn <= 0) return false;
        if (readn > 2 && buf[0] == 0x1F && buf[1] == 0x8B) {
            String decoded;
            if (!gzip_decode(buf.get(), (size_t)readn, decoded)) return false;
            out = decoded;
            return true;
        }
        out = String((char*)buf.get(), (size_t)readn);
        return true;
    }

    uint32_t start = millis();
    while (millis() - start < 5000) {
        while (stream->available()) {
            out += (char)stream->read();
        }
        if (!http.connected()) break;
        delay(5);
    }
    if (out.length() == 0) return false;
    if (out.length() > 2 && (uint8_t)out[0] == 0x1F && (uint8_t)out[1] == 0x8B) {
        String decoded;
        if (!gzip_decode((uint8_t*)out.c_str(), (size_t)out.length(), decoded)) return false;
        out = decoded;
    }
    return true;
}

// 配置结构体
struct AppConfig {
    String wifi_ssid;
    String wifi_password;

    String mqtt_host;
    int    mqtt_port = 1883;
    String mqtt_user;
    String mqtt_pass;
    String mqtt_base = "home/esp32_epaper";
    String ota_password;

    String qweather_host;
    String qweather_token;
    String qweather_location;
    String qweather_lang = "zh";
    String qweather_unit = "m";
    String qweather_forecast_days = "3d"; // 3d, 7d
    int weather_now_refresh_min = 10;
    int weather_forecast_refresh_h = 6;

    String ha_host;
    int ha_port = 8123;
    String ha_token;
    String ha_lunar_entity = "sensor.lunar_calendar";

    int battery_adc_pin = -1;
    float battery_scale = 1.0f;
};

AppConfig CFG;
WiFiClient espClient;
PubSubClient mqttClient(espClient);
unsigned long lastMqttPublishMs = 0;
unsigned long lastNowFetchMs = 0;
unsigned long lastForecastFetchMs = 0;
bool mqttDiscoveryPublished = false;
unsigned long lastWifiRetryMs = 0;
const unsigned long WIFI_RETRY_INTERVAL_MS = 15000;
unsigned long lastMqttRetryMs = 0;
const unsigned long MQTT_RETRY_INTERVAL_MS = 15000;
int lastWifiStatus = WL_DISCONNECTED;
bool otaInited = false;

// 辅助函数：提取 JSON
bool jsonGetNumber(const String& json, const String& key, float* out) {
    int k = json.indexOf("\"" + key + "\"");
    if (k < 0) return false;
    int colon = json.indexOf(':', k);
    if (colon < 0) return false;
    int start = colon + 1;
    while (start < (int)json.length() && (json[start] == ' ' || json[start] == '\"')) start++;
    int end = start;
    while (end < (int)json.length() && (isdigit(json[end]) || json[end]=='.' || json[end]=='-')) end++;
    if (end <= start) return false;
    String numStr = json.substring(start, end);
    *out = numStr.toFloat();
    return true;
}

bool jsonGetString(const String& json, const String& key, String* out) {
    int k = json.indexOf("\"" + key + "\"");
    if (k < 0) return false;
    int colon = json.indexOf(':', k);
    if (colon < 0) return false;
    int quote1 = json.indexOf('\"', colon + 1);
    if (quote1 < 0) return false;
    int quote2 = json.indexOf('\"', quote1 + 1);
    if (quote2 < 0) return false;
    *out = json.substring(quote1 + 1, quote2);
    return true;
}

void loadConfig() {
    if (!LittleFS.begin(true)) {
        printf("LittleFS init failed\r\n");
        return;
    }
    File f = LittleFS.open("/conf.json", "r");
    if (!f) {
        f = LittleFS.open("/data/conf.json", "r");
        if (!f) {
            printf("conf.json not found\r\n");
            return;
        }
    }
    String json = f.readString();
    f.close();

    // 简单解析 (建议生产环境使用 ArduinoJson，但这里沿用简单解析以保持依赖最小化，
    // 不过后面 fetchHAData 必须用 ArduinoJson 因为结构太复杂)
    String s; float n;
    if (jsonGetString(json, "wifi_ssid", &s)) CFG.wifi_ssid = s;
    if (jsonGetString(json, "wifi_password", &s)) CFG.wifi_password = s;
    if (jsonGetString(json, "mqtt_host", &s)) CFG.mqtt_host = s;
    if (jsonGetNumber(json, "mqtt_port", &n)) CFG.mqtt_port = (int)n;
    if (jsonGetString(json, "mqtt_user", &s)) CFG.mqtt_user = s;
    if (jsonGetString(json, "mqtt_pass", &s)) CFG.mqtt_pass = s;
    if (jsonGetString(json, "mqtt_base", &s)) CFG.mqtt_base = s;
    if (jsonGetString(json, "ota_password", &s)) CFG.ota_password = s;

    if (jsonGetString(json, "qweather_host", &s)) CFG.qweather_host = s;
    if (jsonGetString(json, "qweather_token", &s)) CFG.qweather_token = s;
    if (jsonGetString(json, "qweather_location", &s)) CFG.qweather_location = s;
    if (jsonGetString(json, "qweather_lang", &s)) CFG.qweather_lang = s;
    if (jsonGetString(json, "qweather_unit", &s)) CFG.qweather_unit = s;
    if (jsonGetString(json, "qweather_forecast_days", &s)) CFG.qweather_forecast_days = s;
    if (jsonGetNumber(json, "weather_now_refresh_min", &n)) CFG.weather_now_refresh_min = (int)n;
    if (jsonGetNumber(json, "weather_forecast_refresh_h", &n)) CFG.weather_forecast_refresh_h = (int)n;

    if (jsonGetString(json, "ha_host", &s)) CFG.ha_host = s;
    if (jsonGetNumber(json, "ha_port", &n)) CFG.ha_port = (int)n;
    if (jsonGetString(json, "ha_token", &s)) CFG.ha_token = s;
    if (jsonGetString(json, "ha_lunar_entity", &s)) CFG.ha_lunar_entity = s;

    if (jsonGetNumber(json, "battery_adc_pin", &n)) CFG.battery_adc_pin = (int)n;
    if (jsonGetNumber(json, "battery_scale", &n)) CFG.battery_scale = n;

    printf("Config loaded. HA Host: %s\r\n", CFG.ha_host.c_str());
}

void connectWiFi() {
    if (CFG.wifi_ssid.length() == 0) return;
    printf("Connecting WiFi %s...\r\n", CFG.wifi_ssid.c_str());
    WiFi.mode(WIFI_STA);
    WiFi.begin(CFG.wifi_ssid.c_str(), CFG.wifi_password.c_str());
}

void setupOTA() {
    if (otaInited) return;
    if (CFG.ota_password.length() > 0) {
        ArduinoOTA.setPassword(CFG.ota_password.c_str());
    }
    ArduinoOTA.begin();
    otaInited = true;
}

void checkWiFiReconnect() {
    if (WiFi.status() == WL_CONNECTED) return;
    if (CFG.wifi_ssid.length() == 0) return;
    unsigned long now = millis();
    if (lastWifiRetryMs != 0 && now - lastWifiRetryMs < WIFI_RETRY_INTERVAL_MS) return;
    lastWifiRetryMs = now;
    printf("WiFi disconnected, scanning SSID %s\r\n", CFG.wifi_ssid.c_str());
    int n = WiFi.scanNetworks();
    bool found = false;
    for (int i = 0; i < n; i++) {
        if (WiFi.SSID(i) == CFG.wifi_ssid) {
            found = true;
            break;
        }
    }
    if (!found) {
        printf("Target SSID not found\r\n");
        return;
    }
    printf("Target SSID found, trying reconnect\r\n");
    WiFi.disconnect();
    WiFi.begin(CFG.wifi_ssid.c_str(), CFG.wifi_password.c_str());
}

static bool mqttEnsureConnected(bool force = false) {
    if (CFG.mqtt_host.length() == 0) return false;
    if (WiFi.status() != WL_CONNECTED) return false;
    if (!mqttClient.connected()) {
        unsigned long now = millis();
        if (!force) {
            if (lastMqttRetryMs != 0 && now - lastMqttRetryMs < MQTT_RETRY_INTERVAL_MS) return false;
        }
        lastMqttRetryMs = now;
        mqttClient.setKeepAlive(20);
        mqttClient.setServer(CFG.mqtt_host.c_str(), CFG.mqtt_port);
        String cid = "esp32_epaper_" + String((uint32_t)ESP.getEfuseMac(), HEX);
        bool ok;
        if (CFG.mqtt_user.length() > 0) {
            ok = mqttClient.connect(cid.c_str(), CFG.mqtt_user.c_str(), CFG.mqtt_pass.c_str());
        } else {
            ok = mqttClient.connect(cid.c_str());
        }
        if (!ok) {
            printf("MQTT connect failed. host=%s port=%d state=%d\r\n", CFG.mqtt_host.c_str(), CFG.mqtt_port, mqttClient.state());
            return false;
        } else {
            printf("MQTT connected. clientId=%s\r\n", cid.c_str());
        }
    }
    return true;
}

static void mqttPublishKV(const String& sub, const String& payload) {
    if (CFG.mqtt_base.length() == 0) return;
    String t = CFG.mqtt_base + "/" + sub;
    if (mqttClient.connected()) {
        bool ok = mqttClient.publish(t.c_str(), payload.c_str(), true);
        if (!ok) {
            printf("MQTT publish failed: %s\r\n", t.c_str());
        }
    }
}

static void mqttPublishButtonEvent(const char* payload, bool retained) {
    if (CFG.mqtt_base.length() == 0) return;
    String t = CFG.mqtt_base + "/button_event";
    if (mqttClient.connected()) {
        mqttClient.publish(t.c_str(), payload, retained);
    }
}
static void mqttPublishButtonEventSeq(const char* kind) {
    char buf[32];
    int seq = btnEventSeq;
    btnEventSeq = (btnEventSeq + 1) % 100;
    snprintf(buf, sizeof(buf), "%s%d", kind, seq);
    if (CFG.mqtt_base.length() > 0 && mqttClient.connected()) {
        String t = CFG.mqtt_base + "/button_event";
        mqttClient.publish(t.c_str(), buf, false);
    }
    printf("Button event: %s\r\n", buf);
}
static uint8_t sht4xCrc(const uint8_t *data, int len) {
    uint8_t crc = 0xFF;
    for (int i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            if (crc & 0x80) crc = (uint8_t)((crc << 1) ^ 0x31);
            else crc = (uint8_t)(crc << 1);
        }
    }
    return crc;
}

// 传感器读取
bool readSensor(float *temp, int *humi) {
    Wire.beginTransmission(SHT4X_I2C_ADDR);
    Wire.write(0xFD);
    if (Wire.endTransmission() != 0) return false;
    delay(20);
    Wire.requestFrom(SHT4X_I2C_ADDR, 6);
    if (Wire.available() < 6) return false;
    uint8_t rx[6];
    for (int i = 0; i < 6; i++) rx[i] = Wire.read();
    if (sht4xCrc(rx, 2) != rx[2]) return false;
    if (sht4xCrc(rx + 3, 2) != rx[5]) return false;
    uint16_t t_ticks = (rx[0] << 8) | rx[1];
    uint16_t rh_ticks = (rx[3] << 8) | rx[4];
    *temp = -45 + 175 * ((float)t_ticks / 65535.0);
    float rh = -6 + 125 * ((float)rh_ticks / 65535.0);
    if (rh > 100) rh = 100; if (rh < 0) rh = 0;
    *humi = (int)(rh + 0.5);
    return true;
}

// 获取 HA 数据
bool fetchHAData() {
    if (CFG.ha_host.length() == 0 || CFG.ha_token.length() == 0) return false;

    HTTPClient http;
    String url = "http://" + CFG.ha_host + ":" + String(CFG.ha_port) + "/api/states/" + CFG.ha_lunar_entity;
    
    printf("Fetching HA Data: %s\r\n", url.c_str());
    
    http.begin(url);
    http.addHeader("Authorization", "Bearer " + CFG.ha_token);
    http.addHeader("Content-Type", "application/json");

    int httpCode = http.GET();
    if (httpCode == 200) {
        String payload = http.getString();
        
        JsonDocument doc;
        DeserializationError error = deserializeJson(doc, payload);
        if (error) {
            printf("HA JSON parse failed: %s\r\n", error.c_str());
            http.end();
            return false;
        }

        JsonObject attrs = doc["attributes"];

        haData.lunar_year = "";
        haData.lunar_date = "";
        haData.shujiu = "";

        if (attrs.containsKey("今天的农历日期")) {
            JsonVariant v = attrs["今天的农历日期"];
            if (v.is<JsonObject>()) {
                JsonObject o = v.as<JsonObject>();
                if (o.containsKey("年")) haData.lunar_year = o["年"].as<String>();
                if (o.containsKey("日期")) haData.lunar_date = o["日期"].as<String>();
                if (o.containsKey("数九")) haData.shujiu = o["数九"].as<String>();
            } else if (v.is<const char*>()) {
                String t = v.as<String>();
                extractValueFromMultiline(t, "年", haData.lunar_year);
                extractValueFromMultiline(t, "日期", haData.lunar_date);
                extractValueFromMultiline(t, "数九", haData.shujiu);
            }
        }

        if (haData.lunar_date.length() == 0 || haData.lunar_year.length() == 0) {
            for (JsonPair kv : attrs) {
                String k = kv.key().c_str();
                if (k.indexOf("农历") >= 0 && k.indexOf("日期") >= 0) {
                    JsonVariant v = kv.value();
                    if (v.is<JsonObject>()) {
                        JsonObject o = v.as<JsonObject>();
                        if (haData.lunar_year.length() == 0 && o.containsKey("年")) haData.lunar_year = o["年"].as<String>();
                        if (haData.lunar_date.length() == 0 && o.containsKey("日期")) haData.lunar_date = o["日期"].as<String>();
                        if (haData.shujiu.length() == 0 && o.containsKey("数九")) haData.shujiu = o["数九"].as<String>();
                    } else if (v.is<const char*>()) {
                        String t = v.as<String>();
                        if (haData.lunar_year.length() == 0) extractValueFromMultiline(t, "年", haData.lunar_year);
                        if (haData.lunar_date.length() == 0) extractValueFromMultiline(t, "日期", haData.lunar_date);
                        if (haData.shujiu.length() == 0) extractValueFromMultiline(t, "数九", haData.shujiu);
                    }
                    break;
                }
            }
        }

        if (haData.lunar_year.length() == 0 && attrs.containsKey("年")) haData.lunar_year = attrs["年"].as<String>();
        if (haData.lunar_date.length() == 0 && attrs.containsKey("日期")) haData.lunar_date = attrs["日期"].as<String>();
        if (haData.shujiu.length() == 0 && attrs.containsKey("数九")) haData.shujiu = attrs["数九"].as<String>();

        if (haData.lunar_date.length() == 0 && attrs.containsKey("lunar_date")) haData.lunar_date = attrs["lunar_date"].as<String>();
        if (haData.lunar_year.length() == 0 && attrs.containsKey("lunar_year")) haData.lunar_year = attrs["lunar_year"].as<String>();

        struct EventItem {
            String name;
            int days;
            bool isBirthday;
            String daysStr;
        };
        std::vector<EventItem> candidates;
        int birthdayCount = 0;
        
        // Process Birthdays
        if (attrs.containsKey("生日") && attrs["生日"].is<JsonArray>()) {
            JsonArray birthdays = attrs["生日"].as<JsonArray>();
            for (JsonObject b : birthdays) {
                int days = 999;
                if (b.containsKey("阳历天数")) days = b["阳历天数"].as<int>();
                else if (b.containsKey("阳历天数说明")) { int t; if (extractBirthdayDays(b["阳历天数说明"].as<String>(), &t)) days = t; }
                
                if (days <= 30) {
                    EventItem item;
                    item.name = b["名称"].as<String>();
                    item.days = days;
                    item.isBirthday = true;
                    if (b.containsKey("阳历天数说明")) item.daysStr = b["阳历天数说明"].as<String>();
                    else item.daysStr = String(days);
                    candidates.push_back(item);
                    birthdayCount++;
                }
            }
        }

        if (birthdayCount == 0 && attrs.containsKey("最近的生日")) {
            JsonVariant vbirth = attrs["最近的生日"];
            if (vbirth.is<JsonArray>()) {
                JsonArray births = vbirth.as<JsonArray>();
                for (JsonVariant bv : births) {
                    if (bv.is<JsonObject>()) {
                        JsonObject b = bv.as<JsonObject>();
                        int days = 999;
                        if (b.containsKey("阳历天数")) days = b["阳历天数"].as<int>();
                        else if (b.containsKey("阳历天数说明")) { int t; if (extractBirthdayDays(b["阳历天数说明"].as<String>(), &t)) days = t; }
                        if (days <= 30) {
                            EventItem item;
                            item.name = b.containsKey("名称") ? b["名称"].as<String>() : "";
                            item.days = days;
                            item.isBirthday = true;
                            if (b.containsKey("阳历天数说明")) item.daysStr = b["阳历天数说明"].as<String>();
                            else item.daysStr = String(days);
                            candidates.push_back(item);
                            birthdayCount++;
                        }
                    } else if (bv.is<const char*>() || bv.is<String>()) {
                        String seg = bv.as<String>();
                        seg.replace("　", " ");
                        seg = strTrim(seg);
                        int dval;
                        if (extractBirthdayDays(seg, &dval)) {
                            String name = extractNameByDigitsOrToday(seg);
                            if (name.length() > 0 && dval <= 30) {
                                EventItem item;
                                item.name = name;
                                item.days = dval;
                                item.isBirthday = true;
                                item.daysStr = String(dval);
                                candidates.push_back(item);
                                birthdayCount++;
                            }
                        }
                    }
                }
            } else if (vbirth.is<const char*>() || vbirth.is<String>()) {
                String t = vbirth.as<String>();
                t.replace("　", " ");
                int colon = t.indexOf(':');
                if (colon < 0) colon = t.indexOf('：');
                if (colon >= 0) t = t.substring(colon + 1);
                t.replace("，", ",");
                t.replace("、", ",");
                int start = 0;
                while (start < (int)t.length()) {
                    int comma = t.indexOf(',', start);
                    if (comma < 0) comma = (int)t.length();
                    String seg = strTrim(t.substring(start, comma));
                    if (seg.length() > 0) {
                        int dval;
                        if (extractBirthdayDays(seg, &dval)) {
                            String name = extractNameByDigitsOrToday(seg);
                            if (name.length() > 0 && dval <= 30) {
                                EventItem item;
                                item.name = name;
                                item.days = dval;
                                item.isBirthday = true;
                                item.daysStr = String(dval);
                                candidates.push_back(item);
                                birthdayCount++;
                            }
                        }
                    }
                    start = comma + 1;
                }
            }
        }
        
        // Process Festivals
        if (attrs.containsKey("最近的节日")) {
            JsonVariant vfest = attrs["最近的节日"];
            if (vfest.is<JsonArray>()) {
                JsonArray festivals = vfest.as<JsonArray>();
                for (JsonVariant fv : festivals) {
                    if (fv.is<JsonObject>()) {
                        JsonObject f = fv.as<JsonObject>();
                        int days = 999;
                        if (f.containsKey("阳历天数")) days = f["阳历天数"].as<int>();
                        else if (f.containsKey("距离天数")) days = f["距离天数"].as<int>();
                        else if (f.containsKey("阳历天数说明")) { int t; if (extractFestivalDays(f["阳历天数说明"].as<String>(), &t)) days = t; }
                        else if (f.containsKey("距离天数说明")) { int t; if (extractFestivalDays(f["距离天数说明"].as<String>(), &t)) days = t; }
                        if (days <= 30) {
                            EventItem item;
                            item.name = f.containsKey("名称") ? f["名称"].as<String>() : "";
                            item.days = days;
                            item.isBirthday = false;
                            if (f.containsKey("阳历天数说明")) item.daysStr = f["阳历天数说明"].as<String>();
                            else item.daysStr = String(days);
                            candidates.push_back(item);
                        }
                    } else if (fv.is<const char*>() || fv.is<String>()) {
                        String seg = fv.as<String>();
                        seg.replace("　", " ");
                        seg = strTrim(seg);
                        int dval;
                        if (extractFestivalDays(seg, &dval)) {
                            String name = extractNameByDigitsOrToday(seg);
                            if (name.length() > 0 && dval <= 30) {
                                EventItem item;
                                item.name = name;
                                item.days = dval;
                                item.isBirthday = false;
                                item.daysStr = String(dval);
                                candidates.push_back(item);
                            }
                        }
                    }
                }
            } else if (vfest.is<const char*>() || vfest.is<String>()) {
                String t = vfest.as<String>();
                t.replace("　", " ");
                int colon = t.indexOf(':');
                if (colon < 0) colon = t.indexOf('：');
                if (colon >= 0) t = t.substring(colon + 1);
                t.replace("，", ",");
                t.replace("、", ",");
                int start = 0;
                while (start < (int)t.length()) {
                    int comma = t.indexOf(',', start);
                    if (comma < 0) comma = (int)t.length();
                    String seg = strTrim(t.substring(start, comma));
                    if (seg.length() > 0) {
                        int dval;
                        if (extractFestivalDays(seg, &dval)) {
                            String name = extractNameByDigitsOrToday(seg);
                            if (name.length() > 0 && dval <= 30) {
                                EventItem item;
                                item.name = name;
                                item.days = dval;
                                item.isBirthday = false;
                                item.daysStr = String(dval);
                                candidates.push_back(item);
                            }
                        }
                    }
                    start = comma + 1;
                }
            }
        } else {
            for (JsonPair kv : attrs) {
                String k = kv.key().c_str();
                if (k.indexOf("节日") >= 0 && k.indexOf("最近") >= 0) {
                    JsonVariant v = kv.value();
                    if (v.is<JsonArray>()) {
                        JsonArray festivals = v.as<JsonArray>();
                        for (JsonObject f : festivals) {
                            int days = 999;
                            if (f.containsKey("阳历天数")) days = f["阳历天数"].as<int>();
                            else if (f.containsKey("距离天数")) days = f["距离天数"].as<int>();
                            else if (f.containsKey("阳历天数说明")) { int t; if (extractFestivalDays(f["阳历天数说明"].as<String>(), &t)) days = t; }
                            else if (f.containsKey("距离天数说明")) { int t; if (extractFestivalDays(f["距离天数说明"].as<String>(), &t)) days = t; }
                            if (days <= 30) {
                                EventItem item;
                                item.name = f.containsKey("名称") ? f["名称"].as<String>() : "";
                                item.days = days;
                                item.isBirthday = false;
                                if (f.containsKey("阳历天数说明")) item.daysStr = f["阳历天数说明"].as<String>();
                                else item.daysStr = String(days);
                                candidates.push_back(item);
                            }
                        }
                    } else if (v.is<const char*>() || v.is<String>()) {
                        String t = v.as<String>();
                        t.replace("　", " ");
                        int colon = t.indexOf(':');
                        if (colon < 0) colon = t.indexOf('：');
                        if (colon >= 0) t = t.substring(colon + 1);
                        t.replace("，", ",");
                        t.replace("、", ",");
                        int start = 0;
                        while (start < (int)t.length()) {
                            int comma = t.indexOf(',', start);
                            if (comma < 0) comma = (int)t.length();
                            String seg = strTrim(t.substring(start, comma));
                            if (seg.length() > 0) {
                                int dval;
                                if (extractFestivalDays(seg, &dval)) {
                                    String name = extractNameByDigitsOrToday(seg);
                                    if (name.length() > 0 && dval <= 30) {
                                        EventItem item;
                                        item.name = name;
                                        item.days = dval;
                                        item.isBirthday = false;
                                        item.daysStr = String(dval);
                                        candidates.push_back(item);
                                    }
                                }
                            }
                            start = comma + 1;
                        }
                    }
                    break;
                }
            }
        }

        // 额外兼容：任何属性字符串中包含“最近的节日:”的情况
        for (JsonPair kv : attrs) {
            JsonVariant v = kv.value();
            if (v.is<const char*>() || v.is<String>()) {
                String t = v.as<String>();
                int pos = t.indexOf("最近的节日");
                if (pos >= 0) {
                    int colon = t.indexOf(':', pos);
                    String s = (colon >= 0) ? t.substring(colon + 1) : t.substring(pos + String("最近的节日").length());
                    s.replace("　", " ");
                    s.replace("，", ",");
                    s.replace("、", ",");
                    int start = 0;
                    while (start < (int)s.length()) {
                        int comma = s.indexOf(',', start);
                        if (comma < 0) comma = (int)s.length();
                        String seg = strTrim(s.substring(start, comma));
                        if (seg.length() > 0) {
                            int dval;
                            if (extractFestivalDays(seg, &dval)) {
                                String name = extractNameByDigitsOrToday(seg);
                                if (name.length() > 0 && dval <= 30) {
                                    EventItem item;
                                    item.name = name;
                                    item.days = dval;
                                    item.isBirthday = false;
                                    item.daysStr = String(dval);
                                    candidates.push_back(item);
                                }
                            }
                        }
                        start = comma + 1;
                    }
                    // 找到一次即可
                    break;
                }
            }
        }
        
        // Sort by days (Bubble sort for simplicity)
        for (size_t i = 0; i < candidates.size(); i++) {
            for (size_t j = i + 1; j < candidates.size(); j++) {
                if (candidates[j].days < candidates[i].days) {
                    EventItem temp = candidates[i];
                    candidates[i] = candidates[j];
                    candidates[j] = temp;
                }
            }
        }
        
        // Select up to 2 items, prioritizing birthdays
        std::vector<EventItem> finalItems;
        std::vector<EventItem> bList, fList;
        for (const auto& item : candidates) {
            if (item.isBirthday) bList.push_back(item);
            else fList.push_back(item);
        }
        
        // Take up to 2 birthdays
        for (const auto& item : bList) {
            if (finalItems.size() < 2) {
                finalItems.push_back(item);
            }
        }
        
        // Fill remaining with festivals
        for (const auto& item : fList) {
            if (finalItems.size() < 2) {
                finalItems.push_back(item);
            }
        }
        
        // Sort finalItems by days for display
        for (size_t i = 0; i < finalItems.size(); i++) {
            for (size_t j = i + 1; j < finalItems.size(); j++) {
                if (finalItems[j].days < finalItems[i].days) {
                    EventItem temp = finalItems[i];
                    finalItems[i] = finalItems[j];
                    finalItems[j] = temp;
                }
            }
        }
        
        printf("HA Events: candidates=%d final=%d\r\n", (int)candidates.size(), (int)finalItems.size());
        for (const auto& item : finalItems) {
            printf(" - %s %s%s天 %s\r\n",
                item.name.c_str(),
                item.isBirthday ? "距离" : "",
                item.daysStr.c_str(),
                item.isBirthday ? "(生日)" : "(节日)");
        }
        
        String summary = "";
        for (const auto& item : finalItems) {
            if (item.days == 0) {
                summary += item.name + " 今天  ";
            } else {
                summary += item.name + " 距离" + item.daysStr + "天  ";
            }
        }
        haData.birthday_summary = summary;
        
        printf("HA Data: Year=%s Date=%s BD=%s\r\n", haData.lunar_year.c_str(), haData.lunar_date.c_str(), haData.birthday_summary.c_str());
        http.end();
        return true;
    } else {
        printf("HA HTTP Error: %d\r\n", httpCode);
        http.end();
        return false;
    }
}

// 获取天气预报
bool fetchWeatherNow() {
    if (CFG.qweather_token.length() == 0) return false;

    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;

    // 获取实时天气
    String urlNow = "https://" + CFG.qweather_host + "/v7/weather/now?location=" + CFG.qweather_location + "&key=" + CFG.qweather_token + "&lang=" + CFG.qweather_lang + "&unit=" + CFG.qweather_unit;
    http.begin(client, urlNow);
    int codeNow = http.GET();
    if (codeNow == 200) {
        String payload;
        if (httpGetBodyToString(http, payload)) {
            JsonDocument doc;
            if (deserializeJson(doc, payload) == DeserializationError::Ok) {
                JsonObject now = doc["now"];
                currentKw.temp = now["temp"].as<String>();
                currentKw.icon = now["icon"].as<String>();
                currentKw.text = now["text"].as<String>();
                currentKw.windDir = now["windDir"].as<String>();
                currentKw.windScale = now["windScale"].as<String>();
                currentKw.windSpeed = now["windSpeed"].as<String>();
                currentKw.humidity = now["humidity"].as<String>();
                currentKw.pressure = now["pressure"].as<String>();
                currentKw.feelsLike = now["feelsLike"].as<String>();
            }
        }
    } else {
        printf("QWeather now HTTP %d\r\n", codeNow);
    }
    http.end();
    return true;
}

bool fetchWeatherForecast() {
    if (CFG.qweather_token.length() == 0) return false;
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    // 获取预报
    String urlDaily = "https://" + CFG.qweather_host + "/v7/weather/" + CFG.qweather_forecast_days + "?location=" + CFG.qweather_location + "&key=" + CFG.qweather_token + "&lang=" + CFG.qweather_lang + "&unit=" + CFG.qweather_unit;
    http.begin(client, urlDaily);
    int codeDaily = http.GET();
    if (codeDaily == 200) {
        String payload;
        if (httpGetBodyToString(http, payload)) {
            JsonDocument doc;
            if (deserializeJson(doc, payload) == DeserializationError::Ok) {
                JsonArray daily = doc["daily"];
                forecasts.clear();
                for (JsonObject d : daily) {
                    DailyForecast f;
                    f.date = d["fxDate"].as<String>();
                    f.tempMax = d["tempMax"].as<String>();
                    f.tempMin = d["tempMin"].as<String>();
                    f.iconDay = d["iconDay"].as<String>();
                    f.textDay = d["textDay"].as<String>();
                    f.precip = d["precip"].as<String>();
                    forecasts.push_back(f);
                }
            }
        }
    } else {
        printf("QWeather daily HTTP %d\r\n", codeDaily);
    }
    http.end();
    return true;
}

static int guessSquareIconSize(size_t bytes, int fallback) {
    const int sizes[] = {24, 32, 40, 48, 56, 64, 96};
    for (int s : sizes) {
        size_t wbyte = (size_t)((s + 7) / 8);
        if (wbyte * (size_t)s == bytes) return s;
    }
    return fallback;
}

static void drawMonoBitmapToPaint(const uint8_t* buf, int x, int y, int width, int height) {
    int stride = (width + 7) / 8;
    for (int yy = 0; yy < height; yy++) {
        for (int xx = 0; xx < width; xx++) {
            uint8_t b = buf[(size_t)yy * stride + xx / 8];
            bool black = ((b & (0x80 >> (xx % 8))) == 0);
            Paint_SetPixel(x + xx, y + yy, black ? BLACK : WHITE);
        }
    }
}

static bool computeDirtyRect(const UBYTE* prev, const UBYTE* curr, int widthBytes, int height,
                             int* outX0, int* outY0, int* outX1, int* outY1) {
    int minXByte = widthBytes;
    int minY = height;
    int maxXByte = -1;
    int maxY = -1;
    for (int y = 0; y < height; y++) {
        const int row = y * widthBytes;
        for (int xb = 0; xb < widthBytes; xb++) {
            if (prev[row + xb] != curr[row + xb]) {
                if (xb < minXByte) minXByte = xb;
                if (xb > maxXByte) maxXByte = xb;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
    }
    if (maxXByte < 0 || maxY < 0) {
        return false;
    }
    *outX0 = minXByte * 8;
    *outY0 = minY;
    *outX1 = (maxXByte + 1) * 8;
    if (*outX1 > EPD_4IN2_V2_WIDTH) *outX1 = EPD_4IN2_V2_WIDTH;
    *outY1 = maxY + 1;
    return true;
}

static UBYTE* buildPartialRegionBuffer(const UBYTE* fullImage, int x0, int y0, int x1, int y1, int* outBytes) {
    int widthBytes = (EPD_4IN2_V2_WIDTH + 7) / 8;
    int x0Byte = x0 / 8;
    int x1Byte = (x1 + 7) / 8;
    int regionBytesPerRow = x1Byte - x0Byte;
    int regionHeight = y1 - y0;
    int totalBytes = regionBytesPerRow * regionHeight;
    if (regionBytesPerRow <= 0 || regionHeight <= 0 || totalBytes <= 0) return NULL;
    UBYTE* region = (UBYTE*)malloc((size_t)totalBytes);
    if (!region) return NULL;
    for (int y = 0; y < regionHeight; y++) {
        memcpy(region + y * regionBytesPerRow,
               fullImage + (y0 + y) * widthBytes + x0Byte,
               (size_t)regionBytesPerRow);
    }
    *outBytes = totalBytes;
    return region;
}

bool drawIconFromFS(const String& code, int x, int y, int preferredSize) {
    if (!LittleFS.begin(true)) return false;
    String base = (preferredSize <= 24) ? "/icons_bin24/" : "/icons_bin/";
    String path = base + code + ".bin";
    File f = LittleFS.open(path, "r");
    if (!f && preferredSize <= 24) {
        path = "/icons_bin/" + code + ".bin";
        f = LittleFS.open(path, "r");
    }
    if (!f) {
        String fallback = code;
        if (code == "101") {
            fallback = "100";
        } else if (code == "151") {
            fallback = "153";
        } else if (code == "152") {
            fallback = "150";
        } else if (code == "153") {
            fallback = "103";
        } else if (code == "154") {
            fallback = "104";
        }
        if (fallback != code) {
            path = base + fallback + ".bin";
            f = LittleFS.open(path, "r");
            if (!f && preferredSize <= 24) {
                path = "/icons_bin/" + fallback + ".bin";
                f = LittleFS.open(path, "r");
            }
        }
    }
    if (!f) return false;

    size_t fileSize = f.size();
    int iconSize = guessSquareIconSize(fileSize, preferredSize);
    size_t need = (size_t)((iconSize + 7) / 8) * (size_t)iconSize;
    if (need != fileSize) {
        f.close();
        return false;
    }
    uint8_t* buf = (uint8_t*)malloc(need);
    if (!buf) { f.close(); return false; }
    size_t readn = f.read(buf, need);
    f.close();
    if (readn != need) { free(buf); return false; }
    drawMonoBitmapToPaint(buf, x, y, iconSize, iconSize);
    free(buf);
    return true;
}

// 绘制图表 (简单折线图)
void drawChart(int x, int y, int w, int h, const std::vector<float>& values, const char* label) {
    Paint_DrawRectangle(x, y, x + w, y + h, WHITE, DOT_PIXEL_1X1, DRAW_FILL_FULL);
    Paint_DrawRectangle(x, y, x + w, y + h, BLACK, DOT_PIXEL_1X1, DRAW_FILL_EMPTY);
    
    if (values.size() < 2) return;

    float minV = 1000, maxV = -1000;
    for (float v : values) {
        if (v < minV) minV = v;
        if (v > maxV) maxV = v;
    }
    // 留余量
    float range = maxV - minV;
    if (range == 0) range = 1;
    
    // 绘制曲线
    int prevX = 0, prevY = 0;
    float stepX = (float)w / (values.size() - 1);
    
    for (size_t i = 0; i < values.size(); i++) {
        int px = x + (int)(i * stepX);
        // y 轴翻转，数值越大越靠上
        int py = y + h - (int)((values[i] - minV) / range * (h - 10)) - 5; 
        
        if (i > 0) {
            Paint_DrawLine(prevX, prevY, px, py, BLACK, DOT_PIXEL_1X1, LINE_STYLE_SOLID);
        }
        prevX = px;
        prevY = py;
        
        // 绘制点
        Paint_DrawPoint(px, py, BLACK, DOT_PIXEL_2X2, DOT_STYLE_DFT);
    }
    
    // 标签
    Paint_DrawString_CN(x + 2, y + 2, label, &FontCN16, BLACK, WHITE);
}

void updateDisplay(float indoor_temp, int indoor_humi) {
    if (BlackImage == NULL) return;
    Paint_SelectImage(BlackImage);
    Paint_Clear(WHITE);

    // 1. 左上角：日期区域 (黑底白字) -> 参数 (Fg=WHITE, Bg=BLACK)
    // 区域: 0,0 - 160,100
    Paint_DrawRectangle(0, 0, 160, 100, BLACK, DOT_PIXEL_1X1, DRAW_FILL_FULL);
    
    struct tm timeinfo;
    bool hasTime = getLocalTime(&timeinfo);
    
    char buf[64];
    if (hasTime) {
        const char* weekDays[] = {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"};

        // 三行布局：
        // 1) x月x日（公历） - FontCN24
        snprintf(buf, sizeof(buf), "%d月%d日", timeinfo.tm_mon + 1, timeinfo.tm_mday);
        Paint_DrawString_CN(10, 6, buf, &FontCN24, WHITE, BLACK);

        // 2) 农历xxx年 - 下移至 Y=40
        String lunarYearLine = "农历";
        if (haData.lunar_year.length() > 0) lunarYearLine += haData.lunar_year;
        Paint_DrawString_CN(10, 40, lunarYearLine.c_str(), &FontCN16, WHITE, BLACK);

        // 3) x月x日（农历） 星期x - 下移至 Y=66
        String lunarDateLine = haData.lunar_date;
        if (lunarDateLine.length() == 0) lunarDateLine = " ";
        lunarDateLine += " ";
        lunarDateLine += weekDays[timeinfo.tm_wday];
        Paint_DrawString_CN(10, 66, lunarDateLine.c_str(), &FontCN16, WHITE, BLACK);
    }

    // 2. 右上角：时间与天气区域背景填充为白色
    Paint_DrawRectangle(160, 0, 400, 100, WHITE, DOT_PIXEL_1X1, DRAW_FILL_FULL);

    if (hasTime) {
        sprintf(buf, "%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
        Paint_DrawRectangle(160, 0, 260, 40, WHITE, DOT_PIXEL_1X1, DRAW_FILL_FULL);
        Paint_DrawString_CN(170, 12, buf, &FontCN24_Num, BLACK, WHITE);
    }
    
    // 天气图标（强制使用代码 150）
    if (currentKw.icon.length() > 0) {
        drawIconFromFS(currentKw.icon, 260, 4, 48);
    }
    
    // 天气文字
    Paint_DrawString_CN(330, 14, currentKw.text.c_str(), &FontCN32, BLACK, WHITE);
    
    int detailY = 60;
    String windLine = currentKw.windDir + " " + currentKw.windScale + "级 " + currentKw.windSpeed + "km/h";
    Paint_DrawString_CN(170, detailY, windLine.c_str(), &FontCN16, BLACK, WHITE);

    String tempLine = "温度 " + currentKw.temp + "℃ 体感 " + currentKw.feelsLike + "℃";
    Paint_DrawString_CN(170, detailY + 18, tempLine.c_str(), &FontCN16, BLACK, WHITE);

    // 3. 中间区域：室内与预报
    // 分割线
    Paint_DrawLine(0, 100, 400, 100, BLACK, DOT_PIXEL_1X1, LINE_STYLE_SOLID);
    
    float tempAbs = fabs(indoor_temp);
    int tempAbs10 = (int)(tempAbs * 10.0f + 0.5f);
    int tempInt = tempAbs10 / 10;
    int tempDec = tempAbs10 % 10;
    bool tempNeg = (indoor_temp < 0.0f && tempAbs10 > 0);
    char bufInt[16];
    char bufDecDigit[4];
    snprintf(bufInt, sizeof(bufInt), "%d", tempInt);
    snprintf(bufDecDigit, sizeof(bufDecDigit), "%d", tempDec);
    Paint_DrawString_CN(10, 110, "温度", &FontCN16, BLACK, WHITE);
    int xTemp = 10;
    if (tempNeg) {
        Paint_DrawString_CN(xTemp, 132, "-", &FontCN24_Num, BLACK, WHITE);
        xTemp += 16;
    }
    Paint_DrawString_CN(xTemp, 132, bufInt, &FontCN24_Num, BLACK, WHITE);
    int intLen = strlen(bufInt);
    int xAfterInt = xTemp + 16 * intLen;
    Paint_DrawString_CN(xAfterInt, 136, ".", &FontCN16, BLACK, WHITE);
    int xDec = xAfterInt + 16;
    Paint_DrawString_CN(xDec, 132, bufDecDigit, &FontCN24_Num, BLACK, WHITE);
    int xUnit = xDec + 16 + 4;
    Paint_DrawString_CN(xUnit, 136, "℃", &FontCN16, BLACK, WHITE);
    snprintf(buf, sizeof(buf), "%d", indoor_humi);
    Paint_DrawString_CN(10, 170, "湿度", &FontCN16, BLACK, WHITE);
    Paint_DrawString_CN(10, 192, buf, &FontCN24_Num, BLACK, WHITE);
    Paint_DrawString_CN(10 + 16 * 3 + 4, 196, "%", &FontCN16, BLACK, WHITE);
    
    Paint_DrawRectangle(160, 100, 400, 270, WHITE, DOT_PIXEL_1X1, DRAW_FILL_FULL);
    Paint_DrawLine(160, 100, 160, 270, BLACK, DOT_PIXEL_1X1, LINE_STYLE_SOLID);
    Paint_DrawLine(0, 100, 400, 100, BLACK, DOT_PIXEL_1X1, LINE_STYLE_SOLID);
    
    String iconCode;
    bool night = false;
    if (hasTime) {
        if (timeinfo.tm_hour >= 23 || timeinfo.tm_hour < 6 || (timeinfo.tm_hour == 6 && timeinfo.tm_min < 30)) {
            night = true;
        }
    }
    bool precip = false;
    if (currentKw.text.length() > 0) {
        String tt = currentKw.text;
        if (tt.indexOf("雨") >= 0 || tt.indexOf("雪") >= 0 || tt.indexOf("雹") >= 0) {
            precip = true;
        }
    }
    if (night) {
        iconCode = (toggleIcon == 1 ? String("z1") : String("z2"));
    } else {
        if (precip) {
            iconCode = "y1";
        } else {
            iconCode = (toggleIcon == 1 ? String("1") : String("2"));
        }
    }
    int iconX = 168 + 64;
    int iconY = 185;
    bool iconOk = drawIconFromFS(iconCode, iconX, iconY, 96);
    printf("Icon %s draw %s at (%d,%d)\r\n", iconCode.c_str(), iconOk ? "OK" : "FAIL", iconX, iconY);
    int fy = 110;
    int fx = 170;
    // 表头
    // Paint_DrawString_CN(fx, fy, "今日 明日 后天", &FontNewCN, WHITE, BLACK);
    
    // 列表显示
    for (size_t i = 0; i < forecasts.size() && i < 3; i++) {
        const auto& f = forecasts[i];
        // 日期
        String dateStr = f.date.substring(5); // MM-DD
        Paint_DrawString_CN(fx + i*75, fy, dateStr.c_str(), &FontCN12, BLACK, WHITE);
        
        // 图标
        drawIconFromFS(f.iconDay, fx + i*75 + 20, fy + 18, 24);
        
        // 温度
        String tempRange = f.tempMin + "~" + f.tempMax + "℃";
        Paint_DrawString_CN(fx + i*75, fy + 60, tempRange.c_str(), &FontCN12, BLACK, WHITE);
        
        // 文字
        Paint_DrawString_CN(fx + i*75, fy + 80, f.textDay.c_str(), &FontCN16, BLACK, WHITE);
    }


    // 4. 底部：WiFi 状态与生日信息 (0,270 - 400,300)
    Paint_DrawLine(0, 270, 400, 270, BLACK, DOT_PIXEL_1X1, LINE_STYLE_SOLID);
    
    String wifiLine = "WiFi ";
    if (WiFi.status() == WL_CONNECTED) {
        wifiLine += "OK";
    } else {
        wifiLine += "fail";
    }
    Paint_DrawString_CN(5, 235, wifiLine.c_str(), &FontCN16, BLACK, WHITE);
    
    String mqttLine = "MQTT ";
    if (CFG.mqtt_host.length() > 0 && mqttClient.connected()) {
        mqttLine += "OK";
    } else {
        mqttLine += "fail";
    }
    Paint_DrawString_CN(5, 252, mqttLine.c_str(), &FontCN16, BLACK, WHITE);
    
    if (haData.birthday_summary.length() > 0) {
        // 整行静态显示（超出屏幕部分自动裁切）
        Paint_DrawString_CN(5, 275, haData.birthday_summary.c_str(), &FontCN16, BLACK, WHITE);
    } else {
        Paint_DrawString_CN(5, 275, "无生日信息", &FontCN16, BLACK, WHITE);
    }

}

static void refreshEpdFrame(float indoor_temp, int indoor_humi, bool forceFullRefresh) {
    unsigned long t0 = millis();
    updateDisplay(indoor_temp, indoor_humi);
    unsigned long tDraw = millis();
    int widthBytes = (EPD_4IN2_V2_WIDTH + 7) / 8;
    bool doFullRefresh = forceFullRefresh || !PrevBlackImage;

    bool hasDirtyRect = PrevBlackImage && (memcmp(PrevBlackImage, BlackImage, (size_t)widthBytes * EPD_4IN2_V2_HEIGHT) != 0);
    if (!doFullRefresh && !hasDirtyRect) {
        printf("EPD skip: frame unchanged\r\n");
        lastEpdRefreshMs = millis();
        return;
    }

    unsigned long tInit = millis();
    unsigned long tDisplay = tInit;
    if (doFullRefresh) {
        printf("FAST begin\r\n");
        SSD1680_Native_InitBWFast();
        tInit = millis();
        SSD1680_Native_DisplayBWFast(BlackImage);
        tDisplay = millis();
        printf("FAST end draw=%lu init=%lu display=%lu total=%lu\r\n",
               tDraw - t0, tInit - tDraw, tDisplay - tInit, tDisplay - t0);
    } else {
        printf("SOFT begin\r\n");
        SSD1680_Native_DisplayBWSoft(BlackImage);
        tDisplay = millis();
        printf("SOFT end draw=%lu display=%lu total=%lu\r\n",
               tDraw - t0, tDisplay - tInit, tDisplay - t0);
    }

    memcpy(PrevBlackImage, BlackImage, (size_t)widthBytes * EPD_4IN2_V2_HEIGHT);
    lastEpdRefreshMs = millis();
}

void setup() {
    printf("EPD Start, panel=SSD1680 native BW fast test\r\n");
    delay(1000);
    DEV_Module_Init();

    printf("e-Paper SSD1680 native init...\r\n");
    SSD1680_Native_InitBWFast();
    DEV_Delay_ms(500);
    epdPanelInitialized = true;

    UWORD Imagesize = ((EPD_4IN2_V2_WIDTH % 8 == 0)? (EPD_4IN2_V2_WIDTH / 8 ): (EPD_4IN2_V2_WIDTH / 8 + 1)) * EPD_4IN2_V2_HEIGHT;
    BlackImage = (UBYTE *)malloc(Imagesize);
    PrevBlackImage = (UBYTE *)malloc(Imagesize);
    if (BlackImage == NULL) {
        printf("Failed to apply for black memory...\r\n");
        while (1) {
            delay(1000);
        }
    }
    if (PrevBlackImage == NULL) {
        printf("Failed to apply for prev black memory...\r\n");
        while (1) {
            delay(1000);
        }
    }
    memset(PrevBlackImage, 0xFF, Imagesize);
    printf("Paint_NewImage BW\r\n");
    Paint_NewImage(BlackImage, EPD_4IN2_V2_WIDTH, EPD_4IN2_V2_HEIGHT, 0, WHITE);
    Paint_SetMirroring(MIRROR_HORIZONTAL);
    Paint_SetScale(2);

    loadConfig();
    mqttClient.setServer(CFG.mqtt_host.c_str(), CFG.mqtt_port);
    connectWiFi();
    
    if (WiFi.status() == WL_CONNECTED) {
        configTime(8 * 3600, 0, "ntp.aliyun.com");
        mqttEnsureConnected(true);
        setupOTA();
        mqttPublishButtonEvent("none", true);
        printf("Button boot reset: none\r\n");
    }
    
    Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    btnQueue = xQueueCreate(64, sizeof(BtnEdge));
    attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), onButtonChange, CHANGE);
    xTaskCreatePinnedToCore(ButtonTask, "ButtonTask", 4096, NULL, 3, NULL, 0);
    
    // Initial Fetch
    fetchHAData();
    fetchWeatherNow();
    fetchWeatherForecast();
    
    float t; int h;
    readSensor(&t, &h);
    refreshEpdFrame(t, h, true);
    mqttEnsureConnected(true);
}

void loop() {
    unsigned long now = millis();
    bool wifiConnected = (WiFi.status() == WL_CONNECTED);
    if (wifiConnected && lastWifiStatus != WL_CONNECTED) {
        configTime(8 * 3600, 0, "ntp.aliyun.com");
        setupOTA();
        mqttEnsureConnected(true);
    }
    lastWifiStatus = wifiConnected ? WL_CONNECTED : WL_DISCONNECTED;
    if (otaInited) {
        ArduinoOTA.handle();
    }
    mqttEnsureConnected();
    mqttClient.loop();
    if (btnEventResetPending && millis() >= btnEventResetAtMs) {
        btnEventResetPending = false;
    }
    
    float t; int h;
    if (readSensor(&t, &h)) {
        if (lastSensorSampleMs > 0 && lastSensorTemp > -100.0f) {
            unsigned long dt = now - lastSensorSampleMs;
            indoorTempWeightedSumMs += (double)dt * lastSensorTemp;
            indoorHumiWeightedSumMs += (double)dt * (double)lastSensorHumi;
            indoorWeightTotalMs += (double)dt;
        }
        lastSensorSampleMs = now;
        lastSensorTemp = t;
        lastSensorHumi = h;
        realtime_indoor_temp = t;
        realtime_indoor_humi = h;
    }
    
    if (now - lastMqttPublishMs >= 30000) {
        float avgT = realtime_indoor_temp;
        int avgH = realtime_indoor_humi;
        if (indoorWeightTotalMs > 0.0) {
            avgT = (float)(indoorTempWeightedSumMs / indoorWeightTotalMs);
            avgH = (int)((indoorHumiWeightedSumMs / indoorWeightTotalMs) + 0.5);
        }
        mqttPublishKV("temperature_in", String(avgT, 2));
        mqttPublishKV("humidity_in", String(avgH));
        if (currentKw.temp.length() > 0) {
            mqttPublishKV("temperature_out", currentKw.temp);
        }
        if (currentKw.humidity.length() > 0) {
            mqttPublishKV("humidity_out", currentKw.humidity);
        }
        mqttPublishKV("wifi_rssi", String(WiFi.RSSI()));
        indoorTempWeightedSumMs = 0.0;
        indoorHumiWeightedSumMs = 0.0;
        indoorWeightTotalMs = 0.0;
        lastMqttPublishMs = now;
    }
    
    checkWiFiReconnect();

    unsigned long nowInterval = (unsigned long)CFG.weather_now_refresh_min * 60000UL;
    unsigned long forecastInterval = (unsigned long)CFG.weather_forecast_refresh_h * 3600000UL;
    bool wifiOk = (WiFi.status() == WL_CONNECTED);
    if (wifiOk && (lastNowFetchMs == 0 || now - lastNowFetchMs >= nowInterval)) {
        fetchWeatherNow();
        lastNowFetchMs = now;
    }
    if (wifiOk && (lastForecastFetchMs == 0 || now - lastForecastFetchMs >= forecastInterval)) {
        fetchWeatherForecast();
        fetchHAData();
        lastForecastFetchMs = now;
    }

    bool needDisplayUpdate = false;
    struct tm timeinfo;
    bool hasTime = getLocalTime(&timeinfo);
    if (hasTime) {
        int curMin = timeinfo.tm_min;
        if (curMin != lastDisplayMinute) {
            needDisplayUpdate = true;
            lastDisplayMinute = curMin;
            lastMinuteTickMs = now;
            printf("Minute change refresh: %02d:%02d\r\n", timeinfo.tm_hour, timeinfo.tm_min);
        }
        if (timeinfo.tm_hour == 0 && timeinfo.tm_min == 0 && lastNtpSyncYday != timeinfo.tm_yday) {
            configTime(8 * 3600, 0, "ntp.aliyun.com");
            lastNtpSyncYday = timeinfo.tm_yday;
        }
        if (timeinfo.tm_hour == 0 && timeinfo.tm_min == 10 && lastHaUpdateYday != timeinfo.tm_yday) {
            fetchHAData();
            lastHaUpdateYday = timeinfo.tm_yday;
        }
    } else {
        // 取消 60s 强制刷新，避免影响按键程序
    }

    // 按键事件不再触发屏幕刷新

    if (last_indoor_temp < -900.0f) {
        last_indoor_temp = realtime_indoor_temp;
        last_indoor_humi = realtime_indoor_humi;
    }

    float dTemp = fabs(realtime_indoor_temp - last_indoor_temp);
    int dHumi = abs(realtime_indoor_humi - last_indoor_humi);
    if (dTemp >= TEMP_UPDATE_THRESHOLD || dHumi >= HUMI_UPDATE_THRESHOLD) {
        needDisplayUpdate = true;
    }

    if (needDisplayUpdate) {
        toggleIcon = (toggleIcon == 1 ? 2 : 1);
        refreshInProgress = true;
        refreshEpdFrame(realtime_indoor_temp, realtime_indoor_humi, false);
        refreshInProgress = false;
        mqttEnsureConnected(true);
        last_indoor_temp = realtime_indoor_temp;
        last_indoor_humi = realtime_indoor_humi;
    }

    delay(50);
}
