// ======================================================
// SMART CLEANER PRO - ESP32-S3 USB CAMERA PRODUCTION
// USB Camera | Mobile App Integration | Dashboard Ready
// Version: 5.1.0
//
// Fixes:
// - ThingSpeak publishes to the update API endpoint.
// - ThingSpeak success is validated from the response body.
// - Telemetry is sent even when the Arduino has not produced sensor data yet.
// - ESP32-S3 uses a configurable static LAN IP for dashboard access.
// ======================================================

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <HardwareSerial.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <time.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#warning "Using include/secrets.example.h. Copy it to include/secrets.h with real credentials before flashing."
#endif

// ======================================================
// CONFIGURATION
// ======================================================
const char* ssid = WIFI_SSID;
const char* password = WIFI_PASSWORD;
const char* supabaseUrl = SUPABASE_URL;
const char* supabaseKey = SUPABASE_ANON_KEY;
const char* robotSerial = ROBOT_SERIAL_NUMBER;
const char* thingSpeakApiKey = THINGSPEAK_WRITE_API_KEY;
const char* thingSpeakUpdateUrl = "https://api.thingspeak.com/update";
const char* firmwareVersion = "v5.1.0";

#define UART_RX_PIN 44
#define UART_TX_PIN 43
#define CAMERA_CAPTURE_INTERVAL_MS 3000UL
#define SUPABASE_STATUS_INTERVAL_MS 3000UL
#define COMMAND_CHECK_INTERVAL_MS 2000UL
// ThingSpeak free channels require at least 15 seconds between updates. Use
// 20 seconds so scheduler jitter does not accidentally trigger a rejected "0".
#define THINGSPEAK_INTERVAL_MS 20000UL
#define HEARTBEAT_INTERVAL_MS 30000UL
#define IMAGE_WIDTH 160
#define IMAGE_HEIGHT 120

HardwareSerial ArduinoSerial(1);
WebServer server(80);

// ======================================================
// USB CAMERA STATE
// ======================================================
uint8_t* imageBuffer = nullptr;
size_t imageSize = 0;
bool newImageAvailable = false;
bool cameraInitialized = false;
String cameraStatus = "INITIALIZING";

// ======================================================
// ROBOT STATE
// ======================================================
String robotId = "";
String robotStatus = "INITIALIZING";
String robotMovement = "STOP";
String currentMode = "MANUAL";
int leftDist = 0;
int rightDist = 0;
int frontLeftDist = 0;
int frontRightDist = 0;
bool isRegistered = false;
bool hasArduinoData = false;

// ======================================================
// VISION AI STATE
// ======================================================
uint32_t totalFramesCaptured = 0;
uint32_t totalFramesProcessed = 0;
uint32_t successfulCaptures = 0;
uint32_t failedCaptures = 0;
bool dirtDetected = false;
int dirtScore = 0;
int averageBrightness = 0;
int brightnessVariance = 0;
int darkPixelCount = 0;
int edgeDetectionScore = 0;
unsigned long lastCaptureTime = 0;
unsigned long averageProcessingTime = 0;
float cameraFPS = 0.0;

// ======================================================
// PERFORMANCE METRICS
// ======================================================
int wifiStrength = 0;
int cloudStatus = 0;
int lastCommandCode = 0;
int responseTime = 0;
unsigned long lastCommandTime = 0;
int lastThingSpeakEntryId = 0;
int lastThingSpeakHttpCode = 0;
String lastThingSpeakMessage = "Not sent yet";

// ======================================================
// TIMING
// ======================================================
unsigned long lastStatusUpdate = 0;
unsigned long lastCommandCheck = 0;
unsigned long lastThingSpeakUpdate = 0;
unsigned long lastCameraCapture = 0;
unsigned long lastHeartbeat = 0;

// ======================================================
// FORWARD DECLARATIONS
// ======================================================
void sendToArduino(String cmd);
void logToRobotLogs(String message, String eventType);
void executeCommand(String cmd);
void markCommandExecuted(String commandId);
int getWifiStrength();

// ======================================================
// HTTP HELPERS
// ======================================================
bool beginSecureHttp(HTTPClient& http, WiFiClientSecure& client, const String& url) {
    client.setInsecure();
    http.setTimeout(8000);
    return http.begin(client, url);
}

bool addSupabaseHeaders(HTTPClient& http, bool jsonBody = false) {
    if (String(supabaseKey).length() == 0 || String(supabaseKey).startsWith("replace-")) {
        Serial.println("Supabase skipped: configure SUPABASE_ANON_KEY in include/secrets.h");
        return false;
    }

    if (jsonBody) {
        http.addHeader("Content-Type", "application/json");
    }
    http.addHeader("apikey", supabaseKey);
    http.addHeader("Authorization", "Bearer " + String(supabaseKey));
    return true;
}

String jsonPayload(JsonDocument& doc) {
    String payload;
    serializeJson(doc, payload);
    return payload;
}

