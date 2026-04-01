#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "driver/i2c.h"

// ── MAX30102 ──────────────────────────────────────────────────────────────────
// Initialise the sensor on the given I2C port.
bool max30102_init(i2c_port_t port);
bool max30102_is_ready(void);

// Read one batch from the FIFO and update HR / SpO2 estimates.
// hr_valid / spo2_valid are set to 1 when the result is reliable.
void max30102_read(int32_t *spo2, int8_t *spo2_valid,
                    int32_t *hr,   int8_t *hr_valid);

// ── MPU6050 ───────────────────────────────────────────────────────────────────
bool mpu6050_init(i2c_port_t port);
bool mpu6050_is_ready(void);
void mpu6050_read_accel(int16_t *ax, int16_t *ay, int16_t *az);
