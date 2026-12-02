/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE 1
#include "vs_http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <sys/utsname.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

typedef struct {
    vs_engine_t *engine;
    int          fd;
    int          prio;
} http_ctx_t;

/* Copy src into dst, keeping only characters that are safe inside a JSON string */
static void json_safe(char *dst, size_t len, const char *src)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < len; i++) {
        unsigned char ch = (unsigned char)src[i];
        dst[j++] = (ch >= 0x20 && ch < 0x7f && ch != '"' && ch != '\\') ? (char)ch : '_';
    }
    dst[j] = '\0';
}

int vs_status_json(const vs_status_t *st, char *buf, size_t len)
{
    char reasons[256];
    vs_reasons_str(st->reasons, reasons, sizeof(reasons));
    char os[160] = "unknown", host[80] = "unknown";
    struct utsname u;
    if (uname(&u) == 0) {
        char raw[200];
        const char *arch = u.machine;
#if defined(__QNX__) && defined(_CS_ARCHITECTURE)
        char qarch[64];
        if (confstr(_CS_ARCHITECTURE, qarch, sizeof(qarch)) > 0) {
            arch = qarch;   /* "x86_64" rather than the board name "x86pc" */
        }
#endif
        snprintf(raw, sizeof(raw), "%.60s %.60s %.60s", u.sysname, u.release, arch);
        json_safe(os, sizeof(os), raw);
        json_safe(host, sizeof(host), u.nodename);
    }
    int n = snprintf(buf, len,
        "{\"os\":\"%s\",\"host\":\"%s\",\"state\":\"%s\",\"reasons\":\"%s\",\"faults\":%u,\"demo\":%u,"
        "\"rt\":%u,\"stress\":%u,"
        "\"h_claim\":%.4f,\"h_model\":%.4f,\"h_mcv\":%.4f,\"h_clip\":%.4f,"
        "\"h_used\":%.4f,\"h_floor\":%.2f,"
        "\"sigma_tot\":%.5f,\"sigma_q\":%.5f,\"sigma_c\":%.5f,\"sigma_q_cal\":%.5f,\"mean\":%.5f,"
        "\"rho1\":%.5f,\"rho_limit\":%.5f,\"clip\":%.6f,"
        "\"rct_cutoff\":%u,\"apt_cutoff\":%u,\"apt_window\":%u,\"est_window\":%u,"
        "\"extract_ratio\":%.4f,\"out_rate\":%.1f,"
        "\"period_us\":%.0f,\"late_us\":%.1f,\"late_max_us\":%.1f,\"late_max_all_us\":%.1f,"
        "\"deadline_misses\":%llu,\"adc_buffer_us\":%.0f,\"sample_gaps\":%llu,\"last_gap_us\":%.1f,"
        "\"uptime\":%.1f,"
        "\"samples\":%llu,\"windows\":%llu,\"rct_failures\":%llu,\"apt_failures\":%llu,"
        "\"bytes_out\":%llu,\"bytes_read\":%llu,\"blocks_dropped\":%llu,\"hist\":[",
        os, host, vs_state_name(st->state), reasons, st->faults, st->demo_enabled,
        st->rt_policy_ok, st->stress,
        st->h_claim, st->h_model, st->h_mcv, st->h_clip, st->h_used, st->h_floor,
        st->sigma_tot, st->sigma_q_est, st->sigma_c, st->sigma_q_cal, st->mean,
        st->autocorr1, st->autocorr_limit, st->clip_fraction,
        st->rct_cutoff, st->apt_cutoff, st->apt_window, st->est_window,
        st->extract_ratio, st->out_rate,
        st->period_us, st->lateness_last_us, st->lateness_max_us, st->lateness_max_all_us,
        (unsigned long long)st->deadline_misses, st->adc_buffer_us,
        (unsigned long long)st->sample_gaps, st->last_gap_us, st->uptime_s,
        (unsigned long long)st->samples, (unsigned long long)st->windows,
        (unsigned long long)st->rct_failures, (unsigned long long)st->apt_failures,
        (unsigned long long)st->bytes_out, (unsigned long long)st->bytes_read,
        (unsigned long long)st->blocks_dropped);
    if (n < 0 || (size_t)n >= len) {
        return -1;
    }
    size_t used = (size_t)n;
    for (int i = 0; i < VS_HIST_BINS; i++) {
        n = snprintf(buf + used, len - used, "%s%u", i ? "," : "", st->hist[i]);
        if (n < 0 || (size_t)n >= len - used) {
            return -1;
        }
        used += (size_t)n;
    }
    n = snprintf(buf + used, len - used, "]}");
    if (n < 0 || (size_t)n >= len - used) {
        return -1;
    }
    return (int)(used + (size_t)n);
}

