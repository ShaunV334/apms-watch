# MAX98357A Audio Test Guide

## Current Setup
- **I2S Amplifier**: MAX98357A (BCLK=26, LRCK=25, DOUT=27)
- **Sample Rate**: 16 kHz (mono, 16-bit)
- **Audio Enabled**: Yes (`ENABLE_I2S_AUDIO = 1` in main.c:44)
- **Memory Usage**: ~52 KB (safe for standard ESP32)

## Test Options

### Option 1: Firebase Voice Messages (Setup Required)
The firmware polls `voiceMessages/default` every 5 seconds. To test:
1. Set up Firebase Firestore with your project
2. Add a document at `voiceMessages/default`:
   ```json
   {
     "fields": {
       "messageId": {"stringValue": "test-1"},
       "status": {"stringValue": "pending"},
       "audioUrl": {"stringValue": "https://your-audio-url.wav"}
     }
   }
   ```
3. The watch will detect and play it

### Option 2: Direct Test with Public Radio Stream
Modify `main.c` to add a direct audio test in `app_main()`:

**Add after `audio_i2s_init()` (around line 446):**
```c
// TEST: Stream radio for 15 seconds
ESP_LOGI(TAG, "Starting audio test...");
audio_play_url("https://stream.radiofrance.fr/franceinter/franceinter_lofi.m3u8");
vTaskDelay(pdMS_TO_TICKS(15000));
```

**Or use a direct WAV/MP3 HTTP stream:**
```c
audio_play_url("https://www.soundhelix.com/examples/mp3/SoundHelix-Song-1.mp3");
```

### Option 3: SD Card Test
If you have an SD card with a WAV file:
```c
audio_sd_init(SD_MOSI_PIN, SD_MISO_PIN, SD_CLK_PIN, SD_CS_PIN);
audio_play_sd("/test.wav");
```

## Supported Formats
- **Raw 16-bit PCM** (headerless)
- **WAV files** (44-byte header auto-skipped)
- **Streamed via HTTPS** (HTTP URLs auto-upgraded to HTTPS)

## Monitoring
Watch the ESP32 console logs:
```
[audio] I2S ready (BCK=26 WS=25 DOUT=27)
[audio] Streaming: https://example.com/audio.wav
[audio] Stream finished
```

## Troubleshooting
- **No sound**: Check speaker polarity and 3.3V power to MAX98357A
- **Distorted audio**: Lower volume on source or check sample rate matches
- **HTTP timeout**: Use smaller files or test with local WiFi first
- **Memory errors**: If buffer allocation fails, DMA_BUF_COUNT can be reduced to 8
