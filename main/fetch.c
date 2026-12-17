#include "fetch.h"

#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_range.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"

static const char *TAG = "ambience";

// The device reaches the server directly: TCP to host:443, then TLS. The request is made here with mbedtls (one GET,
// streamed in pieces), not esp_http_client.
#define SERVER_PORT "443"
#define READ_TIMEOUT_MS 12000  // reconnect if no bytes arrive
#define HEAD_MAX 1024          // the status line and headers of an answer
#define CHUNK 8192             // a sound is streamed in pieces this size, never held in RAM
#define MAX_REQUESTS 16  // allow progress on lossy connections, but bound the time spent on one file
#define MAX_STALLS 3

/** One connection: the socket, and the TLS session on it. Made on the heap (it is about 2 KB). */
typedef struct {
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
} conn_t;

static void conn_init(conn_t *c) {
    mbedtls_net_init(&c->net);
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_entropy_init(&c->entropy);
    mbedtls_ctr_drbg_init(&c->drbg);
}

static void conn_free(conn_t *c) {
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_ctr_drbg_free(&c->drbg);
    mbedtls_entropy_free(&c->entropy);
    mbedtls_net_free(&c->net);
}

static int tls_read(conn_t *c, unsigned char *buf, size_t len) {
    int n;
    do {
        n = mbedtls_ssl_read(&c->ssl, buf, len);
    } while (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE);
    return n;
}

/** Splits "https://host/path" into its host and path. */
static bool split_url(const char *url, char *host, size_t hostlen, char *path, size_t pathlen) {
    if (strncmp(url, "https://", 8) != 0) return false;
    const char *p = url + 8;
    const char *slash = strchr(p, '/');
    const size_t hl = slash ? (size_t)(slash - p) : strlen(p);
    if (hl == 0 || hl >= hostlen) return false;
    memcpy(host, p, hl);
    host[hl] = '\0';
    const char *rest = slash ? slash : "/";
    if (strlen(rest) >= pathlen) return false;
    strcpy(path, rest);
    return true;
}

/** Reads one byte at a time up to the blank line that ends the headers. The text is NUL-terminated; -1 when it does not
 *  end in time or is too long. */
static int read_head(conn_t *c, char *head, size_t max) {
    size_t n = 0;
    while (n < max - 1) {
        if (tls_read(c, (unsigned char *)head + n, 1) != 1) return -1;
        n++;
        head[n] = '\0';
        if (n >= 4 && !memcmp(head + n - 4, "\r\n\r\n", 4)) return (int)n;
    }
    return -1;
}

static esp_err_t send_all(conn_t *c, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const int r = mbedtls_ssl_write(&c->ssl, (const unsigned char *)data + sent, len - sent);
        if (r <= 0) return ESP_FAIL;
        sent += (size_t)r;
    }
    return ESP_OK;
}