static void send_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        ssize_t w = send(fd, buf, len, 0);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w <= 0) {
            return;
        }
        buf += w;
        len -= (size_t)w;
    }
}

static void respond(int fd, int code, const char *ctype, const char *body, size_t blen)
{
    const char *msg = code == 200 ? "OK" : code == 400 ? "Bad Request" :
                      code == 403 ? "Forbidden" : code == 404 ? "Not Found" :
                      code == 405 ? "Method Not Allowed" : "Service Unavailable";
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     code, msg, ctype, blen);
    send_all(fd, hdr, (size_t)n);
    send_all(fd, body, blen);
}

static void respond_json(int fd, int code, const char *json)
{
    respond(fd, code, "application/json", json, strlen(json));
}

/* Find "key=" in a query string; copy its value. */
static int query_get(const char *q, const char *key, char *out, size_t len)
{
    size_t kl = strlen(key);
    while (q && *q) {
        if (strncmp(q, key, kl) == 0 && q[kl] == '=') {
            const char *v = q + kl + 1;
            size_t i = 0;
            while (v[i] && v[i] != '&' && i + 1 < len) {
                out[i] = v[i];
                i++;
            }
            out[i] = '\0';
            return 1;
        }
        q = strchr(q, '&');
        if (q) {
            q++;
        }
    }
    return 0;
}

static void reply_status(http_ctx_t *c, int fd, int code)
{
    vs_status_t st;
    char json[4096];
    vs_engine_get_status(c->engine, &st);
    if (vs_status_json(&st, json, sizeof(json)) < 0) {
        respond_json(fd, 503, "{\"error\":\"status too large\"}");
        return;
    }
    respond_json(fd, code, json);
}

