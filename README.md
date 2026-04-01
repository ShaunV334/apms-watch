# APMS Watch Firmware (ESP32)

Firmware for an assisted patient monitoring watch built on ESP-IDF.

This project runs on ESP32 and combines:
- Vital signs sensing (MAX30102 heart rate and SpO2)
- GPS location tracking over UART
- OLED status display (SSD1306 over I2C)
- Firebase Firestore telemetry uploads over Wi-Fi
- Voice message polling with audio playback pipeline (Bluetooth + SD audio path)

## Table of Contents
- [Project Overview](#project-overview)
- [Current Status](#current-status)
- [System Architecture](#system-architecture)
- [Hardware Requirements](#hardware-requirements)
- [Pin Configuration](#pin-configuration)
- [Software Requirements](#software-requirements)
- [Project Structure](#project-structure)
- [Configuration](#configuration)
- [Firebase Data Model](#firebase-data-model)
- [Build and Flash](#build-and-flash)
- [Runtime Behavior](#runtime-behavior)
- [Troubleshooting](#troubleshooting)
- [Security Notes](#security-notes)
- [License](#license)

## Project Overview
The firmware is designed as a multi-task FreeRTOS application with sensor acquisition, GPS parsing, display updates, cloud upload, and voice polling running concurrently.

Primary goals:
- Track heart rate and SpO2 from MAX30102
- Track device location and quality metrics (HDOP, satellites)
- Display live status on SSD1306
- Upload vitals, falls, and locations to Firestore
- Poll Firestore for remote voice messages and play audio when available

## Current Status
- MAX30102 sensing: enabled
- GPS parsing/upload: enabled
- OLED display: enabled
- Firestore upload: enabled
- Fall detection (MPU6050): currently disabled in main flow
- Bluetooth audio output: currently stubbed/disabled due to IRAM constraints in current build
- SD card mounting and file scan: enabled

## System Architecture
Core runtime tasks:
- sensor task: reads MAX30102 at approximately 10 Hz
- gps task: reads UART GPS stream and updates latest fix
- display task: refreshes OLED at 2 Hz
- upload task: uploads vitals/location every 10 seconds and fall events on trigger
- voice task: polls Firestore voice command document every 5 seconds

Network and time flow:
1. Connect to Wi-Fi (station mode)
2. Obtain DHCP lease
3. Synchronize time via SNTP
4. Use HTTPS requests to Firestore REST API

## Hardware Requirements
Required modules:
- ESP32 development board (target: esp32)
- MAX30102 pulse oximeter sensor
- SSD1306 I2C OLED display
- UART GPS module (NMEA output)
- MicroSD card module (SPI)

Optional modules:
- MPU6050 accelerometer/gyro (code exists, currently not active in app flow)
- Bluetooth speaker for A2DP playback path

## Pin Configuration
Default pin mapping from firmware:

| Function | GPIO |
|---|---:|
| I2C SDA | 21 |
| I2C SCL | 22 |
| GPS RX (ESP32 receives) | 16 |
| GPS TX (ESP32 transmits) | 17 |
| SD MOSI | 23 |
| SD MISO | 19 |
| SD CLK | 18 |
| SD CS | 5 |

## Software Requirements
- ESP-IDF 5.x (CMake-based ESP-IDF workflow)
- Python 3 (for tooling/scripts)
- Git

Managed component:
- MP3 decoder component from idf_component.yml:
  - https://github.com/chmorgan/esp-libhelix-mp3.git

## Project Structure
- CMakeLists.txt: root CMake and Firebase compile-time definition injection
- main/main.c: app entrypoint, task orchestration, Wi-Fi, NTP, peripherals
- main/sensors.c, main/sensors.h: MAX30102 and MPU6050 drivers/processing
- main/gps.c, main/gps.h: GPS parser and fix/state handling
- main/ssd1306.c, main/ssd1306.h: OLED framebuffer and drawing
- main/firebase.c, main/firebase.h: Firestore REST client and document operations
- main/audio.c, main/audio.h: Bluetooth/SD audio playback logic
- main/idf_component.yml: external managed components
- partitions.csv: partition layout
- AUDIO_TEST.md: audio test notes

## Configuration
### 1) Firebase credentials (.env)
Create a .env file in project root with:

```env
FIREBASE_PROJECT_ID=your-project-id
FIREBASE_API_KEY=your-web-api-key
WIFI_SSID=your-wifi-ssid
WIFI_PASS=your-wifi-password
```

These values are injected at build time through root CMake into compile definitions used by the Firebase and Wi-Fi modules.

### 2) Wi-Fi credentials
Wi-Fi credentials are sourced from .env at build time.

If WIFI_SSID is missing, the firmware logs an error and skips Wi-Fi initialization.

### 3) Bluetooth target MAC
If using Bluetooth audio output, set your speaker MAC in main/main.c:
- BT_SPEAKER_MAC

### 4) Optional config generator
A helper script exists:
- config_gen.py

It can generate main/config.h from .env, but current Firebase integration path is compile-definition based through CMake.

## Firebase Data Model
Firestore collections/documents used by firmware:

- vitals (collection, POST create)
  - heartRate (integer)
  - spo2 (integer)
  - timestamp (timestamp)

- falls (collection, POST create)
  - timestamp (timestamp)

- locations (collection, POST create)
  - latitude (double)
  - longitude (double)
  - hdop (double)
  - satellites (integer)
  - timestamp (timestamp)

- geofenceLocations/watch-001 (document, PATCH upsert)
  - deviceId (string)
  - location (geoPoint)
  - latitude (double)
  - longitude (double)
  - hdop (double)
  - satellites (integer)
  - timestamp (timestamp)

- voiceMessages/default (document, GET/PATCH)
  - inbound fields expected:
    - messageId (string)
    - status (string, pending to trigger)
    - audioUrl (string)
  - firmware acknowledgement updates:
    - status (played or received_no_player)
    - lastHandledMessageId (string)

## Build and Flash
From project root:

```bash
idf.py set-target esp32
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

If target is already configured:

```bash
idf.py build flash monitor
```

## Runtime Behavior
At startup:
1. Initialize NVS and peripherals (I2C, UART, OLED, sensors)
2. Initialize audio subsystems (BT/SD path)
3. Start FreeRTOS tasks
4. Connect Wi-Fi and sync time
5. Begin periodic cloud updates and voice polling

Upload cadence:
- Vitals and location: every 10 seconds
- Voice polling: every 5 seconds

## Troubleshooting
- No I2C devices detected:
  - check power, grounding, pull-ups, and SDA/SCL wiring
- No GPS fix:
  - verify UART pin mapping and antenna visibility
- Firestore request failures:
  - verify .env values and internet connectivity
  - confirm Firestore API and rules are correctly configured
- No voice playback:
  - current build stubs Bluetooth output due to IRAM limits
  - verify SD initialization and file presence for SD playback testing