/** Opens the TCP connection to host:443. */
static esp_err_t tcp_open(conn_t *c, const char *host) {
    const int ret = mbedtls_net_connect(&c->net, host, SERVER_PORT, MBEDTLS_NET_PROTO_TCP);
    if (ret != 0) {
        ESP_LOGW(TAG, "cannot reach %s (-0x%04x)", host, -ret);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/** Starts TLS on the connection; the server's certificate is checked against the bundle. */
static esp_err_t tls_open(conn_t *c, const char *host) {
    if (mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy, (const unsigned char *)"ambience", 8) != 0) {
        return ESP_FAIL;
    }
    if (mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return ESP_FAIL;
    }
    if (esp_crt_bundle_attach(&c->conf) != ESP_OK) return ESP_FAIL;
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);
    mbedtls_ssl_conf_read_timeout(&c->conf, READ_TIMEOUT_MS);
    if (mbedtls_ssl_setup(&c->ssl, &c->conf) != 0) return ESP_FAIL;
    if (mbedtls_ssl_set_hostname(&c->ssl, host) != 0) return ESP_FAIL;
    mbedtls_ssl_set_bio(&c->ssl, &c->net, mbedtls_net_send, mbedtls_net_recv, mbedtls_net_recv_timeout);
    int ret;
    while ((ret = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            ESP_LOGW(TAG, "TLS handshake failed (-0x%04x)", -ret);
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

/** One try: the connection, TLS, the GET, and the answer's status and length. */
static esp_err_t open_get(conn_t *c, const char *url, uint32_t offset, uint32_t size, long *length) {
    char host[64], path[200];
    if (!split_url(url, host, sizeof(host), path, sizeof(path))) return ESP_ERR_INVALID_ARG;
    if (tcp_open(c, host) != ESP_OK) return ESP_FAIL;
    if (tls_open(c, host) != ESP_OK) return ESP_FAIL;
    char range[40] = "";
    if (offset) snprintf(range, sizeof(range), "Range: bytes=%u-\r\n", (unsigned)offset);
    char req[400];
    const int n = snprintf(req, sizeof(req),
                           "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: ambience\r\nAccept-Encoding: identity\r\n"
                           "%sConnection: close\r\n\r\n",
                           path, host, range);
    if (n <= 0 || n >= (int)sizeof(req) || send_all(c, req, (size_t)n) != ESP_OK) return ESP_FAIL;
    char head[HEAD_MAX];
    if (read_head(c, head, sizeof(head)) < 0) return ESP_FAIL;
    *length = http_body_length(head, offset, size);
    if (*length < 0) {
        ESP_LOGW(TAG, "unexpected %.12s at %u/%u", head, (unsigned)offset, (unsigned)size);
        if (strlen(head) >= 12 && (head[9] == '5' || !strncmp(head + 9, "429", 3))) return ESP_FAIL;
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t fetch_text(const char *url, size_t max, char **out) {
    *out = NULL;
    conn_t *c = heap_caps_calloc(1, sizeof(conn_t), MALLOC_CAP_SPIRAM);
    if (!c) return ESP_ERR_NO_MEM;
    long length = 0;
    conn_init(c);
    esp_err_t err = open_get(c, url, 0, 0, &length);
    if (err == ESP_OK && (size_t)length >= max) {  // a manifest is a few KB; more than the limit is not one
        err = ESP_ERR_INVALID_SIZE;
    }
    char *buf = err == ESP_OK ? heap_caps_malloc((size_t)length + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (err == ESP_OK && !buf) err = ESP_ERR_NO_MEM;
    size_t len = 0;
    while (err == ESP_OK && len < (size_t)length) {
        const int n = tls_read(c, (unsigned char *)buf + len, (size_t)length - len);
        if (n <= 0) {
            err = ESP_FAIL;
            break;
        }
        len += (size_t)n;
    }
    conn_free(c);
    free(c);
    if (err != ESP_OK) {
        free(buf);
        return err;
    }
    buf[len] = '\0';
    *out = buf;
    return ESP_OK;
}

esp_err_t fetch_file(const char *url, FILE *out, uint32_t size, const char *sha256_hex, bool (*stop)(void)) {
    conn_t *c = heap_caps_calloc(1, sizeof(conn_t), MALLOC_CAP_SPIRAM);
    if (!c) return ESP_ERR_NO_MEM;
    uint8_t *buf = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    if (!buf) {
        free(c);
        return ESP_ERR_NO_MEM;
    }
    // On a stalled read keep the file cursor and the rolling digest together. Only append a confirmed 206.
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    uint32_t total = 0;
    esp_err_t err = ESP_FAIL;
    int stalls = 0;
    for (int request = 0; request < MAX_REQUESTS && stalls < MAX_STALLS; request++) {
        if (stop && stop()) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        const uint32_t offset = total;
        long length;
        conn_init(c);
        err = open_get(c, url, offset, size, &length);
        while (err == ESP_OK && total < size) {
            const size_t want = size - total < CHUNK ? size - total : CHUNK;
            const int n = tls_read(c, buf, want);
            if (n <= 0) {
                ESP_LOGW(TAG, "read -0x%04x at %u/%u", -n, (unsigned)total, (unsigned)size);
                err = ESP_FAIL;
                break;
            }
            if (stop && stop()) {
                err = ESP_ERR_INVALID_STATE;
                break;
            }
            if (fwrite(buf, 1, (size_t)n, out) != (size_t)n) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            mbedtls_sha256_update(&ctx, buf, (size_t)n);
            total += (uint32_t)n;
        }
        conn_free(c);
        if (err != ESP_FAIL) break;  // success, cancellation, invalid response or a local write failure
        stalls = total == offset ? stalls + 1 : 0;
        if (stalls < MAX_STALLS && request + 1 < MAX_REQUESTS) {
            ESP_LOGW(TAG, "retry %s at byte %u", url, (unsigned)total);
            vTaskDelay(pdMS_TO_TICKS(500 << stalls));
        }
    }
    free(c);
    free(buf);
    if (err == ESP_OK) {
        uint8_t digest[32];
        mbedtls_sha256_finish(&ctx, digest);
        char hex[65];
        for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
        if (strcmp(hex, sha256_hex) != 0) {
            ESP_LOGW(TAG, "download does not match its manifest hash");
            err = ESP_ERR_INVALID_CRC;
        }
    }
    mbedtls_sha256_free(&ctx);
    return err;
}
