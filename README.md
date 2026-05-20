# Smart Cleaner Pro ESP32-S3 firmware

This repository contains the ESP32-S3 firmware for the Smart Cleaner Pro
dashboard, Supabase integration, Arduino UART control, camera telemetry, and
ThingSpeak publishing.

## Why ThingSpeak was not receiving ESP32-S3 signals

The pasted firmware was sending updates to:

```text
https://thingspeak.mathworks.com/channels/3382151
```

That is the public dashboard/channel page, not the write endpoint. ThingSpeak
updates must go to:

```text
https://api.thingspeak.com/update
```

The old code also treated any HTTP 200 response as success. ThingSpeak returns
HTTP 200 with body `0` when it rejects an update, for example when the API key is
wrong or the channel is updated too quickly. The firmware now checks that the
response body is a positive entry id.

Another blocker was this guard:

```cpp
if (!hasArduinoData) return;
```

That made ThingSpeak publish nothing until the ESP32-S3 received UART sensor
data from the Arduino. The ESP32-S3 now publishes its cloud/WiFi telemetry even
if the Arduino has not sent data yet.

## Configure credentials

Secrets are intentionally not committed. Before flashing:

```bash
cp include/secrets.example.h include/secrets.h
```

Then edit `include/secrets.h` and set:

- WiFi SSID/password
- Supabase anon key
- ThingSpeak **write** API key
- Static IP settings

## Static dashboard IP

The firmware calls `WiFi.config(...)` before `WiFi.begin(...)`. The example IP
is:

```cpp
#define STATIC_LOCAL_IP IPAddress(192, 168, 1, 50)
#define STATIC_GATEWAY_IP IPAddress(192, 168, 1, 1)
```

Change these to match your router subnet. For the most reliable dashboard URL,
reserve the same IP for the ESP32-S3 MAC address in your router DHCP settings.

After flashing, open:

```text
http://192.168.1.50
```

or whatever `STATIC_LOCAL_IP` is set to.

## Build and upload

Install PlatformIO, then run:

```bash
pio run
pio run --target upload
pio device monitor
```

The serial monitor prints the dashboard URL, ThingSpeak update results, and
whether ThingSpeak returned a positive entry id.
