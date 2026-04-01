#include "gps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

// ── Sentence buffer ───────────────────────────────────────────────────────────
#define NMEA_MAX_LEN 100

static char   s_sentence[NMEA_MAX_LEN + 1];
static int    s_pos = 0;

// ── Last known fix ────────────────────────────────────────────────────────────
static gps_data_t s_fix  = { .valid = false };
static bool       s_updated = false;

// ── Debug counters ────────────────────────────────────────────────────────────
static int s_sentences_recv = 0;
static int s_checksum_errs  = 0;
static int s_invalid_qual   = 0;
static int s_valid_fixes    = 0;

// ── Helpers ───────────────────────────────────────────────────────────────────

// Verify NMEA checksum: XOR of bytes between $ and *
static bool _checksum_ok(const char *s)
{
    if (s[0] != '$') return false;
    const char *star = strchr(s, '*');
    if (!star || star[1] == '\0' || star[2] == '\0') return false;

    uint8_t calc = 0;
    for (const char *p = s + 1; p < star; p++)
        calc ^= (uint8_t)*p;

    uint8_t recv = (uint8_t)strtol(star + 1, NULL, 16);
    if (calc != recv) {
        s_checksum_errs++;
        return false;
    }
    return true;
}

// Split a comma-delimited NMEA sentence into fields (in-place, max_fields)
static int _split(char *s, char **fields, int max_fields)
{
    int n = 0;
    fields[n++] = s;
    for (char *p = s; *p && n < max_fields; p++) {
        if (*p == ',' || *p == '*') {
            *p = '\0';
            fields[n++] = p + 1;
        }
    }
    return n;
}

// Convert NMEA DDmm.mmmmm to decimal degrees
static double _nmea_to_dec(const char *val, char dir)
{
    if (!val || val[0] == '\0') return 0.0;
    double raw = atof(val);
    int    deg = (int)(raw / 100);
    double min = raw - deg * 100.0;
    double dec = deg + min / 60.0;
    if (dir == 'S' || dir == 'W') dec = -dec;
    return dec;
}

// ── Parse $GPGGA / $GNGGA ────────────────────────────────────────────────────
//  $GPGGA,HHMMSS,lat,N,lon,E,quality,sats,hdop,...
static void _parse_gga(char *s)
{
    char *f[16];
    int n = _split(s, f, 16);
    if (n < 10) {
        return;
    }

    int quality = atoi(f[6]);
    if (quality < 1) {
        s_invalid_qual++;
        s_fix.valid = false;
        return;
    }

    double lat  = _nmea_to_dec(f[2], f[3][0]);
    double lng  = _nmea_to_dec(f[4], f[5][0]);
    int    sats = atoi(f[7]);
    double hdop = atof(f[8]);

    if (hdop > 5.0 || sats < 4) {
        s_invalid_qual++;
        s_fix.valid = false;
        return;
    }

    s_fix.lat        = lat;
    s_fix.lng        = lng;
    s_fix.hdop       = hdop;
    s_fix.satellites = sats;
    s_fix.valid      = true;
    s_valid_fixes++;
    s_updated        = true;
}

// ── Parse sentence ────────────────────────────────────────────────────────────
static void _parse(char *sentence)
{
    if (!_checksum_ok(sentence)) {
        return;
    }

    s_sentences_recv++;

    // Strip leading '$'
    char *s = sentence + 1;

    if (strncmp(s, "GPGGA", 5) == 0 ||
        strncmp(s, "GNGGA", 5) == 0) {
        _parse_gga(s);
    }
    // Add $GPRMC / $GNRMC here if speed / heading are needed
}

// ── Public API ────────────────────────────────────────────────────────────────
void gps_feed(const char *data, int len)
{
    for (int i = 0; i < len; i++) {
        char c = data[i];

        if (c == '$') {                     // start of new sentence
            s_pos = 0;
        }

        if (s_pos < NMEA_MAX_LEN) {
            s_sentence[s_pos++] = c;
        }

        if (c == '\n' && s_pos > 0) {
            s_sentence[s_pos] = '\0';
            // strip CR/LF
            while (s_pos > 0 &&
                   (s_sentence[s_pos-1] == '\r' ||
                    s_sentence[s_pos-1] == '\n')) {
                s_sentence[--s_pos] = '\0';
            }
            if (s_pos > 0)
                _parse(s_sentence);
            s_pos = 0;
        }
    }
}

bool gps_get_fix(gps_data_t *d)
{
    if (!s_updated) return false;
    *d       = s_fix;
    s_updated = false;
    return true;
}

void gps_get_debug(gps_debug_t *dbg)
{
    dbg->sentences_received = s_sentences_recv;
    dbg->checksum_errors    = s_checksum_errs;
    dbg->invalid_quality    = s_invalid_qual;
    dbg->valid_fixes        = s_valid_fixes;
}
