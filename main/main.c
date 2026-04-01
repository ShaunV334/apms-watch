// ─────────────────────────────────────────────────────────────────────────────
// APMS Watch Firmware  –  ESP-IDF equivalent
// Sensors  +  Firestore  +  Voice (Bluetooth)  +  GPS  +  SD card
// ─────────────────────────────────────────────────────────────────────────────

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_netif.h"
#include "nvs_flash.h"

#include "driver/i2c.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"

#include "sensors.h"
#include "ssd1306.h"
#include "gps.h"
#include "firebase.h"
#include "audio.h"

// ── User configuration ────────────────────────────────────────────────────────
#ifndef WIFI_SSID
#define WIFI_SSID           ""
#endif

#ifndef WIFI_PASS
#define WIFI_PASS           ""
#endif

// Set 1 to request a Firebase Anonymous Auth token before each Firestore call
#define USE_FIREBASE_ANONYMOUS_AUTH  0

// Set 1 to enable Bluetooth audio streaming from voice message URL
#define ENABLE_BT_AUDIO              1

// Bluetooth speaker MAC for A2DP output
#define BT_SPEAKER_MAC               "AA:BB:CC:DD:EE:FF"

// ── Pin definitions ───────────────────────────────────────────────────────────
#define I2C_SDA_PIN     21
#define I2C_SCL_PIN     22
#define I2C_PORT        I2C_NUM_0
#define I2C_FREQ_HZ     100000
#define INIT_RETRIES    3

#define GPS_RX_PIN      16
#define GPS_TX_PIN      17
#define GPS_UART_NUM    UART_NUM_2
#define GPS_BAUD        9600

#define SD_MOSI_PIN     23
#define SD_MISO_PIN     19
#define SD_CLK_PIN      18
#define SD_CS_PIN        5

// ── Task stack sizes ──────────────────────────────────────────────────────────
#define SENSOR_TASK_STACK   4096
#define GPS_TASK_STACK      4096
#define DISPLAY_TASK_STACK  4096
#define UPLOAD_TASK_STACK   8192
#define VOICE_TASK_STACK    8192

// ── Upload interval ───────────────────────────────────────────────────────────
#define UPLOAD_INTERVAL_MS  10000

// ── MPU6050 fall detection tuning (LSB at ±2 g, 16384 LSB = 1 g) ────────────
#define FALL_FREEFALL_LSB   5734.0f   // ~0.35 g (more sensitive than 0.25 g)
#define FALL_IMPACT_LSB     29491.0f  // ~1.8 g  (more sensitive than 2.0 g)

static const char *TAG = "apms_main";

// ── WiFi event group ──────────────────────────────────────────────────────────
static EventGroupHandle_t s_wifi_eg;
#define WIFI_CONNECTED_BIT  BIT0
#define WIFI_FAIL_BIT       BIT1

static int s_retry_count = 0;
#define WIFI_MAX_RETRIES    10

// ── Shared state (protected by mutex) ─────────────────────────────────────────
SemaphoreHandle_t g_state_mutex;

volatile int32_t  g_hr        = 0;
volatile int32_t  g_spo2      = 0;
volatile int8_t   g_spo2_valid = 0;
volatile float    g_accel_mag = 0.0f;
volatile bool     g_fall      = false;

volatile double   g_lat       = 0.0;
volatile double   g_lng       = 0.0;
volatile double   g_hdop      = 99.0;
volatile int      g_sats      = 0;
volatile bool     g_gps_valid = false;

volatile bool     g_wifi_ok   = false;

// ── Time helper ───────────────────────────────────────────────────────────────
bool get_timestamp_rfc3339(char *buf, size_t len)
{
    time_t now = time(NULL);
    if (now < 1700000000) return false;
    struct tm ti;
    gmtime_r(&now, &ti);
    strftime(buf, len, "%Y-%m-%dT%H:%M:%SZ", &ti);
    return true;
}

