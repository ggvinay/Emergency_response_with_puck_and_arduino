/* ============================================================================
 *  MKR WiFi 1010  -  Puck.js BLE Gateway to ThingsBoard
 * ----------------------------------------------------------------------------
 *  Role:   BLE Central (scanner) + WiFi MQTT publisher
 *
 *  What it does
 *  ------------
 *   1. Connects to WiFi.
 *   2. Connects to ThingsBoard (MQTT) using a Device Access Token.
 *   3. Continuously scans BLE advertisements.
 *   4. Looks for manufacturer-data packets sent by our Puck.js devices with
 *      the signature below. When one is seen with a NEW sequence number,
 *      publishes a telemetry JSON to ThingsBoard.
 *
 *  Manufacturer-data payload (6 bytes) produced by each Puck:
 *      [0..1]  Manufacturer ID   0xFFFF  (little-endian, test/reserved)
 *      [2]     Magic             0xBE    (our project marker)
 *      [3]     Puck ID           1..255  (unique per puck)
 *      [4]     Click count       1, 2, or 3  (single/double/triple)
 *      [5]     Sequence number   increments every button event (wraps)
 *
 *  Telemetry topic : v1/devices/me/telemetry
 *  Telemetry body  : {"puck_id":3,"clicks":2,"seq":17,"rssi":-58}
 *
 *  Hardcoded credentials - EDIT THE `CONFIG` SECTION BELOW before flashing.
 * ============================================================================
 */

#include <Arduino.h>
#include <SPI.h>
#include <ArduinoBLE.h>

// WiFi + MQTT + JSON are only needed for the full (ThingsBoard) build.
// The BLE-only test build omits them so the gateway can be bench-tested
// without network credentials.
#ifndef BLE_ONLY
#define BLE_ONLY 0
#endif

#if !BLE_ONLY
  #include <WiFiNINA.h>
  #include <ArduinoMqttClient.h>
  #include <ArduinoJson.h>
#endif

// ============================================================================
//  CONFIG  ---  EDIT THESE VALUES BEFORE FLASHING
// ============================================================================

// --- WiFi ---
static const char WIFI_SSID[]     = "YOUR_WIFI_SSID";
static const char WIFI_PASSWORD[] = "YOUR_WIFI_PASSWORD";

// --- ThingsBoard ---
// For ThingsBoard Cloud use "thingsboard.cloud".
// For a self-hosted server put its hostname/IP here.
static const char TB_HOST[]   = "thingsboard.cloud";
static const uint16_t TB_PORT = 1883;

// ThingsBoard device Access Token (MQTT username, password left empty)
static const char TB_ACCESS_TOKEN[] = "YOUR_TB_DEVICE_ACCESS_TOKEN";

// MQTT client id - any unique string is fine
static const char MQTT_CLIENT_ID[] = "mkr1010-puck-gateway";

// --- BLE payload signature (must match Puck.js firmware) ---
static const uint16_t PUCK_MFR_ID = 0xFFFF;  // manufacturer ID (LSB first)
static const uint8_t  PUCK_MAGIC  = 0xBE;    // byte 2
static const uint8_t  PUCK_PAYLOAD_LEN = 6;  // total mfr-data length

// Maximum number of pucks we track for sequence-deduplication
static const uint8_t MAX_PUCKS = 8;

// If we don't hear from a puck for this long, accept the next seq anyway
static const uint32_t SEQ_STALE_MS = 5UL * 60UL * 1000UL;  // 5 min

// ============================================================================
//  GLOBALS
// ============================================================================

#if !BLE_ONLY
WiFiClient     wifiClient;
MqttClient     mqtt(wifiClient);
#endif

struct PuckState {
    uint8_t  id;        // 0 == unused slot
    uint8_t  lastSeq;
    uint32_t lastMs;
};
static PuckState g_pucks[MAX_PUCKS];

#if ENABLE_SERIAL_DEBUG
  #define DBG(...)    Serial.print(__VA_ARGS__)
  #define DBGLN(...)  Serial.println(__VA_ARGS__)
  #define DBGF(...)   Serial.print(__VA_ARGS__)
