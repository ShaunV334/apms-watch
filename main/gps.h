#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    double lat;
    double lng;
    double hdop;
    int    satellites;
    bool   valid;
} gps_data_t;

// Feed raw bytes from the GPS UART.
void gps_feed(const char *data, int len);

// Returns true and fills *d if a valid fix is available.
bool gps_get_fix(gps_data_t *d);

// Get debug stats for display
typedef struct {
    int sentences_received;
    int checksum_errors;
    int invalid_quality;
    int valid_fixes;
} gps_debug_t;

void gps_get_debug(gps_debug_t *dbg);
