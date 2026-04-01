#pragma once

#include <stdint.h>
#include <stdbool.h>

// FIREBASE_PROJECT_ID and FIREBASE_API_KEY defined via CMake from .env

#define STRINGIFY(x) #x
#define FIREBASE_PROJECT_ID_STR STRINGIFY(FIREBASE_PROJECT_ID)
#define FIREBASE_API_KEY_STR STRINGIFY(FIREBASE_API_KEY)

// Base Firestore REST URL
#define FIRESTORE_BASE \
    "https://firestore.googleapis.com/v1/projects/" \
    FIREBASE_PROJECT_ID_STR "/databases/(default)/documents"

// Geofencing relay target (latest location per device)
#define FIREBASE_DEVICE_ID            "watch-001"
#define FIREBASE_GEOFENCE_COLLECTION  "geofenceLocations"

// ── Firestore helpers ─────────────────────────────────────────────────────────
void firebase_upload_vitals(int32_t hr, int32_t spo2);
void firebase_upload_fall(void);
void firebase_upload_location(double lat, double lng, double hdop, int sats);
void firebase_upsert_geofence_location(double lat, double lng, double hdop, int sats);

// Poll voiceMessages/default; if play_audio=true and a new message arrives,
// stream the audio URL to the configured audio output via audio_play_url().
void firebase_poll_voice(bool play_audio);