static void handle(http_ctx_t *c, int fd)
{
    char req[4096];
    size_t got = 0;
    while (got + 1 < sizeof(req)) {
        ssize_t r = recv(fd, req + got, sizeof(req) - 1 - got, 0);
        if (r <= 0) {
            break;
        }
        got += (size_t)r;
        req[got] = '\0';
        if (strstr(req, "\r\n\r\n")) {
            break;
        }
    }
    req[got] = '\0';

    char method[8] = { 0 }, target[512] = { 0 };
    if (sscanf(req, "%7s %511s", method, target) != 2) {
        respond_json(fd, 400, "{\"error\":\"bad request\"}");
        return;
    }
    char *query = strchr(target, '?');
    if (query) {
        *query++ = '\0';
    }
    const int is_get = strcmp(method, "GET") == 0;
    const int is_post = strcmp(method, "POST") == 0;

    if (is_get && (strcmp(target, "/") == 0 || strcmp(target, "/index.html") == 0)) {
        respond(fd, 200, "text/html; charset=utf-8", vs_web_index_html, strlen(vs_web_index_html));
        return;
    }
    if (is_get && strcmp(target, "/api/status") == 0) {
        reply_status(c, fd, 200);
        return;
    }
    if (is_get && strcmp(target, "/api/random") == 0) {
        char v[16] = "32";
        query_get(query, "bytes", v, sizeof(v));
        long n = strtol(v, NULL, 10);
        if (n < 1 || n > 1024) {
            respond_json(fd, 400, "{\"ok\":false,\"error\":\"bytes must be 1..1024\"}");
            return;
        }
        uint8_t bytes[1024];
        if (vs_engine_read_full(c->engine, bytes, (size_t)n, 1000) != 0) {
            vs_status_t st;
            char reasons[256], body[512];
            vs_engine_get_status(c->engine, &st);
            vs_reasons_str(st.reasons, reasons, sizeof(reasons));
            snprintf(body, sizeof(body),
                     "{\"ok\":false,\"state\":\"%s\",\"reasons\":\"%s\","
                     "\"error\":\"%s\"}",
                     vs_state_name(st.state), reasons,
                     st.state == VS_STATE_FAILED ? "entropy source failed: fail closed"
                                                 : "no entropy available yet");
            respond_json(fd, 503, body);
            return;
        }
        char body[2200];
        int k = snprintf(body, sizeof(body), "{\"ok\":true,\"bytes\":%ld,\"hex\":\"", n);
        for (long i = 0; i < n; i++) {
            k += snprintf(body + k, sizeof(body) - (size_t)k, "%02x", bytes[i]);
        }
        snprintf(body + k, sizeof(body) - (size_t)k, "\"}");
        memset(bytes, 0, sizeof(bytes));
        respond_json(fd, 200, body);
        memset(body, 0, sizeof(body));
        return;
    }
    if (strncmp(target, "/api/", 5) == 0 && !is_post) {
        respond_json(fd, 405, "{\"error\":\"use POST\"}");
        return;
    }
    if (is_post && strcmp(target, "/api/reset") == 0) {
        vs_engine_reset(c->engine);
        reply_status(c, fd, 200);
        return;
    }
    if (is_post && strcmp(target, "/api/repair") == 0) {
        if (vs_engine_clear_faults(c->engine) != 0) {
            respond_json(fd, 403, "{\"error\":\"demo controls disabled (start qrngd with -D)\"}");
            return;
        }
        vs_engine_reset(c->engine);
        reply_status(c, fd, 200);
        return;
    }
    if (is_post && strcmp(target, "/api/stress") == 0) {
        char v[8] = "1";
        query_get(query, "on", v, sizeof(v));
        if (vs_engine_set_stress(c->engine, v[0] == '1') != 0) {
            respond_json(fd, 403, "{\"error\":\"demo controls disabled (start qrngd with -D)\"}");
            return;
        }
        reply_status(c, fd, 200);
        return;
    }
    if (is_post && strcmp(target, "/api/fault") == 0) {
        char type[32] = "", v[32] = "0";
        query_get(query, "type", type, sizeof(type));
        query_get(query, "value", v, sizeof(v));
        unsigned f = strcmp(type, "laser") == 0 ? VS_FAULT_LASER :
                     strcmp(type, "stuck") == 0 ? VS_FAULT_STUCK :
                     strcmp(type, "saturation") == 0 ? VS_FAULT_SATURATION :
                     strcmp(type, "interference") == 0 ? VS_FAULT_INTERFERENCE :
                     strcmp(type, "stall") == 0 ? VS_FAULT_STALL : 0;
        if (!f) {
            respond_json(fd, 400, "{\"error\":\"type must be laser|stuck|saturation|interference|stall\"}");
            return;
        }
        if (vs_engine_set_fault(c->engine, f, strtod(v, NULL)) != 0) {
            if (errno == EPERM) {
                respond_json(fd, 403, "{\"error\":\"demo controls disabled (start qrngd with -D)\"}");
            } else {
                respond_json(fd, 400, "{\"error\":\"invalid value\"}");
            }
            return;
        }
        reply_status(c, fd, 200);
        return;
    }
    respond_json(fd, 404, "{\"error\":\"not found\"}");
}

static void *http_main(void *arg)
{
    http_ctx_t *c = arg;
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = c->prio;
    (void)pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
    for (;;) {
        int fd = accept(c->fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        struct timeval tv = { 2, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        handle(c, fd);
        close(fd);
    }
    return NULL;
}

int vs_http_start(vs_engine_t *e, const char *bind_addr, int port, int prio)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, bind_addr, &a.sin_addr) != 1 ||
        bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 16) != 0) {
        close(fd);
        return -1;
    }
    http_ctx_t *c = calloc(1, sizeof(*c));
    if (!c) {
        close(fd);
        return -1;
    }
    c->engine = e;
    c->fd = fd;
    c->prio = prio;
    pthread_t th;
    if (pthread_create(&th, NULL, http_main, c) != 0) {
        close(fd);
        free(c);
        return -1;
    }
    pthread_detach(th);
    return 0;
}
