# MKR WiFi 1010 + Puck.js -> ThingsBoard

A small PlatformIO project that turns an **Arduino MKR WiFi 1010** into a BLE
gateway for **Puck.js** button-clickers. Every single / double / triple click
on any Puck is captured by the MKR and forwarded to **ThingsBoard** over MQTT.

```
   [ Puck #1 ] --\
   [ Puck #2 ] ---\       BLE adv                         WiFi + MQTT
   [ Puck #3 ] ----)---->  scan  ---->  [ MKR WiFi 1010 ]  ---->  ThingsBoard
   [ Puck #N ] ---/
```

## Repository layout

```
MKB_master_puck_slave/
├── platformio.ini         PlatformIO build config (mkrwifi1010)
├── src/
│   └── main.cpp           MKR1010 firmware (BLE central + MQTT publisher)
├── puckjs/
│   └── puck_firmware.js   Espruino JS firmware for each Puck.js
└── README.md              (this file)
```

## How it works

### BLE link (Puck -> MKR)

Pucks do **not** open BLE connections. Instead, each puck broadcasts a short
manufacturer-data packet whenever its button is clicked. This lets one MKR
track many pucks simultaneously without running out of BLE connection slots.

Packet layout (6 bytes total):

| Bytes | Field             | Value                                      |
|-------|-------------------|--------------------------------------------|
| 0..1  | Manufacturer ID   | `0xFFFF` (little-endian, test/reserved)    |
| 2     | Magic             | `0xBE` (our project marker)                |
| 3     | Puck ID           | `1..255` (edit `PUCK_ID` per device)       |
| 4     | Click count       | `1`, `2`, or `3` (single/double/triple)    |
| 5     | Sequence number   | increments every event, wraps 0..255       |

The sequence number lets the MKR de-duplicate repeated advertising of the same
event.

### MQTT link (MKR -> ThingsBoard)

A single ThingsBoard device represents the gateway. Each event is published as
telemetry with the Puck ID as a field:

- Broker : `thingsboard.cloud` (or your self-hosted instance)
- Port   : `1883`
- User   : device **Access Token**
- Pass   : *(empty)*
- Topic  : `v1/devices/me/telemetry`
- Body   : `{"puck_id":3,"clicks":2,"seq":17,"rssi":-58}`

## Quick BLE-only smoke test (no WiFi, no ThingsBoard)

Before wiring the gateway up to ThingsBoard, confirm that the MKR can actually
see the Pucks. The project ships with a second PlatformIO environment called
`ble_only` that strips out WiFi and MQTT entirely, so you can run it with
nothing configured.

1. Flash a Puck with `puckjs/puck_firmware.js` (edit `PUCK_ID`), call `save()`.
2. Build and upload the BLE-only firmware to the MKR:
   ```bash
   pio run -e ble_only -t upload
   pio device monitor -e ble_only -b 115200
   ```
3. Press the Puck's button. Expected serial output:
   ```
   === MKR1010 Puck Gateway (BLE-ONLY TEST MODE) ===
   [BLE] scanning with duplicates.
   [BLE] puck=1 clicks=1 seq=1 rssi=-52
   [BLE] puck=1 clicks=2 seq=2 rssi=-51
   [BLE] puck=1 clicks=3 seq=3 rssi=-50
   ```
   A green LED on the Puck will blink once / twice / three times to confirm
   the click count it detected locally - that should match the `clicks=`
   value on the serial log.

Once that works, switch to the full build (`pio run -e mkrwifi1010 -t upload`)
after filling in the WiFi and ThingsBoard credentials below.

## Setup

### 1. ThingsBoard

1. In ThingsBoard, create one **Device** (e.g. `puck-gateway`).
2. Open the device, go to **Details -> Manage credentials**, copy the
   **Access Token**.
3. (Optional) Add telemetry keys `puck_id`, `clicks`, `seq`, `rssi` to a
   dashboard widget so you can see events in real time.

### 2. MKR WiFi 1010

1. Install PlatformIO (VS Code extension or the standalone `pio` CLI).
2. Open this folder as a PlatformIO project.
3. Edit the `CONFIG` block at the top of `src/main.cpp`:
   ```cpp
   static const char WIFI_SSID[]       = "...";
   static const char WIFI_PASSWORD[]   = "...";
   static const char TB_HOST[]         = "thingsboard.cloud";
   static const char TB_ACCESS_TOKEN[] = "...";
   ```
4. Connect the MKR board via USB and run:
   ```bash
   pio run -t upload
   pio device monitor -b 115200
   ```

On boot the serial log will show WiFi, MQTT and BLE initialisation, then lines
like:
```
[BLE] puck=2 clicks=3 seq=7 rssi=-54
[TB] v1/devices/me/telemetry -> {"puck_id":2,"clicks":3,"seq":7,"rssi":-54}
```

### 3. Puck.js devices

For each puck you want to deploy:

1. Open the [Espruino Web IDE](https://www.espruino.com/ide/) in Chrome/Edge.
2. Click the Bluetooth icon, select your Puck.js, connect.
3. Paste `puckjs/puck_firmware.js` into the right-hand editor.
4. **Change `var PUCK_ID = 1;`** to a unique value for that puck
   (e.g. `1`, `2`, `3`, `4`).
5. Click the "Send to Espruino" arrow (upload to RAM).
6. At the `>` prompt in the left pane, type `save()` so the firmware survives
   power-down.

LED conventions on the Puck:
- **Red** one long flash  -> firmware booted.
- **Blue** short flash    -> button press registered.
- **Green** blinks 1/2/3x -> click count committed (= single / double / triple).

## Tuning

- `CLICK_WINDOW_MS` (Puck.js) -- how long to wait after the last press before
  committing the click count. Default 350 ms. Increase for slower users.
- `ADV_INTERVAL_MS` (Puck.js) -- advertising interval. Lower = lower latency,
  more battery drain. Default 100 ms.
- `MAX_PUCKS` (MKR) -- sequence-dedup table size. Bump if you have more than 8.
- `SEQ_STALE_MS` (MKR) -- if a puck has been silent this long, accept its next
  advert regardless of sequence number. Default 5 min.

## Troubleshooting

| Symptom                                | Likely cause / fix                                                                 |
|----------------------------------------|------------------------------------------------------------------------------------|
| `[WiFi] NINA module not detected`      | NINA firmware too old -> flash via **WiFiNINA -> FirmwareUpdater** sketch.         |
| `[MQTT] connect failed, err=...`       | Wrong access token, wrong host, or outbound 1883 blocked.                          |
| Nothing in MQTT but pucks flash green  | Check the MKR is in BLE range; verify `PUCK_MFR_ID`/`PUCK_MAGIC` match both sides. |
| Gateway sees same event twice          | Sequence number lookup table full -> increase `MAX_PUCKS`.                         |
| Puck doesn't advertise after `save()`  | `NRF.setAdvertising` was called before `save()` -- re-upload and `save()` again.   |

## Notes on security

- The manufacturer id `0xFFFF` is fine for a lab project but should be
  replaced with a real company id if you publish this commercially.
- MQTT traffic is plain-text on port 1883. For production, switch to port
  `8883` and use TLS (`WiFiSSLClient` instead of `WiFiClient`, and the
  ThingsBoard server certificate).
