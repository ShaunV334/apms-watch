#pragma once

#include <stdint.h>
#include <stdbool.h>

// Initialise Bluetooth A2DP source and connect to a speaker MAC.
// speaker_mac format: "AA:BB:CC:DD:EE:FF"
// Returns true if Bluetooth stack init succeeded.
bool audio_bt_init(const char *speaker_mac);

// Mount the SD card over SPI.
// Returns true on success.
bool audio_sd_init(int mosi, int miso, int clk, int cs);

// Stream the audio at the given HTTPS URL to the active audio output.
// Supports raw 16-bit PCM and simple WAV files (44-byte header stripped).
// Returns true if the stream completed without error.
bool audio_play_url(const char *url);

// Play a file from the SD card (path relative to /sdcard, e.g. "/test.wav").
// Supported: .wav/.pcm/.raw and .mp3 when decoder component is present.
// Returns true on success.
bool audio_play_sd(const char *path);

// Find and play the first supported audio file on SD card.
// Supported extensions: .wav, .mp3, .pcm, .raw (case-insensitive).
// Returns true if a supported file is found and playback starts.
bool audio_play_sd_first_playable(void);

// Play a sine wave tone (for testing speakers).
// freq_hz: frequency in Hz (e.g., 440 for A4)
// duration_ms: how long to play in milliseconds
void audio_play_tone(int freq_hz, int duration_ms);