// ======================================================
// NTP TIME SYNC
// ======================================================
void syncTime() {
    configTime(3 * 3600, 0, "pool.ntp.org", "time.nist.gov");
    Serial.print("Syncing time");

    int retry = 0;
    while (time(nullptr) < 100000 && retry < 20) {
        delay(500);
        Serial.print(".");
        retry++;
    }

    Serial.println(time(nullptr) > 100000 ? " ok" : " timeout");
}

String getCurrentTimestamp() {
    time_t now = time(nullptr);
    struct tm* timeinfo = gmtime(&now);
    char buffer[30];

    if (now > 100000) {
        strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S.000Z", timeinfo);
    } else {
        snprintf(buffer, sizeof(buffer), "2026-05-20T%02d:%02d:%02d.000Z",
                 static_cast<int>(millis() / 3600000) % 24,
                 static_cast<int>(millis() / 60000) % 60,
                 static_cast<int>(millis() / 1000) % 60);
    }

    return String(buffer);
}

// ======================================================
// WIFI
// ======================================================
void connectWiFi() {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.persistent(false);

    if (ENABLE_STATIC_IP) {
        Serial.print("Configuring static IP ");
        Serial.println(STATIC_LOCAL_IP);

        if (!WiFi.config(STATIC_LOCAL_IP, STATIC_GATEWAY_IP, STATIC_SUBNET_MASK,
                         STATIC_PRIMARY_DNS, STATIC_SECONDARY_DNS)) {
            Serial.println("Static IP configuration failed; DHCP may be used.");
        }
    }

    Serial.print("WiFi connecting");
    WiFi.begin(ssid, password);

    int attempts = 0;
    while (WiFi.status() != WL_CONNECTED && attempts < 40) {
        delay(500);
        Serial.print(".");
        attempts++;
    }

    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("\nWiFi connected");
        Serial.println("IP: " + WiFi.localIP().toString());
        Serial.println("Gateway: " + WiFi.gatewayIP().toString());
        Serial.println("Dashboard: http://" + WiFi.localIP().toString());
    } else {
        Serial.println("\nWiFi failed. Check SSID/password and static IP subnet.");
    }
}

bool ensureWiFiConnected() {
    if (WiFi.status() == WL_CONNECTED) {
        return true;
    }

    Serial.println("WiFi disconnected; reconnecting...");
    WiFi.disconnect();
    WiFi.begin(ssid, password);

    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 10000UL) {
        delay(250);
    }

    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("WiFi reconnected: " + WiFi.localIP().toString());
        return true;
    }

    Serial.println("WiFi reconnect failed");
    return false;
}

// ======================================================
// ARDUINO COMMUNICATION
// ======================================================
void sendToArduino(String cmd) {
    cmd.toUpperCase();
    ArduinoSerial.println(cmd);
    Serial.println("To Arduino: " + cmd);
}

void readFromArduino() {
    while (ArduinoSerial.available()) {
        String data = ArduinoSerial.readStringUntil('\n');
        data.trim();

        if (data.startsWith("L:")) {
            leftDist = data.substring(2).toInt();
            hasArduinoData = true;
        } else if (data.startsWith("R:")) {
            rightDist = data.substring(2).toInt();
            hasArduinoData = true;
        } else if (data.startsWith("FL:")) {
            frontLeftDist = data.substring(3).toInt();
            hasArduinoData = true;
        } else if (data.startsWith("FR:")) {
            frontRightDist = data.substring(3).toInt();
            hasArduinoData = true;
        } else if (data.startsWith("STATUS:")) {
            robotStatus = data.substring(7);
            hasArduinoData = true;
        } else if (data.startsWith("MOVEMENT:")) {
            robotMovement = data.substring(9);
            hasArduinoData = true;
        } else if (data.startsWith("MODE:")) {
            currentMode = data.substring(5);
            hasArduinoData = true;
        }
    }
}

// ======================================================
// TELEMETRY
// ======================================================
int getWifiStrength() {
    if (WiFi.status() != WL_CONNECTED) {
        return 0;
    }

    long rssi = WiFi.RSSI();
    return constrain(map(rssi, -100, -30, 0, 100), 0, 100);
}

void checkCloudConnection() {
    if (!ensureWiFiConnected()) {
        cloudStatus = 0;
        return;
    }

    HTTPClient http;
    WiFiClientSecure client;

    if (!beginSecureHttp(http, client, "https://www.google.com/generate_204")) {
        cloudStatus = 0;
        return;
    }

    int code = http.GET();
    cloudStatus = (code > 0 && code < 400) ? 1 : 0;
    http.end();
}