#else
  #define DBG(...)
  #define DBGLN(...)
  #define DBGF(...)
#endif

#if !BLE_ONLY
// ============================================================================
//  WIFI
// ============================================================================

static void connectWiFi() {
    DBG("[WiFi] connecting to "); DBGLN(WIFI_SSID);

    // Check NINA module presence
    if (WiFi.status() == WL_NO_MODULE) {
        DBGLN("[WiFi] NINA module not detected - halting.");
        while (true) { delay(1000); }
    }

    uint8_t attempts = 0;
    while (WiFi.begin(WIFI_SSID, WIFI_PASSWORD) != WL_CONNECTED) {
        DBG(".");
        delay(3000);
        if (++attempts > 20) {
            DBGLN("\n[WiFi] failed - restarting attempt loop");
            attempts = 0;
        }
    }
    DBG("\n[WiFi] connected. IP=");
    DBGLN(WiFi.localIP());
}

// ============================================================================
//  MQTT
// ============================================================================

static void connectMqtt() {
    // ThingsBoard uses access token as MQTT username, blank password.
    mqtt.setId(MQTT_CLIENT_ID);
    mqtt.setUsernamePassword(TB_ACCESS_TOKEN, "");

    DBG("[MQTT] connecting to "); DBG(TB_HOST); DBG(":"); DBGLN(TB_PORT);

    while (!mqtt.connect(TB_HOST, TB_PORT)) {
        DBG("[MQTT] connect failed, err=");
        DBGLN(mqtt.connectError());
        delay(2000);
    }
    DBGLN("[MQTT] connected.");
}

static void ensureConnectivity() {
    if (WiFi.status() != WL_CONNECTED) {
        DBGLN("[WiFi] lost - reconnecting.");
        WiFi.disconnect();
        connectWiFi();
    }
    if (!mqtt.connected()) {
        DBGLN("[MQTT] lost - reconnecting.");
        connectMqtt();
    }
}
#endif  // !BLE_ONLY

// ============================================================================
//  BLE
// ============================================================================

static void startBle() {
    DBGLN("[BLE] initializing...");
    // ArduinoBLE on NINA: BLE.begin() returns 1 on success.
    while (!BLE.begin()) {
        DBGLN("[BLE] begin failed - retry.");
        delay(1000);
    }
    // Enable scanning with duplicate packets reported (we need every advert
    // so we can react quickly to new sequence numbers).
    BLE.scan(true);  // 'withDuplicates' = true
    DBGLN("[BLE] scanning with duplicates.");
}

// Find or allocate a slot for this puck ID. Returns nullptr if table full.
static PuckState* findOrAlloc(uint8_t puckId) {
    PuckState* empty = nullptr;
    for (uint8_t i = 0; i < MAX_PUCKS; ++i) {
        if (g_pucks[i].id == puckId) return &g_pucks[i];
        if (g_pucks[i].id == 0 && empty == nullptr) empty = &g_pucks[i];
    }
    if (empty) {
        empty->id = puckId;
        empty->lastSeq = 0;
        empty->lastMs  = 0;
    }
    return empty;
}

// ============================================================================
//  TELEMETRY
// ============================================================================

static void publishTelemetry(uint8_t puckId, uint8_t clicks,
                             uint8_t seq, int rssi) {
#if BLE_ONLY
    // In BLE-only test mode we don't publish to ThingsBoard - the serial
    // log in handleDiscovered() is the proof the link works.
    (void)puckId; (void)clicks; (void)seq; (void)rssi;
#else
    JsonDocument doc;  // ArduinoJson v7 - no size template needed
    doc["puck_id"] = puckId;
    doc["clicks"]  = clicks;
    doc["seq"]     = seq;
    doc["rssi"]    = rssi;

    char payload[128];
    size_t n = serializeJson(doc, payload, sizeof(payload));

    const char* topic = "v1/devices/me/telemetry";
    mqtt.beginMessage(topic);
    mqtt.write((const uint8_t*)payload, n);
    mqtt.endMessage();

    DBG("[TB] "); DBG(topic); DBG(" -> "); DBGLN(payload);
#endif
}

