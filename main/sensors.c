#include "sensors.h"

#include <string.h>
#include <math.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// ─────────────────────────────────────────────────────────────────────────────
// I2C helpers
// ─────────────────────────────────────────────────────────────────────────────

static i2c_port_t s_i2c_port;
static const char *TAG = "sensors";
static bool s_max30102_ready = false;
static bool s_mpu6050_ready = false;

static esp_err_t i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_write_to_device(s_i2c_port, addr, buf, 2,
                                      pdMS_TO_TICKS(10));
}

static esp_err_t i2c_read_reg(uint8_t addr, uint8_t reg,
                               uint8_t *data, size_t len)
{
    return i2c_master_write_read_device(s_i2c_port, addr,
                                        &reg, 1, data, len,
                                        pdMS_TO_TICKS(10));
}

// ─────────────────────────────────────────────────────────────────────────────
// MAX30102 register map
// ─────────────────────────────────────────────────────────────────────────────

#define MAX30102_ADDR       0x57

#define REG_INT_STATUS1     0x00
#define REG_INT_STATUS2     0x01
#define REG_INT_ENABLE1     0x02
#define REG_INT_ENABLE2     0x03
#define REG_FIFO_WR_PTR     0x04
#define REG_OVF_COUNTER     0x05
#define REG_FIFO_RD_PTR     0x06
#define REG_FIFO_DATA       0x07
#define REG_FIFO_CONFIG     0x08
#define REG_MODE_CONFIG     0x09
#define REG_SPO2_CONFIG     0x0A
#define REG_LED1_PA         0x0C   // RED
#define REG_LED2_PA         0x0D   // IR
#define REG_PART_ID         0xFF

#define MODE_SPO2           0x03   // RED + IR
#define SAMPLE_RATE_100     0x01   // 100 sps
#define ADC_RNG_4096        0x01
#define PW_411US            0x03
#define FIFO_SAMPLE_AVG     4
#define MAX30102_PART_ID    0x15

// FIFO outputs are decimated by sample averaging: effective sample rate is SR / SMP_AVE.
#define MAX30102_FS_HZ      (100.0f / FIFO_SAMPLE_AVG)

// Algorithm window: 100 samples @ 100 sps = 1 second
#define AC_WIN  100

static int32_t  s_red_buf[AC_WIN];
static int32_t  s_ir_buf[AC_WIN];
static int       s_buf_idx = 0;
static int       s_buf_cnt = 0;

// Rolling results
static int32_t  s_hr   = 0;
static int32_t  s_spo2 = 0;
static int8_t   s_hr_valid   = 0;
static int8_t   s_spo2_valid = 0;