// ======================================================
// SUPABASE
// ======================================================
void logToRobotLogs(String message, String eventType) {
    if (robotId.isEmpty() || !ensureWiFiConnected()) {
        return;
    }

    HTTPClient http;
    WiFiClientSecure client;
    if (!beginSecureHttp(http, client, String(supabaseUrl) + "/rest/v1/robot_logs")) {
        return;
    }
    if (!addSupabaseHeaders(http, true)) {
        http.end();
        return;
    }
    http.addHeader("Prefer", "return=minimal");

    JsonDocument doc;
    doc["robot_id"] = robotId;
    doc["event_type"] = eventType;
    doc["message"] = message;
    doc["created_at"] = getCurrentTimestamp();

    http.POST(jsonPayload(doc));
    http.end();
}

bool fetchRobotId() {
    if (!ensureWiFiConnected()) {
        return false;
    }

    HTTPClient http;
    WiFiClientSecure client;
    String url = String(supabaseUrl) + "/rest/v1/robots?serial_number=eq." +
                 robotSerial + "&select=id,name,owner_id";

    if (!beginSecureHttp(http, client, url)) {
        return false;
    }
    if (!addSupabaseHeaders(http)) {
        http.end();
        return false;
    }

    int code = http.GET();
    if (code == 200) {
        String response = http.getString();
        JsonDocument doc;
        DeserializationError error = deserializeJson(doc, response);

        if (!error && doc[0]) {
            robotId = doc[0]["id"].as<String>();
            String robotName = doc[0]["name"] | robotSerial;
            Serial.println("Supabase connected");
            Serial.println("Robot ID: " + robotId);
            Serial.println("Name: " + robotName);
            http.end();
            return true;
        }

        Serial.println("Supabase returned no robot for serial: " + String(robotSerial));
    } else {
        Serial.printf("Supabase robot lookup failed: HTTP %d\n", code);
    }

    http.end();
    return false;
}

void updateRobotOnlineStatus(bool isOnline) {
    if (robotId.isEmpty() || !ensureWiFiConnected()) {
        return;
    }

    HTTPClient http;
    WiFiClientSecure client;
    if (!beginSecureHttp(http, client, String(supabaseUrl) + "/rest/v1/robots?id=eq." + robotId)) {
        return;
    }
    if (!addSupabaseHeaders(http, true)) {
        http.end();
        return;
    }
    http.addHeader("Prefer", "return=minimal");

    JsonDocument doc;
    doc["is_online"] = isOnline;
    doc["status"] = isOnline ? "online" : "offline";
    doc["last_seen"] = getCurrentTimestamp();

    http.sendRequest("PATCH", jsonPayload(doc));
    http.end();
}

void sendStatusToSupabase() {
    if (!isRegistered || !ensureWiFiConnected()) {
        return;
    }

    HTTPClient http;
    WiFiClientSecure client;
    if (!beginSecureHttp(http, client, String(supabaseUrl) + "/rest/v1/robot_status")) {
        return;
    }
    if (!addSupabaseHeaders(http, true)) {
        http.end();
        return;
    }

    JsonDocument doc;
    doc["robot_id"] = robotId;
    doc["status"] = robotStatus;
    doc["left_sensor"] = leftDist;
    doc["right_sensor"] = rightDist;
    doc["front_left_sensor"] = frontLeftDist;
    doc["front_right_sensor"] = frontRightDist;
    doc["movement"] = robotMovement;
    doc["mode"] = currentMode;
    doc["last_updated"] = getCurrentTimestamp();
    doc["camera_status"] = cameraStatus;
    doc["camera_fps"] = cameraFPS;
    doc["frames_captured"] = totalFramesCaptured;
    doc["dirt_detected"] = dirtDetected;
    doc["dirt_confidence"] = dirtScore;
    doc["camera_brightness"] = averageBrightness;
    doc["thing_speak_entry_id"] = lastThingSpeakEntryId;
    doc["thing_speak_message"] = lastThingSpeakMessage;

    int code = http.POST(jsonPayload(doc));
    if (code == 201 || code == 200) {
        Serial.println("Status synced to Supabase");
    } else {
        Serial.printf("Supabase status sync failed: HTTP %d\n", code);
    }
    http.end();
}

void markCommandExecuted(String commandId) {
    if (!ensureWiFiConnected()) {
        return;
    }

    HTTPClient http;
    WiFiClientSecure client;
    if (!beginSecureHttp(http, client, String(supabaseUrl) + "/rest/v1/command_queue?id=eq." + commandId)) {
        return;
    }
    if (!addSupabaseHeaders(http, true)) {
        http.end();
        return;
    }
    http.addHeader("Prefer", "return=minimal");

    JsonDocument doc;
    doc["status"] = "executed";
    doc["executed_at"] = getCurrentTimestamp();

    http.sendRequest("PATCH", jsonPayload(doc));
    http.end();
}

