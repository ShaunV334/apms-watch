#include "firebase.h"
#include "audio.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "cJSON.h"

static const char *TAG = "FIREBASE";

// ── Helpers ───────────────────────────────────────────────────────────────────

static char s_ts[32];    // RFC-3339 timestamp buffer

static bool _ts_now(char *buf, size_t len)
{
    time_t now = time(NULL);
    if (now < 1700000000) return false;
    struct tm ti;
    gmtime_r(&now, &ti);
    strftime(buf, len, "%Y-%m-%dT%H:%M:%SZ", &ti);
    return true;
}

// Build a full Firestore URL: <base>/<collection>?key=<api_key>
static void _url_col(char *out, size_t len, const char *collection)
{
    snprintf(out, len, "%s/%s?key=%s",
             FIRESTORE_BASE, collection, FIREBASE_API_KEY_STR);
}

static void _url_doc(char *out, size_t len, const char *path)
{
    snprintf(out, len, "%s/%s?key=%s",
             FIRESTORE_BASE, path, FIREBASE_API_KEY_STR);
}

// ── Simple POST (no response body needed) ─────────────────────────────────────
static void _post_json(const char *url, const char *body)
{
    esp_http_client_config_t cfg = {
        .url                     = url,
        .method                  = HTTP_METHOD_POST,
        .crt_bundle_attach       = esp_crt_bundle_attach,
        .skip_cert_common_name_check = false,
        .timeout_ms              = 10000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, (int)strlen(body));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);

    ESP_LOGI(TAG, "Firestore POST -> status=%d err=%d", status, err);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP error: %s", esp_err_to_name(err));
    }
    if (body && strlen(body) < 200) {
        ESP_LOGD(TAG, "Body: %s", body);
    }

    esp_http_client_cleanup(client);
}

// ── GET with response body ────────────────────────────────────────────────────
#define RESP_BUF_SZ  2048

static int _get_json(const char *url, char *resp_buf, int resp_sz)
{
    esp_http_client_config_t cfg = {
        .url                     = url,
        .method                  = HTTP_METHOD_GET,
        .crt_bundle_attach       = esp_crt_bundle_attach,
        .skip_cert_common_name_check = false,
        .timeout_ms              = 10000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return -1;
    }

    int content_len = esp_http_client_fetch_headers(client);
    int code        = esp_http_client_get_status_code(client);
    (void)content_len;

    int total = 0;
    int read;
    while ((read = esp_http_client_read(client,
                                         resp_buf + total,
                                         resp_sz - total - 1)) > 0) {
        total += read;
        if (total >= resp_sz - 1) {
            break;
        }
    }
    resp_buf[total] = '\0';

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return (code == 200) ? total : -code;
}

// ── PATCH (partial update) ────────────────────────────────────────────────────
// updateMask.fieldPaths must be repeated for each field.
static void _patch_json(const char *url, const char *body)
{
    esp_http_client_config_t cfg = {
        .url                     = url,
        .method                  = HTTP_METHOD_PATCH,
        .crt_bundle_attach       = esp_crt_bundle_attach,
        .skip_cert_common_name_check = false,
        .timeout_ms              = 10000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, (int)strlen(body));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);

    ESP_LOGI(TAG, "Firestore PATCH -> status=%d err=%d", status, err);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP error: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
}

// ── Firestore field helpers ───────────────────────────────────────────────────
// Build {"fields": {...}} JSON using cJSON

static cJSON *_fields(void) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddItemToObject(root, "fields", cJSON_CreateObject());
    return root;
}

static cJSON *_get_fields(cJSON *root) {
    return cJSON_GetObjectItem(root, "fields");
}

static void _add_int(cJSON *fields, const char *key, int val) {
    cJSON *fld = cJSON_CreateObject();
    cJSON_AddStringToObject(fld, "integerValue", "");
    // Firestore integerValue must be sent as a string
    char s[16]; snprintf(s, sizeof(s), "%d", val);
    cJSON_SetValuestring(cJSON_GetObjectItem(fld, "integerValue"), s);
    cJSON_AddItemToObject(fields, key, fld);
}