// ── WiFi ──────────────────────────────────────────────────────────────────────
static void wifi_event_handler(void *arg, esp_event_base_t base,
                                int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        g_wifi_ok = false;
        if (s_retry_count < WIFI_MAX_RETRIES) {
            esp_wifi_connect();
            s_retry_count++;
            ESP_LOGI(TAG, "WiFi retry %d/%d", s_retry_count, WIFI_MAX_RETRIES);
        } else {
            xEventGroupSetBits(s_wifi_eg, WIFI_FAIL_BIT);
            ESP_LOGW(TAG, "WiFi max retries exceeded");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_retry_count = 0;
        g_wifi_ok = true;
        xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "WiFi connected! IP: " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

static void wifi_init(void)
{
    if (WIFI_SSID[0] == '\0') {
        ESP_LOGE(TAG, "WiFi credentials are missing. Set WIFI_SSID/WIFI_PASS in .env before building.");
        g_wifi_ok = false;
        return;
    }

    s_wifi_eg = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID,  &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT,   IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    wifi_config_t wc = {
        .sta = {
            .ssid     = WIFI_SSID,
            .password = WIFI_PASS,
            .pmf_cfg = {.capable = true, .required = false},
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());

    EventBits_t bits = xEventGroupWaitBits(s_wifi_eg,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE,
        pdMS_TO_TICKS(60000));  // 60s timeout for DHCP

    if (bits & WIFI_CONNECTED_BIT)
        ESP_LOGI(TAG, "WiFi connected!");
    else
        ESP_LOGW(TAG, "WiFi connection failed");
}

static void ntp_sync(void)
{
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.nist.gov");
    esp_sntp_init();

    time_t now = 0;
    int retries = 0;
    while (now < 1700000000 && retries < 20) {
        vTaskDelay(pdMS_TO_TICKS(500));
        now = time(NULL);
        retries++;
    }
    if (now >= 1700000000)
        ESP_LOGI(TAG, "Time synchronized");
    else
        ESP_LOGW(TAG, "NTP sync timed out");
}

// ── I2C init ──────────────────────────────────────────────────────────────────
static void i2c_master_init(void)
{
    i2c_config_t conf = {
        .mode             = I2C_MODE_MASTER,
        .sda_io_num       = I2C_SDA_PIN,
        .scl_io_num       = I2C_SCL_PIN,
        .sda_pullup_en    = GPIO_PULLUP_ENABLE,
        .scl_pullup_en    = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_FREQ_HZ,
    };
    ESP_ERROR_CHECK(i2c_param_config(I2C_PORT, &conf));
    ESP_ERROR_CHECK(i2c_driver_install(I2C_PORT, I2C_MODE_MASTER, 0, 0, 0));
}

static bool i2c_probe_addr(uint8_t addr)
{
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (addr << 1) | I2C_MASTER_WRITE, true);
    i2c_master_stop(cmd);
    esp_err_t err = i2c_master_cmd_begin(I2C_PORT, cmd, pdMS_TO_TICKS(20));
    i2c_cmd_link_delete(cmd);
    return err == ESP_OK;
}

static void i2c_scan_bus(void)
{
    ESP_LOGI(TAG, "I2C scan on SDA=%d SCL=%d @%d Hz", I2C_SDA_PIN, I2C_SCL_PIN, I2C_FREQ_HZ);
    int found = 0;
    for (uint8_t addr = 1; addr < 0x7F; addr++) {
        if (!i2c_probe_addr(addr)) continue;
        ESP_LOGI(TAG, "I2C device found at 0x%02X", addr);
        found++;
    }
    if (found == 0) {
        ESP_LOGE(TAG, "No I2C devices found. Check wiring/power/pull-ups.");
    }
}

// ── GPS UART init ─────────────────────────────────────────────────────────────
static void gps_uart_init(void)
{
    uart_config_t uc = {
        .baud_rate  = GPS_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
    };
    ESP_ERROR_CHECK(uart_param_config(GPS_UART_NUM, &uc));
    ESP_ERROR_CHECK(uart_set_pin(GPS_UART_NUM,
        GPS_TX_PIN, GPS_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(GPS_UART_NUM, 1024, 0, 0, NULL, 0));
}

// ── FreeRTOS tasks ────────────────────────────────────────────────────────────

// Free-fall + impact detection (MPU6050 disabled for now).
// Reads MAX30102 at ~10 Hz.
static void sensor_task(void *arg)
{
    for (;;) {
        int32_t hr, spo2;
        int8_t  hr_valid, spo2_valid;
        max30102_read(&spo2, &spo2_valid, &hr, &hr_valid);

        // MPU6050 disabled - fall detection not available
        // int16_t ax, ay, az;
        // mpu6050_read_accel(&ax, &ay, &az);
        // float mag = sqrtf((float)ax*ax + (float)ay*ay + (float)az*az);
        float mag = 0.0f;  // Placeholder

        // At rest, mag ≈ 16384 (1 g at ±2 g range).
        // Free-fall drives mag toward 0; landing causes an impact spike.
        static bool s_freefall = false;
        // Fall detection disabled
        // if (mag < FALL_FREEFALL_LSB)                 // < ~0.35 g → free-fall
        //     s_freefall = true;
        // bool fell = s_freefall && (mag > FALL_IMPACT_LSB);  // impact after free-fall
        // if (fell) s_freefall = false;
        bool fell = false;

        xSemaphoreTake(g_state_mutex, portMAX_DELAY);
        if (hr_valid)   g_hr   = hr;
        if (spo2_valid) { g_spo2 = spo2; g_spo2_valid = 1; }
        g_accel_mag = mag;
        g_fall = fell;
        xSemaphoreGive(g_state_mutex);

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

// Reads GPS UART at 10 Hz.
static void gps_task(void *arg)
{
    uint8_t buf[256];
    static int loops_without_data = 0;
    for (;;) {
        int len = uart_read_bytes(GPS_UART_NUM, buf, sizeof(buf) - 1,
                                  pdMS_TO_TICKS(100));
        if (len > 0) {
            loops_without_data = 0;
            buf[len] = '\0';
            ESP_LOGD(TAG, "GPS UART: %d bytes", len);
            gps_feed((const char *)buf, len);

            gps_data_t d;
            if (gps_get_fix(&d)) {
                xSemaphoreTake(g_state_mutex, portMAX_DELAY);
                g_lat       = d.lat;
                g_lng       = d.lng;
                g_hdop      = d.hdop;
                g_sats      = d.satellites;
                g_gps_valid = d.valid;
                xSemaphoreGive(g_state_mutex);
            }
        } else {
            loops_without_data++;
            if (loops_without_data % 100 == 0) {  // Log every 10 seconds
                ESP_LOGW(TAG, "GPS: No data for %d sec", loops_without_data / 10);
            }
        }
    }
}

// Refreshes OLED at 2 Hz.
static void display_task(void *arg)
{
    char line[32];
    for (;;) {
        xSemaphoreTake(g_state_mutex, portMAX_DELAY);
        int32_t  hr        = g_hr;
        int32_t  spo2      = g_spo2;
        float    acc       = g_accel_mag;
        bool     fall      = g_fall;
        bool     gps_valid = g_gps_valid;
        int      sats      = g_sats;
        double   hdop      = g_hdop;
        bool     wifi      = g_wifi_ok;
        xSemaphoreGive(g_state_mutex);

        // Get GPS debug stats
        gps_debug_t gps_dbg;
        gps_get_debug(&gps_dbg);

        ssd1306_clear();

        snprintf(line, sizeof(line), "HR:   %ld bpm", (long)hr);
        ssd1306_draw_string(0, 0, line);

        snprintf(line, sizeof(line), "SpO2: %ld%%", (long)spo2);
        ssd1306_draw_string(0, 10, line);

        snprintf(line, sizeof(line), "ACC:  %d", (int)acc);
        ssd1306_draw_string(0, 20, line);

        // GPS status line
        snprintf(line, sizeof(line), "GPS: %s %d sat",
                 gps_valid ? "FIX" : "---", sats);
        ssd1306_draw_string(0, 30, line);

        // GPS debug line: sentences / checksum errors
        snprintf(line, sizeof(line), "Rx:%d Err:%d Fix:%d",
                 gps_dbg.sentences_received,
                 gps_dbg.checksum_errors,
                 gps_dbg.valid_fixes);
        ssd1306_draw_string(0, 40, line);

        // WiFi status
        snprintf(line, sizeof(line), "WiFi: %s", wifi ? "OK" : "NC");
        ssd1306_draw_string(0, 50, line);

        if (fall)
            ssd1306_draw_string(0, 54, "!! FALL !!");

        ssd1306_flush();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

// Uploads vitals + location to Firestore every UPLOAD_INTERVAL_MS.
// Also handles fall event uploads immediately when fall is detected.
static void upload_task(void *arg)
{
    bool last_fall = false;

    for (;;) {
        xSemaphoreTake(g_state_mutex, portMAX_DELAY);
        int32_t  hr        = g_hr;
        int32_t  spo2      = g_spo2;
        bool     fall      = g_fall;
        bool     gps_valid = g_gps_valid;
        double   lat       = g_lat;
        double   lng       = g_lng;
        double   hdop      = g_hdop;
        int      sats      = g_sats;
        xSemaphoreGive(g_state_mutex);

        if (!g_wifi_ok) {
            vTaskDelay(pdMS_TO_TICKS(UPLOAD_INTERVAL_MS));
            continue;
        }

        firebase_upload_vitals(hr, spo2);

        if (gps_valid) {
            firebase_upload_location(lat, lng, hdop, sats);
            firebase_upsert_geofence_location(lat, lng, hdop, sats);
        }

        if (fall && !last_fall)
            firebase_upload_fall();

        last_fall = fall;
        vTaskDelay(pdMS_TO_TICKS(UPLOAD_INTERVAL_MS));
    }
}

// Polls voiceMessages/default every 5 s and plays new audio if ENABLE_BT_AUDIO.
static void voice_task(void *arg)
{
    for (;;) {
        if (g_wifi_ok)
            firebase_poll_voice(ENABLE_BT_AUDIO);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

// ── app_main ──────────────────────────────────────────────────────────────────
void app_main(void)
{
    ESP_LOGI(TAG, "APMS Watch starting…");

    // Enable debug logging for diagnostics
    esp_log_level_set("wifi", ESP_LOG_DEBUG);
    esp_log_level_set("esp_netif_lwip", ESP_LOG_DEBUG);
    esp_log_level_set("gps", ESP_LOG_DEBUG);

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    g_state_mutex = xSemaphoreCreateMutex();

    // Peripheral init
    i2c_master_init();
    i2c_scan_bus();
    gps_uart_init();
    ESP_LOGI(TAG, "GPS UART initialized: RX=%d TX=%d baud=%d",
             GPS_RX_PIN, GPS_TX_PIN, GPS_BAUD);

    // Sensor init
    bool oled_ok = false;
    for (int i = 0; i < INIT_RETRIES && !oled_ok; i++) {
        oled_ok = ssd1306_init(I2C_PORT);
        if (!oled_ok) vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (oled_ok) {
        ssd1306_clear();
        ssd1306_draw_string(0, 0, "APMS BOOT");
        ssd1306_draw_string(0, 10, "Init sensors...");
        ssd1306_flush();
    }

    bool max_ok = false;
    for (int i = 0; i < INIT_RETRIES && !max_ok; i++) {
        max_ok = max30102_init(I2C_PORT);
        if (!max_ok) vTaskDelay(pdMS_TO_TICKS(50));
    }

    // MPU6050 disabled for now
    bool mpu_ok = true;  // Skip initialization
    // for (int i = 0; i < INIT_RETRIES && !mpu_ok; i++) {
    //     mpu_ok = mpu6050_init(I2C_PORT);
    //     if (!mpu_ok) vTaskDelay(pdMS_TO_TICKS(50));
    // }

    if (!oled_ok) {
        ESP_LOGE(TAG, "SSD1306 init failed after %d attempts", INIT_RETRIES);
    }
    if (!max_ok) {
        ESP_LOGE(TAG, "MAX30102 init failed after %d attempts", INIT_RETRIES);
    }
    if (!mpu_ok) {
        ESP_LOGE(TAG, "MPU6050 init failed after %d attempts", INIT_RETRIES);
    }

    ESP_LOGI(TAG, "Init status: OLED=%s MAX30102=%s MPU6050=%s",
             ssd1306_is_ready() ? "OK" : "FAIL",
             max30102_is_ready() ? "OK" : "FAIL",
             true ? "DISABLED" : "DISABLED");

    // Bluetooth + SD (audio path)
    if (!audio_bt_init(BT_SPEAKER_MAC)) {
        ESP_LOGW(TAG, "Bluetooth audio init failed; voice playback disabled");
    }
    if (audio_sd_init(SD_MOSI_PIN, SD_MISO_PIN, SD_CLK_PIN, SD_CS_PIN)) {
        if (!audio_play_sd_first_playable()) {
            ESP_LOGW(TAG, "No playable audio file found on SD");
        }
    } else {
        ESP_LOGW(TAG, "SD init failed; startup audio skipped");
    }

    // Tasks
    xTaskCreate(sensor_task,  "sensor",  SENSOR_TASK_STACK,  NULL, 5, NULL);
    xTaskCreate(gps_task,     "gps",     GPS_TASK_STACK,     NULL, 4, NULL);
    xTaskCreate(display_task, "display", DISPLAY_TASK_STACK, NULL, 3, NULL);
    xTaskCreate(upload_task,  "upload",  UPLOAD_TASK_STACK,  NULL, 2, NULL);
    xTaskCreate(voice_task,   "voice",   VOICE_TASK_STACK,   NULL, 2, NULL);

    // Network (run after local UI/sensor tasks are alive)
    wifi_init();
    if (g_wifi_ok) ntp_sync();

    ESP_LOGI(TAG, "All tasks started");
}