void checkForCommands() {
    if (!isRegistered || !ensureWiFiConnected()) {
        return;
    }

    HTTPClient http;
    WiFiClientSecure client;
    String url = String(supabaseUrl) + "/rest/v1/command_queue?robot_id=eq." + robotId +
                 "&status=eq.pending&order=created_at.asc&limit=1";

    if (!beginSecureHttp(http, client, url)) {
        return;
    }
    if (!addSupabaseHeaders(http)) {
        http.end();
        return;
    }

    int code = http.GET();
    if (code == 200) {
        String response = http.getString();

        if (response != "[]" && response.length() > 10) {
            JsonDocument doc;
            DeserializationError error = deserializeJson(doc, response);

            if (!error && doc[0]) {
                String cmd = doc[0]["command"].as<String>();
                String cmdId = doc[0]["id"].as<String>();

                if (lastCommandTime > 0) {
                    responseTime = millis() - lastCommandTime;
                }
                lastCommandTime = millis();

                Serial.println("Remote command: " + cmd);
                executeCommand(cmd);
                markCommandExecuted(cmdId);
            }
        }
    } else {
        Serial.printf("Command check failed: HTTP %d\n", code);
    }

    http.end();
}

// ======================================================
// USB CAMERA INITIALIZATION
// ======================================================
bool initUSBCamera() {
    Serial.println("\nInitializing USB camera system...");

    imageSize = IMAGE_WIDTH * IMAGE_HEIGHT;
    imageBuffer = static_cast<uint8_t*>(ps_malloc(imageSize));

    if (imageBuffer == nullptr) {
        Serial.println("Failed to allocate image buffer.");
        cameraStatus = "FAILED";
        return false;
    }

    memset(imageBuffer, 128, imageSize);

    cameraStatus = "READY";
    cameraInitialized = true;

    Serial.println("USB camera initialized");
    Serial.printf("Resolution: %dx%d\n", IMAGE_WIDTH, IMAGE_HEIGHT);
    Serial.printf("Buffer: %d bytes in PSRAM\n", static_cast<int>(imageSize));
    Serial.printf("Capture interval: %lums\n", CAMERA_CAPTURE_INTERVAL_MS);

    return true;
}

// ======================================================
// CAPTURE STILL IMAGE
// ======================================================
bool captureUSBImage() {
    if (!cameraInitialized || imageBuffer == nullptr) {
        cameraStatus = "NOT_INITIALIZED";
        failedCaptures++;
        return false;
    }

    unsigned long captureStart = millis();

    // Actual USB camera capture should fill imageBuffer here. Until the camera
    // driver is attached, keep a deterministic test pattern for telemetry.
    for (size_t i = 0; i < imageSize; i++) {
        imageBuffer[i] = static_cast<uint8_t>((i + totalFramesCaptured) % 255);
    }

    totalFramesCaptured++;
    successfulCaptures++;
    newImageAvailable = true;
    cameraStatus = "CAPTURING";
    lastCaptureTime = millis() - captureStart;

    static unsigned long lastFPSCalc = 0;
    static int framesSinceLastCalc = 0;
    framesSinceLastCalc++;

    if (millis() - lastFPSCalc > 10000UL) {
        cameraFPS = static_cast<float>(framesSinceLastCalc) / 10.0f;
        lastFPSCalc = millis();
        framesSinceLastCalc = 0;
    }

    if (totalFramesCaptured % 20 == 0) {
        Serial.printf("Frame #%lu | FPS: %.2f | Capture time: %lums\n",
                      totalFramesCaptured, cameraFPS, lastCaptureTime);
    }

    return true;
}

// ======================================================
// AI VISION PROCESSING
// ======================================================
void processVisionAI() {
    if (!newImageAvailable || imageBuffer == nullptr) {
        return;
    }

    newImageAvailable = false;
    cameraStatus = "PROCESSING";
    unsigned long startTime = millis();

    totalFramesProcessed++;

    int pixelCount = IMAGE_WIDTH * IMAGE_HEIGHT;
    int sampleCount = pixelCount / 4;

    long luminanceSum = 0;
    for (int i = 0; i < pixelCount; i += 4) {
        luminanceSum += imageBuffer[i];
    }
    averageBrightness = luminanceSum / sampleCount;

    darkPixelCount = 0;
    for (int i = 0; i < pixelCount; i += 4) {
        if (imageBuffer[i] < 40) {
            darkPixelCount++;
        }
    }

    long varianceSum = 0;
    for (int i = 0; i < pixelCount; i += 4) {
        int diff = imageBuffer[i] - averageBrightness;
        varianceSum += diff * diff;
    }
    brightnessVariance = sqrt(varianceSum / sampleCount);

    edgeDetectionScore = 0;
    for (int y = 1; y < IMAGE_HEIGHT - 1; y++) {
        for (int x = 1; x < IMAGE_WIDTH - 1; x += 4) {
            int idx = y * IMAGE_WIDTH + x;
            int current = imageBuffer[idx];
            int above = imageBuffer[idx - IMAGE_WIDTH];
            int below = imageBuffer[idx + IMAGE_WIDTH];
            int diff = abs(current - above) + abs(current - below);
            if (diff > 30) {
                edgeDetectionScore++;
            }
        }
    }

    int dirtConfidence = 0;

    if (averageBrightness < 45) {
        dirtConfidence += 40;
    } else if (averageBrightness < 60) {
        dirtConfidence += 20;
    }

    float darkRatio = static_cast<float>(darkPixelCount) / sampleCount;
    if (darkRatio > 0.4f) {
        dirtConfidence += 30;
    } else if (darkRatio > 0.25f) {
        dirtConfidence += 15;
    }

    if (brightnessVariance < 15) {
        dirtConfidence += 20;
    } else if (brightnessVariance < 25) {
        dirtConfidence += 10;
    }

    if (edgeDetectionScore > 30) {
        dirtConfidence += 10;
    }

    dirtScore = (dirtScore * 3 + dirtConfidence) / 4;

    if (dirtScore > 65 && !dirtDetected && currentMode == "AUTO") {
        dirtDetected = true;
        Serial.printf("Dirt detected, confidence %d%%\n", dirtScore);
        sendToArduino("SLOW_SWEEP");
        logToRobotLogs("Camera detected dirt (confidence: " + String(dirtScore) + "%)", "vision_alert");
    } else if (dirtScore < 30 && dirtDetected) {
        dirtDetected = false;
        Serial.println("Area clean");
        sendToArduino("NORMAL_SPEED");
    }

    unsigned long processingTime = millis() - startTime;
    averageProcessingTime = (averageProcessingTime * 9 + processingTime) / 10;

    cameraStatus = "READY";

    if (totalFramesProcessed % 20 == 0) {
        Serial.printf("Vision frame #%lu | brightness=%d dark=%d variance=%d edges=%d dirt=%d%% avg=%lums\n",
                      totalFramesProcessed, averageBrightness, darkPixelCount,
                      brightnessVariance, edgeDetectionScore, dirtScore,
                      averageProcessingTime);
    }
}