// ── init ──────────────────────────────────────────────────────────────────────
bool max30102_init(i2c_port_t port)
{
    s_i2c_port = port;
    s_max30102_ready = false;

    // Check part ID
    uint8_t id = 0;
    esp_err_t err = i2c_read_reg(MAX30102_ADDR, REG_PART_ID, &id, 1);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MAX30102 not reachable on I2C (err=0x%x)", err);
        return false;
    }
    if (id != MAX30102_PART_ID) {
        ESP_LOGW(TAG, "Unexpected MAX30102 PART_ID=0x%02x (expected 0x%02x)",
                 id, MAX30102_PART_ID);
    }

    // Reset
    err = i2c_write_reg(MAX30102_ADDR, REG_MODE_CONFIG, 0x40);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MAX30102 reset failed (err=0x%x)", err);
        return false;
    }
    // Wait for reset bit to clear (datasheet typical startup behavior).
    for (int i = 0; i < 20; i++) {
        uint8_t mode_cfg = 0;
        if (i2c_read_reg(MAX30102_ADDR, REG_MODE_CONFIG, &mode_cfg, 1) == ESP_OK &&
            (mode_cfg & 0x40) == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    // Clear FIFO pointers/counters for a known-good start.
    if (i2c_write_reg(MAX30102_ADDR, REG_FIFO_WR_PTR, 0x00) != ESP_OK ||
        i2c_write_reg(MAX30102_ADDR, REG_OVF_COUNTER, 0x00) != ESP_OK ||
        i2c_write_reg(MAX30102_ADDR, REG_FIFO_RD_PTR, 0x00) != ESP_OK) {
        ESP_LOGW(TAG, "MAX30102 FIFO pointer reset failed");
    }

    // FIFO: average 4 samples, enable rollover
    // SMP_AVE=4, FIFO_ROLLOVER_EN=1, A_FULL=15
    if (i2c_write_reg(MAX30102_ADDR, REG_FIFO_CONFIG,  0x5F) != ESP_OK) {
        ESP_LOGE(TAG, "MAX30102 FIFO config failed");
        return false;
    }
    // SpO2 mode, 100 sps, 411 µs pulse width, ADC range 4096
    if (i2c_write_reg(MAX30102_ADDR, REG_MODE_CONFIG,  MODE_SPO2) != ESP_OK ||
        i2c_write_reg(MAX30102_ADDR, REG_SPO2_CONFIG,
                      (ADC_RNG_4096 << 5) | (SAMPLE_RATE_100 << 2) | PW_411US) != ESP_OK) {
        ESP_LOGE(TAG, "MAX30102 mode/spo2 config failed");
        return false;
    }
    // Increase LED drive so the red pulse is visibly active during sampling.
    if (i2c_write_reg(MAX30102_ADDR, REG_LED1_PA, 0x6F) != ESP_OK ||
        i2c_write_reg(MAX30102_ADDR, REG_LED2_PA, 0x6F) != ESP_OK) {
        ESP_LOGE(TAG, "MAX30102 LED current config failed");
        return false;
    }

    uint8_t mode_rb = 0, led1_rb = 0, led2_rb = 0;
    if (i2c_read_reg(MAX30102_ADDR, REG_MODE_CONFIG, &mode_rb, 1) == ESP_OK &&
        i2c_read_reg(MAX30102_ADDR, REG_LED1_PA, &led1_rb, 1) == ESP_OK &&
        i2c_read_reg(MAX30102_ADDR, REG_LED2_PA, &led2_rb, 1) == ESP_OK) {
        ESP_LOGI(TAG, "MAX30102 cfg mode=0x%02x LED1=0x%02x LED2=0x%02x",
                 mode_rb, led1_rb, led2_rb);
    }

    s_buf_idx = 0;
    s_buf_cnt = 0;
    s_hr = 0;
    s_spo2 = 0;
    s_hr_valid = 0;
    s_spo2_valid = 0;
    s_max30102_ready = true;
    ESP_LOGI(TAG, "MAX30102 initialized (PART_ID=0x%02x)", id);
    return true;
}

bool max30102_is_ready(void)
{
    return s_max30102_ready;
}

// ── FIFO read + algorithm ─────────────────────────────────────────────────────
static void _calc_hr_spo2(void)
{
    if (s_buf_cnt < AC_WIN) return;

    int start = (s_buf_cnt < AC_WIN) ? 0 : s_buf_idx;

    // DC offsets (mean)
    int64_t sum_r = 0, sum_ir = 0;
    for (int i = 0; i < AC_WIN; i++) {
        int idx = (start + i) % AC_WIN;
        sum_r  += s_red_buf[idx];
        sum_ir += s_ir_buf[idx];
    }
    float dc_r  = (float)sum_r  / AC_WIN;
    float dc_ir = (float)sum_ir / AC_WIN;

    if (dc_ir < 30000.0f) {          // finger not present (lowered threshold)
        s_hr_valid   = 0;
        s_spo2_valid = 0;
        return;
    }

    // AC RMS via variance
    float var_r = 0, var_ir = 0;
    float ir_ac[AC_WIN];
    for (int i = 0; i < AC_WIN; i++) {
        int idx = (start + i) % AC_WIN;
        float dr  = s_red_buf[idx] - dc_r;
        float dir = s_ir_buf[idx]  - dc_ir;
        var_r  += dr  * dr;
        var_ir += dir * dir;
        ir_ac[i] = dir;
    }
    float ac_r  = sqrtf(var_r  / AC_WIN);
    float ac_ir = sqrtf(var_ir / AC_WIN);

    if (ac_ir < 100.0f || ac_r < 100.0f || dc_r <= 1.0f || dc_ir <= 1.0f) {
        s_hr_valid = 0;
        s_spo2_valid = 0;
        return;
    }

    // SpO2 from R-ratio
    // R = (AC_red/DC_red) / (AC_ir/DC_ir)
    float R = (ac_r / dc_r) / (ac_ir / dc_ir);
    int32_t spo2 = (int32_t)(-45.060f * R * R + 30.354f * R + 94.845f);
    if (spo2 < 70 || spo2 > 100) {
        s_spo2_valid = 0;
    } else {
        s_spo2       = spo2;
        s_spo2_valid = 1;
    }

    // HR: detect local maxima above a dynamic threshold and estimate BPM from peak spacing.
    float peak_thresh = 0.5f * ac_ir;
    int min_peak_dist = (int)(MAX30102_FS_HZ * 60.0f / 220.0f); // reject >220 BPM
    if (min_peak_dist < 1) min_peak_dist = 1;

    int last_peak = -1000;
    int peaks = 0;
    int interval_sum = 0;
    for (int i = 1; i < AC_WIN - 1; i++) {
        bool is_peak = (ir_ac[i] > ir_ac[i - 1]) &&
                       (ir_ac[i] >= ir_ac[i + 1]) &&
                       (ir_ac[i] > peak_thresh);
        if (!is_peak) continue;
        if ((i - last_peak) < min_peak_dist) continue;

        if (last_peak >= 0) {
            interval_sum += (i - last_peak);
        }
        last_peak = i;
        peaks++;
    }

    int32_t bpm = 0;
    if (peaks >= 2 && interval_sum > 0) {
        float mean_interval = (float)interval_sum / (peaks - 1);
        bpm = (int32_t)(60.0f * MAX30102_FS_HZ / mean_interval + 0.5f);
    }

    if (bpm >= 30 && bpm <= 220) {
        s_hr       = bpm;
        s_hr_valid = 1;
    } else {
        s_hr_valid = 0;
    }
}

void max30102_read(int32_t *spo2, int8_t *spo2_valid,
                    int32_t *hr,   int8_t *hr_valid)
{
    if (!s_max30102_ready) {
        s_hr_valid = 0;
        s_spo2_valid = 0;
        *hr = s_hr;
        *hr_valid = s_hr_valid;
        *spo2 = s_spo2;
        *spo2_valid = s_spo2_valid;
        return;
    }

    // How many unread samples are in the FIFO?
    uint8_t wr = 0, rd = 0;
    if (i2c_read_reg(MAX30102_ADDR, REG_FIFO_WR_PTR, &wr, 1) != ESP_OK ||
        i2c_read_reg(MAX30102_ADDR, REG_FIFO_RD_PTR, &rd, 1) != ESP_OK) {
        s_hr_valid = 0;
        s_spo2_valid = 0;
        *hr = s_hr;
        *hr_valid = s_hr_valid;
        *spo2 = s_spo2;
        *spo2_valid = s_spo2_valid;
        return;
    }

    int num = ((int)wr - (int)rd + 32) % 32;

    // If FIFO wrapped faster than we consumed it, cap to FIFO depth.
    if (num > 31) num = 31;

    for (int s = 0; s < num; s++) {
        uint8_t raw[6];
        if (i2c_read_reg(MAX30102_ADDR, REG_FIFO_DATA, raw, 6) != ESP_OK) {
            s_hr_valid = 0;
            s_spo2_valid = 0;
            break;
        }

        int32_t red = ((int32_t)(raw[0] & 0x03) << 16)
                    | ((int32_t)raw[1] << 8)
                    |  (int32_t)raw[2];
        int32_t ir  = ((int32_t)(raw[3] & 0x03) << 16)
                    | ((int32_t)raw[4] << 8)
                    |  (int32_t)raw[5];

        s_red_buf[s_buf_idx] = red;
        s_ir_buf[s_buf_idx]  = ir;
        s_buf_idx = (s_buf_idx + 1) % AC_WIN;
        if (s_buf_cnt < AC_WIN) s_buf_cnt++;
    }

    _calc_hr_spo2();

    *hr         = s_hr;
    *hr_valid   = s_hr_valid;
    *spo2       = s_spo2;
    *spo2_valid = s_spo2_valid;
}

// ─────────────────────────────────────────────────────────────────────────────
// MPU6050
// ─────────────────────────────────────────────────────────────────────────────

#define MPU6050_ADDR        0x68
#define MPU6050_REG_WHO     0x75
#define MPU6050_REG_PWR     0x6B
#define MPU6050_REG_ACCEL_CFG 0x1C
#define MPU6050_REG_ACCEL   0x3B

bool mpu6050_init(i2c_port_t port)
{
    s_i2c_port = port;
    s_mpu6050_ready = false;

    uint8_t who = 0;
    if (i2c_read_reg(MPU6050_ADDR, MPU6050_REG_WHO, &who, 1) != ESP_OK) {
        ESP_LOGE(TAG, "MPU6050 not reachable on I2C");
        return false;
    }
    if (who != 0x68 && who != 0x69) {
        ESP_LOGW(TAG, "Unexpected MPU6050 WHO_AM_I=0x%02x", who);
    }

    // Wake up (clear sleep bit)
    if (i2c_write_reg(MPU6050_ADDR, MPU6050_REG_PWR, 0x00) != ESP_OK) {
        ESP_LOGE(TAG, "MPU6050 wake-up failed");
        return false;
    }
    // Explicitly set ±2 g full-scale range (default, but ensure it)
    if (i2c_write_reg(MPU6050_ADDR, MPU6050_REG_ACCEL_CFG, 0x00) != ESP_OK) {
        ESP_LOGE(TAG, "MPU6050 accel range config failed");
        return false;
    }

    vTaskDelay(pdMS_TO_TICKS(10));

    uint8_t pwr = 0, accel_cfg = 0;
    if (i2c_read_reg(MPU6050_ADDR, MPU6050_REG_PWR, &pwr, 1) != ESP_OK ||
        i2c_read_reg(MPU6050_ADDR, MPU6050_REG_ACCEL_CFG, &accel_cfg, 1) != ESP_OK) {
        ESP_LOGE(TAG, "MPU6050 config readback failed");
        return false;
    }

    if ((pwr & 0x40) != 0 || (accel_cfg & 0x18) != 0x00) {
        ESP_LOGW(TAG, "MPU6050 config unexpected (PWR=0x%02x ACCEL_CFG=0x%02x)", pwr, accel_cfg);
    }

    s_mpu6050_ready = true;
    ESP_LOGI(TAG, "MPU6050 initialized (WHO_AM_I=0x%02x)", who);
    return true;
}

bool mpu6050_is_ready(void)
{
    return s_mpu6050_ready;
}

void mpu6050_read_accel(int16_t *ax, int16_t *ay, int16_t *az)
{
    uint8_t raw[6];
    if (!s_mpu6050_ready ||
        i2c_read_reg(MPU6050_ADDR, MPU6050_REG_ACCEL, raw, 6) != ESP_OK) {
        *ax = 0;
        *ay = 0;
        *az = 0;
        return;
    }
    *ax = (int16_t)((raw[0] << 8) | raw[1]);
    *ay = (int16_t)((raw[2] << 8) | raw[3]);
    *az = (int16_t)((raw[4] << 8) | raw[5]);
}