// ============================================================================
//  ADVERT HANDLING
// ============================================================================

// Parse a single discovered BLE peripheral. Returns true if it matched our
// schema and produced a new event (was published).
static bool handleDiscovered(BLEDevice& dev) {
    if (!dev.hasManufacturerData()) return false;

    int len = dev.manufacturerDataLength();
    if (len != PUCK_PAYLOAD_LEN) return false;

    uint8_t buf[PUCK_PAYLOAD_LEN];
    if (!dev.manufacturerData(buf, sizeof(buf))) return false;

    // Bytes 0..1 are the manufacturer ID, little-endian.
    uint16_t mfrId = (uint16_t)buf[0] | ((uint16_t)buf[1] << 8);
    if (mfrId != PUCK_MFR_ID) return false;
    if (buf[2] != PUCK_MAGIC) return false;

    uint8_t puckId = buf[3];
    uint8_t clicks = buf[4];
    uint8_t seq    = buf[5];
    int     rssi   = dev.rssi();

    if (puckId == 0 || clicks < 1 || clicks > 3) return false;

    PuckState* st = findOrAlloc(puckId);
    if (!st) {
        DBG("[BLE] puck table full, ignoring id=");
        DBGLN(puckId);
        return false;
    }

    uint32_t now = millis();
    bool stale = (st->lastMs == 0) || ((now - st->lastMs) > SEQ_STALE_MS);
    if (!stale && seq == st->lastSeq) {
        // Same event still being advertised - ignore duplicate.
        return false;
    }

    st->lastSeq = seq;
    st->lastMs  = now;

    DBG("[BLE] puck=");  DBG(puckId);
    DBG(" clicks=");     DBG(clicks);
    DBG(" seq=");        DBG(seq);
    DBG(" rssi=");       DBGLN(rssi);

    publishTelemetry(puckId, clicks, seq, rssi);
    return true;
}

// ============================================================================
//  ARDUINO
// ============================================================================

void setup() {
#if ENABLE_SERIAL_DEBUG
    Serial.begin(115200);
    // Wait up to ~3 s for USB serial, but don't block forever if unplugged.
    uint32_t t0 = millis();
    while (!Serial && (millis() - t0) < 3000) { delay(10); }
#endif
#if BLE_ONLY
    DBGLN("\n=== MKR1010 Puck Gateway (BLE-ONLY TEST MODE) ===");
#else
    DBGLN("\n=== MKR1010 Puck Gateway ===");
#endif

    for (uint8_t i = 0; i < MAX_PUCKS; ++i) g_pucks[i] = {0, 0, 0};

#if !BLE_ONLY
    connectWiFi();
    connectMqtt();
#endif
    startBle();
}

void loop() {
#if !BLE_ONLY
    // Keep MQTT alive and service any incoming control messages.
    mqtt.poll();
#endif

    // Drain all pending BLE adverts this tick.
    BLEDevice dev = BLE.available();
    while (dev) {
        handleDiscovered(dev);
        dev = BLE.available();
    }

#if !BLE_ONLY
    // Periodically make sure WiFi + MQTT are still up.
    static uint32_t lastCheck = 0;
    uint32_t now = millis();
    if (now - lastCheck > 5000) {
        lastCheck = now;
        ensureConnectivity();
    }
#endif
}


// #include <ArduinoBLE.h>

// void setup() {
//   Serial.begin(115200);
//   delay(3000);

//   Serial.println("Starting BLE...");

//   if (!BLE.begin()) {
//     Serial.println("BLE.begin failed");
//     while (1);
//   }

//   Serial.println("BLE OK");
//   BLE.scan();
// }

// void loop() {
//   BLEDevice dev = BLE.available();
//   if (dev) {
//     Serial.print("Found: ");
//     Serial.println(dev.address());
//   }
// }