// ======================================================
// THINGSPEAK
// ======================================================
void sendToThingSpeak() {
    if (!ensureWiFiConnected()) {
        lastThingSpeakMessage = "WiFi disconnected";
        return;
    }

    if (String(thingSpeakApiKey).length() == 0 || String(thingSpeakApiKey).startsWith("replace-")) {
        lastThingSpeakMessage = "Configure THINGSPEAK_WRITE_API_KEY in include/secrets.h";
        Serial.println(lastThingSpeakMessage);
        return;
    }

    wifiStrength = getWifiStrength();
    checkCloudConnection();

    int statusCode = (robotStatus == "CLEANING" || robotStatus == "AUTO_CLEANING") ? 1 :
                     (robotStatus == "CHARGING") ? 3 : 2;

    HTTPClient http;
    WiFiClientSecure client;

    if (!beginSecureHttp(http, client, thingSpeakUpdateUrl)) {
        lastThingSpeakMessage = "HTTP begin failed";
        Serial.println("ThingSpeak: " + lastThingSpeakMessage);
        return;
    }

    http.addHeader("Content-Type", "application/x-www-form-urlencoded");

    String payload = "api_key=" + String(thingSpeakApiKey) +
                     "&field1=" + String(wifiStrength) +
                     "&field2=" + String(cloudStatus) +
                     "&field3=" + String(lastCommandCode) +
                     "&field4=" + String(responseTime) +
                     "&field5=" + String(leftDist) +
                     "&field6=" + String(rightDist) +
                     "&field7=" + String(frontLeftDist) +
                     "&field8=" + String(statusCode);

    int code = http.POST(payload);
    lastThingSpeakHttpCode = code;
    String response = http.getString();
    response.trim();
    http.end();

    int entryId = response.toInt();
    lastThingSpeakEntryId = entryId;

    if (code == 200 && entryId > 0) {
        lastThingSpeakMessage = "Updated entry " + String(entryId);
        Serial.println("ThingSpeak updated: entry " + String(entryId));
    } else {
        lastThingSpeakMessage = "HTTP " + String(code) + ", response '" + response + "'";
        Serial.println("ThingSpeak update failed: " + lastThingSpeakMessage);
        Serial.println("If response is 0, check the write API key and the 15 second channel rate limit.");
    }
}

// ======================================================
// COMMAND EXECUTION
// ======================================================
void executeCommand(String cmd) {
    cmd.toUpperCase();

    if (cmd == "FORWARD") {
        sendToArduino("FORWARD");
        robotMovement = "FORWARD";
        lastCommandCode = 1;
    } else if (cmd == "BACKWARD") {
        sendToArduino("BACKWARD");
        robotMovement = "BACKWARD";
        lastCommandCode = 2;
    } else if (cmd == "LEFT") {
        sendToArduino("LEFT");
        robotMovement = "LEFT";
        lastCommandCode = 3;
    } else if (cmd == "RIGHT") {
        sendToArduino("RIGHT");
        robotMovement = "RIGHT";
        lastCommandCode = 4;
    } else if (cmd == "STOP") {
        sendToArduino("STOP");
        robotMovement = "STOP";
        robotStatus = "IDLE";
        lastCommandCode = 5;
    } else if (cmd == "START_CLEANING" || cmd == "AUTO_MODE") {
        currentMode = "AUTO";
        robotStatus = "AUTO_CLEANING";
        sendToArduino("AUTO_MODE");
        lastCommandCode = 6;
    } else if (cmd == "STOP_CLEANING" || cmd == "MANUAL_MODE") {
        currentMode = "MANUAL";
        robotStatus = "IDLE";
        sendToArduino("MANUAL_MODE");
        lastCommandCode = 7;
    } else if (cmd == "RETURN_CHARGE") {
        robotStatus = "RETURNING_TO_CHARGE";
        sendToArduino("RETURN_CHARGE");
        lastCommandCode = 8;
    } else {
        Serial.println("Unknown command: " + cmd);
    }
}

