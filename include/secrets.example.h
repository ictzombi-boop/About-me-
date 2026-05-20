#pragma once

// Copy this file to include/secrets.h before flashing, then replace the values
// below with the real deployment credentials and network settings.

#define WIFI_SSID "Ads"
#define WIFI_PASSWORD "replace-with-wifi-password"

#define SUPABASE_URL "https://hdiqbfngevcpeylzwndq.supabase.co"
#define SUPABASE_ANON_KEY "replace-with-supabase-anon-key"
#define ROBOT_SERIAL_NUMBER "SMARTCLEANER001"

// This must be the ThingSpeak WRITE API key, not the read key.
#define THINGSPEAK_WRITE_API_KEY "replace-with-thingspeak-write-api-key"

// Static IP settings. These values must match your router subnet.
// Example: if your phone/router gateway is 192.168.1.1, keep this shape and
// reserve 192.168.1.50 for the ESP32-S3 in the router DHCP settings.
#define ENABLE_STATIC_IP true
#define STATIC_LOCAL_IP IPAddress(192, 168, 1, 50)
#define STATIC_GATEWAY_IP IPAddress(192, 168, 1, 1)
#define STATIC_SUBNET_MASK IPAddress(255, 255, 255, 0)
#define STATIC_PRIMARY_DNS IPAddress(8, 8, 8, 8)
#define STATIC_SECONDARY_DNS IPAddress(1, 1, 1, 1)
