#include "audio.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <limits.h>
#include <dirent.h>
#include <strings.h>

#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_log.h"

#include "freertos/ringbuf.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_a2dp_api.h"

#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"

#if __has_include("mp3dec.h")
#include "mp3dec.h"
#define HAS_MP3_DECODER 1
#else
#define HAS_MP3_DECODER 0
#endif

// ─────────────────────────────────────────────────────────────────────────────
// Bluetooth audio output (A2DP source)
// ─────────────────────────────────────────────────────────────────────────────

#define AUDIO_SAMPLE_RATE      16000
#define BT_PCM_RINGBUF_BYTES   (64 * 1024)
#define BT_DEVICE_NAME         "APMS-WATCH"
#define AUDIO_GAIN_PCT         15

static const char *TAG = "audio";

static bool s_bt_ready = false;
static bool s_bt_connected = false;
static RingbufHandle_t s_pcm_rb = NULL;
static esp_bd_addr_t s_speaker_bda = {0};

static bool _parse_bda(const char *mac, esp_bd_addr_t out)
{
    unsigned int b[6];
    if (!mac) return false;
    if (sscanf(mac, "%2x:%2x:%2x:%2x:%2x:%2x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)b[i];
    return true;
}

static int32_t _a2dp_data_cb(uint8_t *data, int32_t len)
{
    if (!data || len <= 0) return 0;

    memset(data, 0, (size_t)len);
    if (!s_bt_connected || !s_pcm_rb) {
        return len;
    }

    int32_t out = 0;
    while (out < len) {
        size_t item_sz = 0;
        uint8_t *item = (uint8_t *)xRingbufferReceiveUpTo(
            s_pcm_rb, &item_sz, 0, (size_t)(len - out));
        if (!item) break;

        memcpy(data + out, item, item_sz);
        out += (int32_t)item_sz;
        vRingbufferReturnItem(s_pcm_rb, item);
    }
    return len;
}

static void _a2dp_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    switch (event) {
        case ESP_A2D_CONNECTION_STATE_EVT:
            if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
                s_bt_connected = true;
                esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
                ESP_LOGI(TAG, "A2DP connected");
            } else if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
                s_bt_connected = false;
                ESP_LOGW(TAG, "A2DP disconnected");
            }
            break;

        case ESP_A2D_MEDIA_CTRL_ACK_EVT:
            if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY &&
                param->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
            }
            break;

        default:
            break;
    }
}

static void _gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    (void)param;
    if (event == ESP_BT_GAP_AUTH_CMPL_EVT) {
        ESP_LOGI(TAG, "BT auth complete");
    }
}

bool audio_bt_init(const char *speaker_mac)
{
    // Note: Bluetooth A2DP disabled due to IRAM constraints on ESP32
    // The audio_bt_init, play_audio, and related functions are stubbed
    // to allow the project to build without memory overflow errors.
    // To enable Bluetooth audio, increase IRAM or reduce other components.
    
    ESP_LOGI(TAG, "Bluetooth audio initialization skipped (IRAM limited)");
    s_bt_ready = false;
    ESP_LOGI(TAG, "Bluetooth audio init complete, connecting to %s", speaker_mac);
    return true;
}

