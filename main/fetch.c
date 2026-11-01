#include "fetch.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"

static const char *TAG = "ambience";

// The device reaches the server through the HTTP proxy on the LAN (the same one the Mac uses): a CONNECT tunnel, then
// TLS inside it. esp_http_client has no proxy support, so the request is made here.
#define PROXY_HOST "192.168.10.171"
#define PROXY_PORT "16005"
#define SERVER_PORT "443"
#define READ_TIMEOUT_MS 30000  // no byte for this long: the download is given up
#define HEAD_MAX 1024          // the status line and headers of an answer
#define CHUNK 8192             // a sound is streamed in pieces this size, never held in RAM
#define OPEN_TRIES 3
#define OPEN_WAIT_MS 3000

/** One connection: the tunnel's socket, and the TLS session on it. Made on the heap (it is about 2 KB). */
typedef struct {
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
} conn_t;

typedef int (*read_fn)(conn_t *c, unsigned char *buf, size_t len);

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

static int net_read(conn_t *c, unsigned char *buf, size_t len) {
    return mbedtls_net_recv_timeout(&c->net, buf, len, READ_TIMEOUT_MS);
}

static int tls_read(conn_t *c, unsigned char *buf, size_t len) {
    return mbedtls_ssl_read(&c->ssl, buf, len);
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
static int read_head(conn_t *c, read_fn rd, char *head, size_t max) {
    size_t n = 0;
    while (n < max - 1) {
        if (rd(c, (unsigned char *)head + n, 1) != 1) return -1;
        n++;
        head[n] = '\0';
        if (n >= 4 && !memcmp(head + n - 4, "\r\n\r\n", 4)) return (int)n;
    }
    return -1;
}

/** The value of a header (after its name), or NULL. Names are not case sensitive. */
static const char *find_header(const char *head, const char *name) {
    const size_t len = strlen(name);
    const char *p = strstr(head, "\r\n");
    while (p) {
        p += 2;
        if (p[0] == '\r') break;  // the blank line: the headers are over
        if (strncasecmp(p, name, len) == 0) return p + len;
        p = strstr(p, "\r\n");
    }
    return NULL;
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

/** Asks the proxy for a tunnel to host:443. */
static esp_err_t tunnel_open(conn_t *c, const char *host) {
    const int ret = mbedtls_net_connect(&c->net, PROXY_HOST, PROXY_PORT, MBEDTLS_NET_PROTO_TCP);
    if (ret != 0) {
        ESP_LOGW(TAG, "cannot reach the proxy %s:%s (-0x%04x)", PROXY_HOST, PROXY_PORT, -ret);
        return ESP_FAIL;
    }
    char req[160];
    const int n = snprintf(req, sizeof(req), "CONNECT %s:%s HTTP/1.1\r\nHost: %s:%s\r\n\r\n", host, SERVER_PORT, host,
                           SERVER_PORT);
    // Before TLS: the CONNECT goes to the proxy in the clear, on the socket itself.
    if (n <= 0 || n >= (int)sizeof(req) || mbedtls_net_send(&c->net, (const unsigned char *)req, (size_t)n) != n) {
        return ESP_FAIL;
    }
    char head[HEAD_MAX];
    if (read_head(c, net_read, head, sizeof(head)) < 0) return ESP_FAIL;
    if (strlen(head) < 12 || strncmp(head, "HTTP/1.", 7) != 0 || strncmp(head + 9, "200", 3) != 0) {
        ESP_LOGW(TAG, "proxy refused the tunnel: %.12s", head);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/** Starts TLS inside the tunnel; the server's certificate is checked against the bundle. */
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

/** One try: the tunnel, TLS, the GET, and the answer's status and length. */
static esp_err_t try_open(conn_t *c, const char *host, const char *path, long *length) {
    if (tunnel_open(c, host) != ESP_OK) return ESP_FAIL;
    if (tls_open(c, host) != ESP_OK) return ESP_FAIL;
    char req[400];
    const int n = snprintf(req, sizeof(req),
                           "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: ambience\r\nAccept-Encoding: identity\r\n"
                           "Connection: close\r\n\r\n",
                           path, host);
    if (n <= 0 || n >= (int)sizeof(req) || send_all(c, req, (size_t)n) != ESP_OK) return ESP_FAIL;
    char head[HEAD_MAX];
    if (read_head(c, tls_read, head, sizeof(head)) < 0) return ESP_FAIL;
    if (strlen(head) < 12 || strncmp(head, "HTTP/1.", 7) != 0 || strncmp(head + 9, "200", 3) != 0) {
        ESP_LOGW(TAG, "server answered %.12s", head);
        return ESP_FAIL;
    }
    const char *cl = find_header(head, "Content-Length:");
    if (!cl) {
        ESP_LOGW(TAG, "answer has no Content-Length");
        return ESP_FAIL;
    }
    *length = atol(cl);
    return ESP_OK;
}

/** Opens the GET; a try that fails is made again a few times (the Wi-Fi is often slow to answer just after it joins).
 *  On failure the connection is already closed. */
static esp_err_t open_get(conn_t *c, const char *url, long *length) {
    char host[64], path[200];
    if (!split_url(url, host, sizeof(host), path, sizeof(path))) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ESP_FAIL;
    for (int attempt = 1; attempt <= OPEN_TRIES; attempt++) {
        conn_init(c);
        err = try_open(c, host, path, length);
        if (err == ESP_OK) return ESP_OK;
        conn_free(c);
        ESP_LOGW(TAG, "cannot open %s (try %d of %d)", url, attempt, OPEN_TRIES);
        if (attempt < OPEN_TRIES) vTaskDelay(pdMS_TO_TICKS(OPEN_WAIT_MS));
    }
    return err;
}

esp_err_t fetch_text(const char *url, size_t max, char **out) {
    *out = NULL;
    conn_t *c = calloc(1, sizeof(conn_t));
    if (!c) return ESP_ERR_NO_MEM;
    long length = 0;
    esp_err_t err = open_get(c, url, &length);
    if (err != ESP_OK) {
        free(c);
        return err;
    }
    if (length < 0 || (size_t)length >= max) {  // a manifest is a few KB; more than the limit is not one
        err = ESP_ERR_INVALID_SIZE;
    }
    char *buf = err == ESP_OK ? heap_caps_malloc((size_t)length + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (err == ESP_OK && !buf) err = ESP_ERR_NO_MEM;
    size_t len = 0;
    while (err == ESP_OK && len < (size_t)length) {
        const int n = mbedtls_ssl_read(&c->ssl, (unsigned char *)buf + len, (size_t)length - len);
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

esp_err_t fetch_file(const char *url, FILE *out, uint32_t size, const char *sha256_hex) {
    conn_t *c = calloc(1, sizeof(conn_t));
    if (!c) return ESP_ERR_NO_MEM;
    long length = 0;
    esp_err_t err = open_get(c, url, &length);
    if (err != ESP_OK) {
        free(c);
        return err;
    }
    if (length != (long)size) err = ESP_ERR_INVALID_SIZE;
    uint8_t *buf = err == ESP_OK ? malloc(CHUNK) : NULL;
    if (err == ESP_OK && !buf) err = ESP_ERR_NO_MEM;
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);  // 0: SHA-256, not SHA-224
    uint32_t total = 0;
    while (err == ESP_OK && total < size) {
        const size_t want = size - total < CHUNK ? size - total : CHUNK;
        const int n = mbedtls_ssl_read(&c->ssl, buf, want);
        if (n == MBEDTLS_ERR_SSL_TIMEOUT) {
            ESP_LOGW(TAG, "download stalled: no data for %d s", READ_TIMEOUT_MS / 1000);
            err = ESP_FAIL;
            break;
        }
        if (n <= 0) {
            err = ESP_FAIL;
            break;
        }
        if (fwrite(buf, 1, (size_t)n, out) != (size_t)n) {
            err = ESP_FAIL;
            break;
        }
        mbedtls_sha256_update(&ctx, buf, (size_t)n);
        total += (uint32_t)n;
    }
    conn_free(c);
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