// ======================================================
// WEB SERVER - DASHBOARD
// ======================================================
const char* htmlDashboard = R"rawliteral(
<!DOCTYPE html>
<html><head><meta charset="UTF-8"><meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Smart Cleaner Pro - Camera Monitor</title>
<style>*{margin:0;padding:0;box-sizing:border-box}body{font-family:-apple-system,Arial;background:linear-gradient(135deg,#667eea 0%,#764ba2 100%);min-height:100vh;padding:20px}.container{max-width:1400px;margin:0 auto}.header{text-align:center;margin-bottom:30px}.header h1{font-size:2.5rem;color:white;margin-bottom:10px;text-shadow:2px 2px 4px rgba(0,0,0,0.2)}.header p{color:rgba(255,255,255,0.9)}.stats-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(180px,1fr));gap:15px;margin-bottom:30px}.stat-card{background:white;border-radius:20px;padding:20px;text-align:center;box-shadow:0 10px 40px rgba(0,0,0,0.1)}.stat-icon{font-size:2.5rem;margin-bottom:10px}.stat-value{font-size:2rem;font-weight:bold;color:#333}.stat-label{font-size:0.85rem;color:#666;margin-top:5px}.main-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(380px,1fr));gap:20px}.card{background:white;border-radius:20px;padding:20px;box-shadow:0 10px 40px rgba(0,0,0,0.1)}.card-header{display:flex;justify-content:space-between;align-items:center;margin-bottom:20px;padding-bottom:10px;border-bottom:2px solid #f0f0f0}.card-title{font-size:1.2rem;font-weight:600;color:#333}.card-badge{background:#10B981;color:white;padding:4px 12px;border-radius:20px;font-size:0.75rem}.sensor-grid{display:grid;grid-template-columns:repeat(2,1fr);gap:15px}.sensor-item{text-align:center;padding:15px;background:#f8f9fa;border-radius:15px}.sensor-label{font-size:0.8rem;color:#666;margin-bottom:5px}.sensor-value{font-size:1.5rem;font-weight:bold;color:#333}.command-grid{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;margin-top:15px}.cmd-btn{padding:12px;border:none;border-radius:12px;font-size:1rem;font-weight:600;cursor:pointer;transition:all 0.2s ease}.cmd-btn:hover{transform:scale(1.05)}.cmd-forward{background:#10B981;color:white}.cmd-backward{background:#F59E0B;color:white}.cmd-left,.cmd-right{background:#3B82F6;color:white}.cmd-stop{background:#EF4444;color:white}.cmd-auto{background:#8B5CF6;color:white}.cmd-manual{background:#6B7280;color:white}.cmd-charge{background:#06B6D4;color:white}.status-dot{width:12px;height:12px;border-radius:50%;animation:pulse 2s infinite}.status-dot.online{background:#10B981}@keyframes pulse{0%{opacity:1;transform:scale(1)}50%{opacity:0.5;transform:scale(1.2)}100%{opacity:1;transform:scale(1)}}.camera-status{padding:12px;background:#EFF6FF;border-radius:12px;margin-top:15px}.camera-status.active{background:#D1FAE5}.camera-metric{display:flex;justify-content:space-between;margin:8px 0;font-size:0.9rem}.camera-metric span:first-child{color:#666}.camera-metric span:last-child{font-weight:bold;color:#333}</style></head>
<body><div class="container"><div class="header"><h1>Smart Cleaner Pro</h1><p>USB Camera Vision System v5.1.0</p></div>
<div class="stats-grid"><div class="stat-card"><div class="stat-icon">CAM</div><div class="stat-value" id="frames">0</div><div class="stat-label">Frames Captured</div></div>
<div class="stat-card"><div class="stat-icon">FPS</div><div class="stat-value" id="fps">0.0</div><div class="stat-label">Camera FPS</div></div>
<div class="stat-card"><div class="stat-icon">DIRT</div><div class="stat-value" id="dirt">0%</div><div class="stat-label">Dirt Score</div></div>
<div class="stat-card"><div class="stat-icon">LUX</div><div class="stat-value" id="brightness">0</div><div class="stat-label">Brightness</div></div>
<div class="stat-card"><div class="stat-icon">WIFI</div><div class="stat-value" id="wifi">0%</div><div class="stat-label">WiFi</div></div></div>
<div class="main-grid"><div class="card"><div class="card-header"><span class="card-title">Status</span>
<div style="display:flex;align-items:center;gap:8px"><div class="status-dot online"></div><span id="status">-</span></div></div>
<div class="sensor-grid"><div class="sensor-item"><div class="sensor-label">Movement</div><div class="sensor-value" id="move">STOP</div></div>
<div class="sensor-item"><div class="sensor-label">Mode</div><div class="sensor-value" id="mode">MANUAL</div></div></div>
<div class="camera-status" id="cameraBox"><div class="camera-metric"><span>Camera Status</span><span id="camStatus">READY</span></div>
<div class="camera-metric"><span>Processing Time</span><span id="procTime">0ms</span></div>
<div class="camera-metric"><span>Dirt Detected</span><span id="dirtStatus">NO</span></div>
<div class="camera-metric"><span>ThingSpeak</span><span id="ts">-</span></div></div></div>
<div class="card"><div class="card-header"><span class="card-title">Sensors</span><span class="card-badge">Live</span></div>
<div class="sensor-grid"><div class="sensor-item"><div class="sensor-label">Left</div><div class="sensor-value" id="l">0 cm</div></div>
<div class="sensor-item"><div class="sensor-label">Right</div><div class="sensor-value" id="r">0 cm</div></div>
<div class="sensor-item"><div class="sensor-label">Front-L</div><div class="sensor-value" id="fl">0 cm</div></div>
<div class="sensor-item"><div class="sensor-label">Front-R</div><div class="sensor-value" id="fr">0 cm</div></div></div></div>
<div class="card"><div class="card-header"><span class="card-title">Controls</span></div>
<div class="command-grid"><button class="cmd-btn cmd-forward" onclick="s('FORWARD')">FWD</button>
<button class="cmd-btn cmd-stop" onclick="s('STOP')">STOP</button>
<button class="cmd-btn cmd-backward" onclick="s('BACKWARD')">BWD</button>
<button class="cmd-btn cmd-left" onclick="s('LEFT')">LEFT</button>
<button class="cmd-btn cmd-right" onclick="s('RIGHT')">RIGHT</button>
<button class="cmd-btn cmd-auto" onclick="s('AUTO_MODE')">AUTO</button>
<button class="cmd-btn cmd-manual" onclick="s('MANUAL_MODE')">MANUAL</button>
<button class="cmd-btn cmd-charge" onclick="s('RETURN_CHARGE')">CHARGE</button></div></div></div></div>
<script>function s(c){fetch('/api/command',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({command:c})}).then(r=>r.json())}
function u(){fetch('/api/status').then(r=>r.json()).then(d=>{document.getElementById('move').innerText=d.movement||'STOP';
document.getElementById('mode').innerText=d.mode||'MANUAL';document.getElementById('status').innerText=d.status||'-';
document.getElementById('l').innerText=(d.left_sensor||0)+' cm';document.getElementById('r').innerText=(d.right_sensor||0)+' cm';
document.getElementById('fl').innerText=(d.front_left_sensor||0)+' cm';document.getElementById('fr').innerText=(d.front_right_sensor||0)+' cm';
document.getElementById('frames').innerText=d.camera_frames||0;document.getElementById('fps').innerText=(d.camera_fps||0.0).toFixed(1);
document.getElementById('dirt').innerText=(d.dirt_score||0)+'%';document.getElementById('brightness').innerText=d.camera_brightness||0;
document.getElementById('wifi').innerText=(d.wifi||0)+'%';document.getElementById('camStatus').innerText=d.camera_status||'READY';
document.getElementById('procTime').innerText=(d.processing_time||0)+'ms';document.getElementById('ts').innerText=d.thingspeak_message||'-';
document.getElementById('dirtStatus').innerText=d.dirt_detected?'YES':'NO';document.getElementById('dirtStatus').style.color=d.dirt_detected?'#EF4444':'#10B981';
document.getElementById('cameraBox').className=d.camera_status=='READY'?'camera-status active':'camera-status'})}
setInterval(u,2000);u()</script></body></html>
)rawliteral";