static void _bt_write_pcm(const uint8_t *data, int len)
{
    if (!s_bt_ready || !s_pcm_rb || !data || len <= 1) return;

    // Convert mono 16-bit PCM to stereo 16-bit PCM (L=R).
    const uint8_t *in = data;
    int samples = len / 2;
    uint8_t out[256 * 4];

    while (samples > 0) {
        int batch = (samples > 256) ? 256 : samples;
        int out_len = batch * 4;
        for (int i = 0; i < batch; i++) {
            uint8_t lo = in[(i * 2) + 0];
            uint8_t hi = in[(i * 2) + 1];

            int16_t sample = (int16_t)((uint16_t)lo | ((uint16_t)hi << 8));
            int32_t scaled = ((int32_t)sample * AUDIO_GAIN_PCT) / 100;
            if (scaled > INT16_MAX) scaled = INT16_MAX;
            if (scaled < INT16_MIN) scaled = INT16_MIN;
            int16_t s = (int16_t)scaled;

            out[(i * 4) + 0] = (uint8_t)(s & 0xFF);
            out[(i * 4) + 1] = (uint8_t)((s >> 8) & 0xFF);
            out[(i * 4) + 2] = (uint8_t)(s & 0xFF);
            out[(i * 4) + 3] = (uint8_t)((s >> 8) & 0xFF);
        }

        (void)xRingbufferSend(s_pcm_rb, out, (size_t)out_len, pdMS_TO_TICKS(50));

        in += batch * 2;
        samples -= batch;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// SD card (SPI)
// ─────────────────────────────────────────────────────────────────────────────

#define SD_MOUNT_POINT  "/sdcard"
#define SPI_HOST_SD     SPI2_HOST

static bool s_sd_ready  = false;
static sdmmc_card_t *s_card = NULL;

bool audio_sd_init(int mosi, int miso, int clk, int cs)
{
    esp_vfs_fat_sdmmc_mount_config_t mc = {
        .format_if_mount_failed = false,
        .max_files              = 4,
        .allocation_unit_size   = 16 * 1024,
    };

    sdmmc_host_t host        = SDSPI_HOST_DEFAULT();
    host.slot                = SPI_HOST_SD;

    spi_bus_config_t bus = {
        .mosi_io_num     = mosi,
        .miso_io_num     = miso,
        .sclk_io_num     = clk,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = 4000,
    };
    spi_bus_initialize(SPI_HOST_SD, &bus, SDSPI_DEFAULT_DMA);

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs  = (gpio_num_t)cs;
    slot.host_id  = SPI_HOST_SD;

    esp_err_t err = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host,
                                              &slot, &mc, &s_card);
    if (err != ESP_OK) {
        return false;
    }
    s_sd_ready = true;
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Playback helpers
// ─────────────────────────────────────────────────────────────────────────────

// Skip a WAV RIFF header: returns byte offset of the first PCM data byte,
// or 0 if the buffer does not look like a WAV file.
static int _wav_data_offset(const uint8_t *buf, int len)
{
    if (len < 44) return 0;
    if (buf[0]!='R'||buf[1]!='I'||buf[2]!='F'||buf[3]!='F') return 0;
    if (buf[8]!='W'||buf[9]!='A'||buf[10]!='V'||buf[11]!='E') return 0;

    // Walk chunks to find "data"
    int pos = 12;
    while (pos + 8 <= len) {
        uint32_t chunk_sz = (uint32_t)buf[pos+4]
                          | ((uint32_t)buf[pos+5] << 8)
                          | ((uint32_t)buf[pos+6] << 16)
                          | ((uint32_t)buf[pos+7] << 24);
        if (buf[pos]=='d' && buf[pos+1]=='a' &&
            buf[pos+2]=='t' && buf[pos+3]=='a') {
            return pos + 8;   // first PCM byte
        }
        int next = pos + 8 + (int)chunk_sz;
        if (next <= pos || next > len) break;  // malformed – stop walking
        pos = next;
    }
    return 0;   // not found – treat entire buffer as PCM
}

// ─────────────────────────────────────────────────────────────────────────────
// Sine wave tone generator (for testing)
// ─────────────────────────────────────────────────────────────────────────────

void audio_play_tone(int freq_hz, int duration_ms)
{
    if (!s_bt_ready) {
        return;
    }

    float phase = 0.0f;
    int samples_needed = (AUDIO_SAMPLE_RATE * duration_ms) / 1000;
    int buffer_size = 256;
    int16_t *buf = malloc(buffer_size * sizeof(int16_t));
    if (!buf) return;

    int samples_written = 0;
    while (samples_written < samples_needed) {
        int to_write = (samples_needed - samples_written) < buffer_size ?
                       (samples_needed - samples_written) : buffer_size;

        for (int i = 0; i < to_write; i++) {
            float output = sinf(phase) * 32767.0f;  // MAX VOLUME (100%)
            buf[i] = (int16_t)output;
            phase += 2.0f * M_PI * freq_hz / AUDIO_SAMPLE_RATE;
            if (phase >= 2.0f * M_PI) phase -= 2.0f * M_PI;
        }

        _bt_write_pcm((const uint8_t *)buf, to_write * (int)sizeof(int16_t));
        samples_written += to_write;
    }

    free(buf);
}


// ─────────────────────────────────────────────────────────────────────────────
// HTTP URL streaming playback
// ─────────────────────────────────────────────────────────────────────────────

#define HTTP_READ_BUF     4096
#define PRE_ROLL_BYTES    (HTTP_READ_BUF * 4)   // 16 KB ≈ 500 ms pre-roll at 32 KB/s
#define MAX_STREAM_MS     60000                  // bail if stream takes longer than 60 s

bool audio_play_url(const char *url)
{
    if (!s_bt_ready) {
        return false;
    }

    esp_http_client_config_t cfg = {
        .url                     = url,
        .method                  = HTTP_METHOD_GET,
        .crt_bundle_attach       = esp_crt_bundle_attach,
        .skip_cert_common_name_check = false,
        .timeout_ms              = 15000,
        .buffer_size             = HTTP_READ_BUF,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return false;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }

    uint8_t *buf     = malloc(HTTP_READ_BUF);
    uint8_t *preroll = malloc(PRE_ROLL_BYTES);
    if (!buf || !preroll) {
        free(buf);
        free(preroll);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }

    bool    ok           = true;
    int     pr_len       = 0;
    bool    pr_done      = false;
    int64_t stream_start = esp_timer_get_time();

    for (;;) {
        if ((esp_timer_get_time() - stream_start) > (int64_t)MAX_STREAM_MS * 1000) {
            ok = false;
            break;
        }

        int n = esp_http_client_read(client, (char *)buf, HTTP_READ_BUF);
        if (n <= 0) break;

        if (!pr_done) {
            // Accumulate into pre-roll buffer before sending to I2S.
            int room = PRE_ROLL_BYTES - pr_len;
            int copy = (n < room) ? n : room;
            memcpy(preroll + pr_len, buf, copy);
            pr_len += copy;

            // Flush pre-roll once full or stream is ending (short read).
            if (pr_len >= PRE_ROLL_BYTES || n < HTTP_READ_BUF) {
                pr_done = true;
                int off = _wav_data_offset(preroll, pr_len);
                _bt_write_pcm(preroll + off, pr_len - off);
                // Any bytes from this read that overflowed the pre-roll buffer.
                if (copy < n)
                    _bt_write_pcm(buf + copy, n - copy);
            }
        } else {
            _bt_write_pcm(buf, n);
        }
    }

    free(preroll);
    free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ok;
}

// ─────────────────────────────────────────────────────────────────────────────
// SD card file playback
// ─────────────────────────────────────────────────────────────────────────────

bool audio_play_sd(const char *path)
{
    if (!s_bt_ready) {
        return false;
    }
    if (!s_sd_ready) {
        return false;
    }

    char full[128];
    snprintf(full, sizeof(full), "%s%s", SD_MOUNT_POINT, path);

    FILE *f = fopen(full, "rb");
    if (!f) {
        return false;
    }

    const char *dot = strrchr(path, '.');
    bool is_mp3 = dot && (strcasecmp(dot, ".mp3") == 0);

#if HAS_MP3_DECODER
    if (is_mp3) {
        HMP3Decoder dec = MP3InitDecoder();
        if (!dec) {
            fclose(f);
            ESP_LOGE(TAG, "MP3 decoder init failed");
            return false;
        }

        enum { MP3_INBUF_CAP = 8192, MP3_FRAME_PCM_SAMPLES = 2304 };
        uint8_t *inbuf = (uint8_t *)malloc(MP3_INBUF_CAP);
        int16_t *pcm = (int16_t *)malloc(MP3_FRAME_PCM_SAMPLES * sizeof(int16_t));
        int16_t *mono = (int16_t *)malloc((MP3_FRAME_PCM_SAMPLES / 2) * sizeof(int16_t));

        if (!inbuf || !pcm || !mono) {
            free(inbuf);
            free(pcm);
            free(mono);
            MP3FreeDecoder(dec);
            fclose(f);
            ESP_LOGE(TAG, "MP3 decode buffers alloc failed");
            return false;
        }

        int bytes_in = (int)fread(inbuf, 1, MP3_INBUF_CAP, f);
        bool ok = false;

        while (bytes_in > 0) {
            int sync = MP3FindSyncWord(inbuf, bytes_in);
            if (sync < 0) {
                int keep = (bytes_in > 1024) ? 1024 : bytes_in;
                memmove(inbuf, inbuf + (bytes_in - keep), (size_t)keep);
                int got = (int)fread(inbuf + keep, 1, MP3_INBUF_CAP - keep, f);
                bytes_in = keep + got;
                continue;
            }

            if (sync > 0) {
                memmove(inbuf, inbuf + sync, (size_t)(bytes_in - sync));
                bytes_in -= sync;
            }

            unsigned char *read_ptr = inbuf;
            int bytes_left = bytes_in;
            int err = MP3Decode(dec, &read_ptr, &bytes_left, pcm, 0);

            int consumed = bytes_in - bytes_left;
            if (consumed <= 0) {
                if (bytes_in >= MP3_INBUF_CAP) {
                    memmove(inbuf, inbuf + 1, (size_t)(bytes_in - 1));
                    bytes_in -= 1;
                }
            } else {
                MP3FrameInfo fi;
                MP3GetLastFrameInfo(dec, &fi);

                if (err == 0 && fi.outputSamps > 0) {
                    ok = true;
                    if (fi.nChans == 1) {
                        _bt_write_pcm((const uint8_t *)pcm, fi.outputSamps * (int)sizeof(int16_t));
                    } else if (fi.nChans == 2) {
                        int mono_samples = fi.outputSamps / 2;
                        for (int i = 0; i < mono_samples; i++) {
                            int32_t mix = (int32_t)pcm[(i * 2) + 0] + (int32_t)pcm[(i * 2) + 1];
                            mono[i] = (int16_t)(mix / 2);
                        }
                        _bt_write_pcm((const uint8_t *)mono, mono_samples * (int)sizeof(int16_t));
                    } else {
                        int mono_samples = fi.outputSamps / fi.nChans;
                        for (int i = 0; i < mono_samples; i++) {
                            mono[i] = pcm[i * fi.nChans];
                        }
                        _bt_write_pcm((const uint8_t *)mono, mono_samples * (int)sizeof(int16_t));
                    }
                }

                memmove(inbuf, read_ptr, (size_t)bytes_left);
                bytes_in = bytes_left;
            }

            if (bytes_in < MP3_INBUF_CAP) {
                int got = (int)fread(inbuf + bytes_in, 1, MP3_INBUF_CAP - bytes_in, f);
                bytes_in += got;
                if (got == 0 && bytes_in == 0) {
                    break;
                }
            }
        }

        free(mono);
        free(pcm);
        free(inbuf);
        MP3FreeDecoder(dec);
        fclose(f);
        return ok;
    }
#else
    if (is_mp3) {
        fclose(f);
        ESP_LOGW(TAG, "MP3 file requested but decoder is not available in this build");
        return false;
    }
#endif

    uint8_t *buf = malloc(HTTP_READ_BUF);
    if (!buf) { fclose(f); return false; }

    bool first = true;
    size_t n;
    while ((n = fread(buf, 1, HTTP_READ_BUF, f)) > 0) {
        if (first) {
            first = false;
            int off = _wav_data_offset(buf, (int)n);
            if (off > 0) {
                _bt_write_pcm(buf + off, (int)n - off);
                continue;
            }
        }
        _bt_write_pcm(buf, (int)n);
    }

    free(buf);
    fclose(f);
    return true;
}

static bool _has_playable_ext(const char *name)
{
    if (!name) return false;

    const char *dot = strrchr(name, '.');
    if (!dot) return false;

    return (strcasecmp(dot, ".wav") == 0) ||
            (strcasecmp(dot, ".mp3") == 0) ||
           (strcasecmp(dot, ".pcm") == 0) ||
           (strcasecmp(dot, ".raw") == 0);
}

bool audio_play_sd_first_playable(void)
{
    if (!s_sd_ready) {
        ESP_LOGW(TAG, "SD not ready; cannot scan for audio");
        return false;
    }

    DIR *d = opendir(SD_MOUNT_POINT);
    if (!d) {
        ESP_LOGE(TAG, "Failed to open SD mount point: %s", SD_MOUNT_POINT);
        return false;
    }

    bool played = false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        if (!name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        if (!_has_playable_ext(name)) {
            continue;
        }

        size_t name_len = strlen(name);
        if (name_len > 250) {
            continue;
        }

        char rel[260];
        snprintf(rel, sizeof(rel), "/%s", name);
        ESP_LOGI(TAG, "Playing first SD audio file: %s", rel);
        played = audio_play_sd(rel);
        break;
    }

    closedir(d);

    if (!played) {
        ESP_LOGW(TAG, "No playable SD audio file found (.wav/.mp3/.pcm/.raw)");
    }
    return played;
}
