#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_system.h>
#include <esp_timer.h>

#include "camera_pins.h"
#include "secrets.h"

namespace {

constexpr char kStreamContentType[] =
    "multipart/x-mixed-replace; boundary=frame";
constexpr char kStreamBoundary[] = "\r\n--frame\r\n";
constexpr char kStreamPart[] =
    "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";
constexpr uint16_t kFrameWidth = 1024;
constexpr uint16_t kFrameHeight = 768;
constexpr uint32_t kWifiTimeoutMs = 20000;
constexpr uint32_t kLedIntervalMs = 2000;
constexpr uint32_t kButtonDebounceMs = 250;
constexpr uint8_t kRgbLedPin = 48;
constexpr uint8_t kButtonPin = 1;
constexpr uint8_t kMaxLedColors = 32;
constexpr uint8_t kMaxWebSocketClients = 4;
constexpr size_t kMaxRequestBody = 4096;
constexpr char kHostname[] = "esp32cam";
volatile uint16_t activeFrameWidth = kFrameWidth;
volatile uint16_t activeFrameHeight = kFrameHeight;
httpd_handle_t httpServer = nullptr;
SemaphoreHandle_t cameraMutex = nullptr;
SemaphoreHandle_t ledMutex = nullptr;
SemaphoreHandle_t webSocketMutex = nullptr;
int webSocketClientFds[kMaxWebSocketClients] = {-1, -1, -1, -1};
volatile bool streamClientActive = false;
volatile uint32_t streamFrameCount = 0;
volatile uint32_t streamStartedMs = 0;

struct LedColor {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

Adafruit_NeoPixel rgbLed(1, kRgbLedPin, NEO_GRB + NEO_KHZ800);
LedColor ledColors[kMaxLedColors] = {};
uint8_t ledColorCount = 0;
uint8_t ledColorIndex = 0;
uint32_t ledNextChangeMs = 0;
bool ledAnimationActive = false;
bool buttonWasPressed = false;
uint32_t lastButtonEventMs = 0;

esp_err_t sendText(httpd_req_t* request, const char* contentType,
                   const char* body);

void setCorsHeaders(httpd_req_t* request) {
    httpd_resp_set_hdr(request, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(request, "Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    httpd_resp_set_hdr(request, "Access-Control-Allow-Headers", "Content-Type");
}

void showLedColor(const LedColor& color) {
    if (ledMutex != nullptr) {
        xSemaphoreTake(ledMutex, portMAX_DELAY);
    }
    rgbLed.setPixelColor(0, rgbLed.Color(color.r, color.g, color.b));
    rgbLed.show();
    if (ledMutex != nullptr) {
        xSemaphoreGive(ledMutex);
    }
}

void resetLed() {
    if (ledMutex != nullptr) {
        xSemaphoreTake(ledMutex, portMAX_DELAY);
    }
    ledAnimationActive = false;
    ledColorCount = 0;
    ledColorIndex = 0;
    rgbLed.clear();
    rgbLed.show();
    if (ledMutex != nullptr) {
        xSemaphoreGive(ledMutex);
    }
}

void updateLedAnimation() {
    xSemaphoreTake(ledMutex, portMAX_DELAY);
    if (!ledAnimationActive || ledColorCount == 0 ||
        static_cast<int32_t>(millis() - ledNextChangeMs) < 0) {
        xSemaphoreGive(ledMutex);
        return;
    }
    ledColorIndex = (ledColorIndex + 1) % ledColorCount;
    const LedColor color = ledColors[ledColorIndex];
    ledNextChangeMs = millis() + kLedIntervalMs;
    rgbLed.setPixelColor(0, rgbLed.Color(color.r, color.g, color.b));
    rgbLed.show();
    xSemaphoreGive(ledMutex);
}

bool readRequestBody(httpd_req_t* request, String& body) {
    if (request->content_len == 0 || request->content_len > kMaxRequestBody) {
        return false;
    }

    body.reserve(request->content_len + 1);
    size_t remaining = request->content_len;
    char buffer[512];
    while (remaining > 0) {
        const size_t requested = min(remaining, sizeof(buffer));
        const int received = httpd_req_recv(request, buffer, requested);
        if (received <= 0) {
            return false;
        }
        body.concat(buffer, received);
        remaining -= received;
    }
    return true;
}

void removeWebSocketClient(int socketFd) {
    xSemaphoreTake(webSocketMutex, portMAX_DELAY);
    for (uint8_t index = 0; index < kMaxWebSocketClients; ++index) {
        if (webSocketClientFds[index] == socketFd) {
            webSocketClientFds[index] = -1;
        }
    }
    xSemaphoreGive(webSocketMutex);
}

bool addWebSocketClient(int socketFd) {
    bool added = false;
    xSemaphoreTake(webSocketMutex, portMAX_DELAY);
    for (uint8_t index = 0; index < kMaxWebSocketClients; ++index) {
        if (webSocketClientFds[index] == socketFd) {
            added = true;
            break;
        }
    }
    if (!added) {
        for (uint8_t index = 0; index < kMaxWebSocketClients; ++index) {
            if (webSocketClientFds[index] < 0) {
                webSocketClientFds[index] = socketFd;
                added = true;
                break;
            }
        }
    }
    xSemaphoreGive(webSocketMutex);
    return added;
}

esp_err_t webSocketHandler(httpd_req_t* request) {
    const int socketFd = httpd_req_to_sockfd(request);
    if (request->method == HTTP_GET) {
        if (!addWebSocketClient(socketFd)) {
            httpd_resp_set_status(request, "503 Service Unavailable");
            return httpd_resp_send(request, "Too many WebSocket clients",
                                   HTTPD_RESP_USE_STRLEN);
        }
        Serial.printf("WebSocket client connected: fd=%d\n", socketFd);
        return ESP_OK;
    }

    httpd_ws_frame_t frame = {};
    esp_err_t result = httpd_ws_recv_frame(request, &frame, 0);
    if (result != ESP_OK) {
        removeWebSocketClient(socketFd);
        return result;
    }
    if (frame.len > 0) {
        if (frame.len > 512) {
            return ESP_ERR_INVALID_SIZE;
        }
        uint8_t* payload = static_cast<uint8_t*>(malloc(frame.len));
        if (payload == nullptr) {
            return ESP_ERR_NO_MEM;
        }
        frame.payload = payload;
        result = httpd_ws_recv_frame(request, &frame, frame.len);
        free(payload);
    }
    return result;
}

esp_err_t sendJson(httpd_req_t* request, const char* status, const char* body) {
    httpd_resp_set_status(request, status);
    return sendText(request, "application/json; charset=utf-8", body);
}

camera_fb_t* captureFrame() {
    camera_fb_t* frame = nullptr;
    for (uint8_t attempt = 0; attempt < 3 && frame == nullptr; ++attempt) {
        frame = esp_camera_fb_get();
        if (frame == nullptr) {
            delay(50);
        }
    }
    if (frame == nullptr) {
        sensor_t* sensor = esp_camera_sensor_get();
        if (sensor != nullptr) {
            Serial.println("WARNING: XGA capture failed, falling back to SVGA");
            sensor->set_framesize(sensor, FRAMESIZE_SVGA);
            activeFrameWidth = 800;
            activeFrameHeight = 600;
            delay(100);
            frame = esp_camera_fb_get();
        }
    }
    return frame;
}

bool initializeCamera() {
    camera_config_t config = {};
    config.ledc_channel = LEDC_CHANNEL_0;
    config.ledc_timer = LEDC_TIMER_0;
    config.pin_d0 = CAM_PIN_D0;
    config.pin_d1 = CAM_PIN_D1;
    config.pin_d2 = CAM_PIN_D2;
    config.pin_d3 = CAM_PIN_D3;
    config.pin_d4 = CAM_PIN_D4;
    config.pin_d5 = CAM_PIN_D5;
    config.pin_d6 = CAM_PIN_D6;
    config.pin_d7 = CAM_PIN_D7;
    config.pin_xclk = CAM_PIN_XCLK;
    config.pin_pclk = CAM_PIN_PCLK;
    config.pin_vsync = CAM_PIN_VSYNC;
    config.pin_href = CAM_PIN_HREF;
    config.pin_sccb_sda = CAM_PIN_SIOD;
    config.pin_sccb_scl = CAM_PIN_SIOC;
    config.pin_pwdn = CAM_PIN_PWDN;
    config.pin_reset = CAM_PIN_RESET;
    config.xclk_freq_hz = 20000000;
    config.pixel_format = PIXFORMAT_JPEG;
    config.frame_size = FRAMESIZE_XGA;
    config.jpeg_quality = 4;
    config.fb_count = 1;
    config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
    config.fb_location = CAMERA_FB_IN_PSRAM;

    if (!psramFound()) {
        Serial.println("ERROR: PSRAM was not detected");
        return false;
    }

    const esp_err_t result = esp_camera_init(&config);
    if (result != ESP_OK) {
        Serial.printf("ERROR: camera init failed: 0x%08x\n", result);
        return false;
    }

    sensor_t* sensor = esp_camera_sensor_get();
    if (sensor == nullptr || sensor->id.PID != OV3660_PID) {
        Serial.println("WARNING: connected sensor was not identified as OV3660");
    } else {
        sensor->set_brightness(sensor, 2);
        sensor->set_contrast(sensor, 1);
        sensor->set_sharpness(sensor, 1);
        sensor->set_gainceiling(sensor, GAINCEILING_64X);
        sensor->set_exposure_ctrl(sensor, 1);
        sensor->set_gain_ctrl(sensor, 1);
        sensor->set_aec2(sensor, 1);
        sensor->set_ae_level(sensor, 2);
        sensor->set_awb_gain(sensor, 1);
    }

    for (uint8_t warmup = 0; warmup < 8; ++warmup) {
        camera_fb_t* frame = esp_camera_fb_get();
        if (frame != nullptr) {
            esp_camera_fb_return(frame);
        }
        delay(50);
    }

    Serial.printf("Camera ready: %ux%u JPEG, PSRAM=%u bytes\n",
                  kFrameWidth, kFrameHeight,
                  heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return true;
}

bool connectToRouter() {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setHostname(kHostname);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    Serial.printf("Connecting to router: %s", WIFI_SSID);
    const uint32_t startedAt = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - startedAt < kWifiTimeoutMs) {
        delay(250);
        Serial.print('.');
    }
    Serial.println();

    if (WiFi.status() != WL_CONNECTED) {
        Serial.printf("ERROR: router connection failed, status=%d\n", WiFi.status());
        return false;
    }

    Serial.print("Connected. Open: http://");
    Serial.println(WiFi.localIP());
    if (MDNS.begin(kHostname)) {
        MDNS.addService("http", "tcp", 80);
        Serial.println("mDNS: http://esp32cam.local");
    } else {
        Serial.println("WARNING: mDNS could not be started");
    }
    return true;
}

esp_err_t sendText(httpd_req_t* request, const char* contentType,
                   const char* body) {
    setCorsHeaders(request);
    esp_err_t result = httpd_resp_set_type(request, contentType);
    if (result == ESP_OK) {
        result = httpd_resp_send(request, body, HTTPD_RESP_USE_STRLEN);
    }
    return result;
}

esp_err_t optionsHandler(httpd_req_t* request) {
    setCorsHeaders(request);
    httpd_resp_set_status(request, "204 No Content");
    return httpd_resp_send(request, nullptr, 0);
}

esp_err_t rootHandler(httpd_req_t* request) {
    static constexpr char page[] = R"HTML(<!doctype html>
<html lang="en"><head><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32-S3 camera</title><style>
body{margin:0;background:#101418;color:#eef2f4;font:16px sans-serif;text-align:center}
main{max-width:1000px;margin:0 auto;padding:24px}h1{font-size:1.2rem;font-weight:500}
button{border:0;border-radius:6px;padding:12px 20px;background:#38bdf8;color:#082f49;font-size:1rem;cursor:pointer}
button:disabled{opacity:.6;cursor:wait}
img{display:block;width:100%;height:auto;margin:20px 0;background:#000}
a{color:#7dd3fc}
</style></head><body><main><h1>ESP32-S3 OV3660</h1>
<button id="capture" type="button">Take photo</button><p id="message">Press the button to capture a photo.</p>
<img id="photo" alt="Captured photo"><p><a href="/status">Status</a></p>
<script>
const button=document.getElementById('capture');
const photo=document.getElementById('photo');
const message=document.getElementById('message');
button.addEventListener('click',()=>{
    button.disabled=true;
    message.textContent='Capturing...';
    photo.onload=()=>{button.disabled=false;message.textContent='Photo captured.';};
    photo.onerror=()=>{button.disabled=false;message.textContent='Capture failed.';};
    photo.src='/capture?t='+Date.now();
});
</script></main></body></html>)HTML";
    return sendText(request, "text/html; charset=utf-8", page);
}

esp_err_t captureHandler(httpd_req_t* request) {
    xSemaphoreTake(cameraMutex, portMAX_DELAY);
    camera_fb_t* frame = captureFrame();
    if (frame == nullptr) {
        xSemaphoreGive(cameraMutex);
        Serial.println("ERROR: camera capture failed");
        return httpd_resp_send_500(request);
    }

    esp_err_t result = httpd_resp_set_type(request, "image/jpeg");
    setCorsHeaders(request);
    if (result == ESP_OK) {
        result = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    }
    if (result == ESP_OK) {
        result = httpd_resp_send(request, reinterpret_cast<const char*>(frame->buf),
                                 frame->len);
    }
    esp_camera_fb_return(frame);
    xSemaphoreGive(cameraMutex);
    return result;
}

esp_err_t ledHandler(httpd_req_t* request) {
    String body;
    if (!readRequestBody(request, body)) {
        return sendJson(request, "400 Bad Request",
                        "{\"error\":\"request body must be a non-empty JSON array under 4096 bytes\"}");
    }

    JsonDocument document;
    const DeserializationError error = deserializeJson(document, body);
    if (error) {
        return sendJson(request, "400 Bad Request",
                        "{\"error\":\"invalid JSON\"}");
    }

    JsonArray colors = document.as<JsonArray>();
    if (colors.isNull()) {
        return sendJson(request, "400 Bad Request",
                        "{\"error\":\"body must be a JSON array\"}");
    }
    if (colors.size() > kMaxLedColors) {
        return sendJson(request, "400 Bad Request",
                        "{\"error\":\"too many colors\"}");
    }
    if (colors.size() == 0) {
        resetLed();
        return sendJson(request, "200 OK", "{\"active\":false,\"colors\":0}");
    }

    LedColor parsedColors[kMaxLedColors] = {};
    uint8_t parsedCount = 0;
    for (JsonObject color : colors) {
        const int red = color["r"] | -1;
        const int green = color["g"] | -1;
        const int blue = color["b"] | -1;
        if (red < 0 || red > 255 || green < 0 || green > 255 || blue < 0 || blue > 255) {
            return sendJson(request, "400 Bad Request",
                            "{\"error\":\"each color needs r, g, and b values from 0 to 255\"}");
        }
        parsedColors[parsedCount++] = {
            static_cast<uint8_t>(red),
            static_cast<uint8_t>(green),
            static_cast<uint8_t>(blue),
        };
    }

    xSemaphoreTake(ledMutex, portMAX_DELAY);
    memcpy(ledColors, parsedColors, sizeof(parsedColors));
    ledColorCount = parsedCount;
    ledColorIndex = 0;
    ledNextChangeMs = millis() + kLedIntervalMs;
    ledAnimationActive = true;
    rgbLed.setPixelColor(0, rgbLed.Color(parsedColors[0].r, parsedColors[0].g,
                                         parsedColors[0].b));
    rgbLed.show();
    xSemaphoreGive(ledMutex);

    char response[80];
    snprintf(response, sizeof(response), "{\"active\":true,\"colors\":%u,\"interval_ms\":%lu}",
             parsedCount, static_cast<unsigned long>(kLedIntervalMs));
    return sendJson(request, "200 OK", response);
}

void broadcastPhoto(camera_fb_t* frame) {
    if (frame == nullptr) {
        return;
    }

    int clientFds[kMaxWebSocketClients] = {};
    uint8_t clientCount = 0;
    xSemaphoreTake(webSocketMutex, portMAX_DELAY);
    for (uint8_t index = 0; index < kMaxWebSocketClients; ++index) {
        if (webSocketClientFds[index] >= 0) {
            clientFds[clientCount++] = webSocketClientFds[index];
        }
    }
    xSemaphoreGive(webSocketMutex);

    httpd_ws_frame_t packet = {};
    packet.type = HTTPD_WS_TYPE_BINARY;
    packet.payload = frame->buf;
    packet.len = frame->len;
    for (uint8_t index = 0; index < clientCount; ++index) {
        const int socketFd = clientFds[index];
        if (httpd_ws_get_fd_info(httpServer, socketFd) != HTTPD_WS_CLIENT_WEBSOCKET) {
            removeWebSocketClient(socketFd);
            continue;
        }
        const esp_err_t result = httpd_ws_send_frame_async(httpServer, socketFd, &packet);
        if (result != ESP_OK) {
            Serial.printf("WebSocket photo send failed: fd=%d, error=0x%08x\n",
                          socketFd, result);
            removeWebSocketClient(socketFd);
        }
    }
    Serial.printf("Photo sent to %u WebSocket client(s), bytes=%lu\n", clientCount,
                  static_cast<unsigned long>(frame->len));
}

void captureAndBroadcastPhoto() {
    xSemaphoreTake(cameraMutex, portMAX_DELAY);
    camera_fb_t* frame = captureFrame();
    if (frame == nullptr) {
        Serial.println("Button photo failed: camera capture failed");
        xSemaphoreGive(cameraMutex);
        return;
    }
    broadcastPhoto(frame);
    esp_camera_fb_return(frame);
    xSemaphoreGive(cameraMutex);
}

void handleButton() {
    const uint32_t now = millis();
    const bool pressed = digitalRead(kButtonPin) == LOW;
    if (pressed && !buttonWasPressed && now - lastButtonEventMs >= kButtonDebounceMs) {
        lastButtonEventMs = now;
        resetLed();
        captureAndBroadcastPhoto();
    }
    buttonWasPressed = pressed;
}

esp_err_t statusHandler(httpd_req_t* request) {
    const uint32_t elapsedMs = streamStartedMs == 0 ? 0 : millis() - streamStartedMs;
    const float fps = elapsedMs == 0
                          ? 0.0f
                          : 1000.0f * static_cast<float>(streamFrameCount) /
                                static_cast<float>(elapsedMs);
    char status[512];
    snprintf(status, sizeof(status),
             "{\"ip\":\"%s\",\"sensor\":\"OV3660\","
             "\"width\":%u,\"height\":%u,\"stream_client\":%s,"
             "\"frames\":%lu,\"fps\":%.2f,\"free_heap\":%lu,"
             "\"free_psram\":%lu}",
             WiFi.localIP().toString().c_str(), activeFrameWidth, activeFrameHeight,
             streamClientActive ? "true" : "false",
             static_cast<unsigned long>(streamFrameCount), fps,
             static_cast<unsigned long>(esp_get_free_heap_size()),
             static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    return sendText(request, "application/json; charset=utf-8", status);
}

esp_err_t streamHandler(httpd_req_t* request) {
    if (streamClientActive) {
        httpd_resp_set_status(request, "429 Too Many Requests");
        return httpd_resp_send(request, "Only one stream client is supported",
                               HTTPD_RESP_USE_STRLEN);
    }
    streamClientActive = true;
    streamFrameCount = 0;
    streamStartedMs = millis();

    esp_err_t result = httpd_resp_set_type(request, kStreamContentType);
    if (result == ESP_OK) {
        result = httpd_resp_set_hdr(request, "Cache-Control",
                                    "no-store, no-cache, must-revalidate");
    }
    if (result == ESP_OK) {
        result = httpd_resp_set_hdr(request, "Pragma", "no-cache");
    }
    if (result != ESP_OK) {
        streamClientActive = false;
        return result;
    }

    char partHeader[96];
    while (true) {
        xSemaphoreTake(cameraMutex, portMAX_DELAY);
        camera_fb_t* frame = esp_camera_fb_get();
        if (frame == nullptr) {
            xSemaphoreGive(cameraMutex);
            Serial.println("ERROR: camera capture failed while streaming");
            result = ESP_FAIL;
            break;
        }

        const int headerLength = snprintf(partHeader, sizeof(partHeader), kStreamPart,
                                          static_cast<unsigned>(frame->len));
        if (headerLength < 0 || headerLength >= static_cast<int>(sizeof(partHeader))) {
            result = ESP_FAIL;
        } else {
            result = httpd_resp_send_chunk(request, kStreamBoundary,
                                           strlen(kStreamBoundary));
        }
        if (result == ESP_OK) {
            result = httpd_resp_send_chunk(request, partHeader,
                                           static_cast<size_t>(headerLength));
        }
        if (result == ESP_OK) {
            result = httpd_resp_send_chunk(request,
                                           reinterpret_cast<const char*>(frame->buf),
                                           frame->len);
        }
        esp_camera_fb_return(frame);
        xSemaphoreGive(cameraMutex);
        if (result != ESP_OK) {
            break;
        }

        ++streamFrameCount;
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    streamClientActive = false;
    streamStartedMs = 0;
    return result;
}

bool startHttpServer() {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = 8;
    config.stack_size = 8192;
    config.send_wait_timeout = 30;

    if (httpd_start(&httpServer, &config) != ESP_OK) {
        return false;
    }

    static const httpd_uri_t rootUri = {"/", HTTP_GET, rootHandler, nullptr};
    static const httpd_uri_t streamUri = {"/stream", HTTP_GET, streamHandler, nullptr};
    static const httpd_uri_t captureUri = {"/capture", HTTP_GET, captureHandler, nullptr};
        static const httpd_uri_t ledUri = {"/led", HTTP_POST, ledHandler, nullptr};
    static const httpd_uri_t ledOptionsUri = {"/led", HTTP_OPTIONS, optionsHandler, nullptr};
    static const httpd_uri_t webSocketUri = {
            "/ws", HTTP_GET, webSocketHandler, nullptr, true, false, nullptr};
    static const httpd_uri_t statusUri = {"/status", HTTP_GET, statusHandler, nullptr};

    return httpd_register_uri_handler(httpServer, &rootUri) == ESP_OK &&
           httpd_register_uri_handler(httpServer, &streamUri) == ESP_OK &&
           httpd_register_uri_handler(httpServer, &captureUri) == ESP_OK &&
            httpd_register_uri_handler(httpServer, &ledUri) == ESP_OK &&
           httpd_register_uri_handler(httpServer, &ledOptionsUri) == ESP_OK &&
           httpd_register_uri_handler(httpServer, &webSocketUri) == ESP_OK &&
           httpd_register_uri_handler(httpServer, &statusUri) == ESP_OK;
}

}

void setup() {
    Serial.begin(115200);
    delay(500);
    Serial.println();
    Serial.println("ESP32-S3 N16R8 CAM MJPEG streamer");

    cameraMutex = xSemaphoreCreateMutex();
    ledMutex = xSemaphoreCreateMutex();
    webSocketMutex = xSemaphoreCreateMutex();
    rgbLed.begin();
    rgbLed.setBrightness(32);
    rgbLed.clear();
    rgbLed.show();
    pinMode(kButtonPin, INPUT_PULLUP);

    if (cameraMutex == nullptr || ledMutex == nullptr || webSocketMutex == nullptr ||
        !initializeCamera() ||
        !connectToRouter() || !startHttpServer()) {
        Serial.println("FATAL: startup failed; restarting in 5 seconds");
        delay(5000);
        ESP.restart();
    }

    Serial.println("HTTP server ready: /, /stream, /capture, /led, /ws, /status");
}

void loop() {
    handleButton();
    updateLedAnimation();
    delay(10);
}