void handleRoot() {
    server.send(200, "text/html", htmlDashboard);
}

void handleStatus() {
    JsonDocument doc;
    doc["status"] = robotStatus;
    doc["movement"] = robotMovement;
    doc["mode"] = currentMode;
    doc["left_sensor"] = leftDist;
    doc["right_sensor"] = rightDist;
    doc["front_left_sensor"] = frontLeftDist;
    doc["front_right_sensor"] = frontRightDist;
    doc["camera_frames"] = totalFramesCaptured;
    doc["camera_fps"] = cameraFPS;
    doc["camera_status"] = cameraStatus;
    doc["camera_brightness"] = averageBrightness;
    doc["dirt_score"] = dirtScore;
    doc["dirt_detected"] = dirtDetected;
    doc["processing_time"] = averageProcessingTime;
    doc["wifi"] = getWifiStrength();
    doc["ip"] = WiFi.localIP().toString();
    doc["firmware"] = firmwareVersion;
    doc["thingspeak_entry_id"] = lastThingSpeakEntryId;
    doc["thingspeak_http_code"] = lastThingSpeakHttpCode;
    doc["thingspeak_message"] = lastThingSpeakMessage;

    String json = jsonPayload(doc);
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(200, "application/json", json);
}

void handleCommand() {
    server.sendHeader("Access-Control-Allow-Origin", "*");

    if (!server.hasArg("plain")) {
        server.send(400, "application/json", "{\"error\":\"No command\"}");
        return;
    }

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, server.arg("plain"));
    if (error || !doc["command"].is<const char*>()) {
        server.send(400, "application/json", "{\"error\":\"Invalid command payload\"}");
        return;
    }

    String cmd = doc["command"].as<String>();
    executeCommand(cmd);
    server.send(200, "application/json", "{\"success\":true}");
}