static void _add_double(cJSON *fields, const char *key, double val) {
    cJSON *fld = cJSON_CreateObject();
    cJSON_AddNumberToObject(fld, "doubleValue", val);
    cJSON_AddItemToObject(fields, key, fld);
}

static void _add_geo(cJSON *fields, const char *key, double lat, double lng) {
    cJSON *fld = cJSON_CreateObject();
    cJSON *geo = cJSON_CreateObject();
    cJSON_AddNumberToObject(geo, "latitude", lat);
    cJSON_AddNumberToObject(geo, "longitude", lng);
    cJSON_AddItemToObject(fld, "geoPointValue", geo);
    cJSON_AddItemToObject(fields, key, fld);
}

static void _add_str(cJSON *fields, const char *key, const char *val) {
    cJSON *fld = cJSON_CreateObject();
    cJSON_AddStringToObject(fld, "stringValue", val);
    cJSON_AddItemToObject(fields, key, fld);
}

static void _add_ts(cJSON *fields, const char *key, const char *ts_rfc3339) {
    cJSON *fld = cJSON_CreateObject();
    cJSON_AddStringToObject(fld, "timestampValue", ts_rfc3339);
    cJSON_AddItemToObject(fields, key, fld);
}

// ─────────────────────────────────────────────────────────────────────────────
// Vitals upload
// ─────────────────────────────────────────────────────────────────────────────
void firebase_upload_vitals(int32_t hr, int32_t spo2)
{
    char url[256];
    _url_col(url, sizeof(url), "vitals");

    cJSON *root   = _fields();
    cJSON *fields = _get_fields(root);
    _add_int(fields, "heartRate", (int)hr);
    _add_int(fields, "spo2",      (int)spo2);
    if (_ts_now(s_ts, sizeof(s_ts)))
        _add_ts(fields, "timestamp", s_ts);

    char *body = cJSON_PrintUnformatted(root);
    if (body) {
        ESP_LOGI(TAG, "Uploading vitals: HR=%ld SPO2=%ld", (long)hr, (long)spo2);
        _post_json(url, body);
        free(body);
    } else {
        ESP_LOGE(TAG, "Failed to serialize vitals JSON");
    }
    cJSON_Delete(root);
}

// ─────────────────────────────────────────────────────────────────────────────
// Fall event upload
// ─────────────────────────────────────────────────────────────────────────────
void firebase_upload_fall(void)
{
    char url[256];
    _url_col(url, sizeof(url), "falls");

    cJSON *root   = _fields();
    cJSON *fields = _get_fields(root);
    if (_ts_now(s_ts, sizeof(s_ts)))
        _add_ts(fields, "timestamp", s_ts);

    char *body = cJSON_PrintUnformatted(root);
    if (body) {
        _post_json(url, body);
        free(body);
    }
    cJSON_Delete(root);
}

// ─────────────────────────────────────────────────────────────────────────────
// GPS location upload
// ─────────────────────────────────────────────────────────────────────────────
void firebase_upload_location(double lat, double lng,
                               double hdop, int sats)
{
    char url[256];
    _url_col(url, sizeof(url), "locations");

    cJSON *root   = _fields();
    cJSON *fields = _get_fields(root);
    _add_double(fields, "latitude",   lat);
    _add_double(fields, "longitude",  lng);
    _add_double(fields, "hdop",       hdop);
    _add_int   (fields, "satellites", sats);
    if (_ts_now(s_ts, sizeof(s_ts)))
        _add_ts(fields, "timestamp", s_ts);

    char *body = cJSON_PrintUnformatted(root);
    if (body) {
        _post_json(url, body);
        free(body);
    }
    cJSON_Delete(root);
}