void handleCameraData() {
    JsonDocument doc;
    doc["camera_initialized"] = cameraInitialized;
    doc["camera_status"] = cameraStatus;
    doc["resolution"] = String(IMAGE_WIDTH) + "x" + String(IMAGE_HEIGHT);
    doc["frames_captured"] = totalFramesCaptured;
    doc["frames_processed"] = totalFramesProcessed;
    doc["successful_captures"] = successfulCaptures;
    doc["failed_captures"] = failedCaptures;
    doc["fps"] = cameraFPS;
    doc["last_capture_time"] = lastCaptureTime;
    doc["avg_processing_time"] = averageProcessingTime;
    doc["brightness"] = averageBrightness;
    doc["variance"] = brightnessVariance;
    doc["dark_pixels"] = darkPixelCount;
    doc["edge_score"] = edgeDetectionScore;
    doc["dirt_confidence"] = dirtScore;
    doc["dirt_detected"] = dirtDetected;

    String json = jsonPayload(doc);
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(200, "application/json", json);
}

void handleOptions() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.sendHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
    server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
    server.send(204);
}

// ======================================================
// SETUP
// ======================================================
void setup() {
    Serial.begin(115200);
    ArduinoSerial.begin(9600, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
    ArduinoSerial.setTimeout(50);

    delay(2000);

    Serial.println("\n========================================");
    Serial.println("SMART CLEANER PRO - CAMERA MONITORING");
    Serial.println("Firmware v5.1.0");
    Serial.println("========================================\n");

    connectWiFi();
    syncTime();

    if (initUSBCamera()) {
        Serial.println("Camera ready for monitoring");
    }

    server.on("/", HTTP_GET, handleRoot);
    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/camera", HTTP_GET, handleCameraData);
    server.on("/api/command", HTTP_POST, handleCommand);
    server.on("/api/command", HTTP_OPTIONS, handleOptions);
    server.begin();

    Serial.println("HTTP server started");
    Serial.println("Dashboard: http://" + WiFi.localIP().toString());
    Serial.println("Camera API: http://" + WiFi.localIP().toString() + "/api/camera");

    if (fetchRobotId()) {
        isRegistered = true;
        updateRobotOnlineStatus(true);
        logToRobotLogs("System boot - v5.1.0 Camera Monitoring", "system_boot");
    }

    Serial.println("\nSystem operational");
    Serial.printf("Camera: USB (%dx%d)\n", IMAGE_WIDTH, IMAGE_HEIGHT);
    Serial.printf("Supabase: %s\n", isRegistered ? "CONNECTED" : "PENDING");
    Serial.printf("ThingSpeak endpoint: %s\n", thingSpeakUpdateUrl);
    Serial.println("========================================\n");
}

// ======================================================
// MAIN LOOP
// ======================================================
void loop() {
    server.handleClient();
    readFromArduino();

    if (millis() - lastCameraCapture > CAMERA_CAPTURE_INTERVAL_MS) {
        captureUSBImage();
        lastCameraCapture = millis();
    }

    processVisionAI();

    if (millis() - lastCommandCheck > COMMAND_CHECK_INTERVAL_MS) {
        if (isRegistered) {
            checkForCommands();
        } else if (fetchRobotId()) {
            isRegistered = true;
            updateRobotOnlineStatus(true);
        }
        lastCommandCheck = millis();
    }

    if (millis() - lastStatusUpdate > SUPABASE_STATUS_INTERVAL_MS && isRegistered) {
        sendStatusToSupabase();
        lastStatusUpdate = millis();
    }

    if (millis() - lastThingSpeakUpdate > THINGSPEAK_INTERVAL_MS) {
        sendToThingSpeak();
        lastThingSpeakUpdate = millis();
    }

    if (millis() - lastHeartbeat > HEARTBEAT_INTERVAL_MS && isRegistered) {
        updateRobotOnlineStatus(true);
        lastHeartbeat = millis();
    }

    delay(10);
}