void firebase_upsert_geofence_location(double lat, double lng,
                                       double hdop, int sats)
{
    char doc_path[160];
    snprintf(doc_path, sizeof(doc_path), "%s/%s",
             FIREBASE_GEOFENCE_COLLECTION, FIREBASE_DEVICE_ID);

    char url[512];
    snprintf(url, sizeof(url),
             "%s/%s?key=%s"
             "&updateMask.fieldPaths=deviceId"
             "&updateMask.fieldPaths=location"
             "&updateMask.fieldPaths=latitude"
             "&updateMask.fieldPaths=longitude"
             "&updateMask.fieldPaths=hdop"
             "&updateMask.fieldPaths=satellites"
             "&updateMask.fieldPaths=timestamp",
             FIRESTORE_BASE, doc_path, FIREBASE_API_KEY_STR);

    cJSON *root   = _fields();
    cJSON *fields = _get_fields(root);
    _add_str   (fields, "deviceId",   FIREBASE_DEVICE_ID);
    _add_geo   (fields, "location",   lat, lng);
    _add_double(fields, "latitude",   lat);
    _add_double(fields, "longitude",  lng);
    _add_double(fields, "hdop",       hdop);
    _add_int   (fields, "satellites", sats);
    if (_ts_now(s_ts, sizeof(s_ts)))
        _add_ts(fields, "timestamp", s_ts);

    char *body = cJSON_PrintUnformatted(root);
    if (body) {
        _patch_json(url, body);
        free(body);
    }
    cJSON_Delete(root);
}

// ─────────────────────────────────────────────────────────────────────────────
// Voice message polling + status update
// ─────────────────────────────────────────────────────────────────────────────
static char s_last_msg_id[128] = "";

// PATCH voiceMessages/default to update status and lastHandledMessageId
static void _ack_voice(const char *msg_id, bool played)
{
    // Build URL with updateMask for both fields
    char url[512];
    snprintf(url, sizeof(url),
             "%s/voiceMessages/default?key=%s"
             "&updateMask.fieldPaths=status"
             "&updateMask.fieldPaths=lastHandledMessageId",
             FIRESTORE_BASE, FIREBASE_API_KEY_STR);

    cJSON *root   = _fields();
    cJSON *fields = _get_fields(root);
    _add_str(fields, "status",              played ? "played" : "received_no_player");
    _add_str(fields, "lastHandledMessageId", msg_id);

    char *body = cJSON_PrintUnformatted(root);
    if (body) {
        _patch_json(url, body);
        free(body);
    }
    cJSON_Delete(root);
}

void firebase_poll_voice(bool play_audio)
{
    char url[256];
    _url_doc(url, sizeof(url), "voiceMessages/default");

    static char s_resp[RESP_BUF_SZ];
    int n = _get_json(url, s_resp, RESP_BUF_SZ);
    if (n < 0) return;

    cJSON *root = cJSON_Parse(s_resp);
    if (!root) return;

    cJSON *fields = cJSON_GetObjectItem(root, "fields");
    if (!fields) { cJSON_Delete(root); return; }

    // Extract messageId
    cJSON *msg_id_f = cJSON_GetObjectItem(fields, "messageId");
    const char *msg_id =
        msg_id_f ? cJSON_GetStringValue(cJSON_GetObjectItem(msg_id_f, "stringValue")) : NULL;

    // Extract status
    cJSON *status_f = cJSON_GetObjectItem(fields, "status");
    const char *status =
        status_f ? cJSON_GetStringValue(cJSON_GetObjectItem(status_f, "stringValue")) : NULL;

    // Extract audioUrl
    cJSON *url_f = cJSON_GetObjectItem(fields, "audioUrl");
    const char *audio_url =
        url_f ? cJSON_GetStringValue(cJSON_GetObjectItem(url_f, "stringValue")) : NULL;

    if (!msg_id || !status) { cJSON_Delete(root); return; }

    // Already handled?
    if (strcmp(msg_id, s_last_msg_id) == 0) {
        cJSON_Delete(root);
        return;
    }

    // New pending message
    if (strcmp(status, "pending") == 0) {
        strncpy(s_last_msg_id, msg_id, sizeof(s_last_msg_id) - 1);
        s_last_msg_id[sizeof(s_last_msg_id) - 1] = '\0';

        bool played = false;
        if (play_audio && audio_url && audio_url[0] != '\0') {
            played = audio_play_url(audio_url);
        }
        _ack_voice(msg_id, played);
    }

    cJSON_Delete(root);
}
