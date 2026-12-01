/*
 * am62_rx_bridge.c - TI AM62x SW-RLNC Receiver, Lock-Free Ring & Telemetry Bridge
 *
 * Runs on TI AM62x (512 MB RAM, Cortex-A53):
 *   1. Receives 12-byte framed systematic + SW-RLNC repair packets from AM64 PPD.
 *   2. Performs O(1) zero-copy fast-path delivery on loss-free streams, and
 *      ARM64 NEON vqtbl1q_u8 progressive Gauss-Jordan recovery on packet loss.
 *   3. Pushes recovered H.264 Annex-B payloads through a 64-byte cache-aligned
 *      lock-free SPSC ring with adaptive spin + condvar wakeup (0% idle CPU,
 *      <20 us active latency) to local UDP loopback or stdout for GStreamer.
 *   4. Sends 12-byte reverse health telemetry (interval-EWMA packet loss,
 *      measured decode/pipeline EWMA in 0.1 ms units, and free RAM from
 *      /proc/meminfo) back to the AM64 shaper every 100 ms.
 *   5. Multiplexes lightweight hole-punch geometry control endpoints over both:
 *        - Loopback HTTP (http://127.0.0.1:47292/video/rect, /video/stats, /health)
 *          with full CORS/OPTIONS support for <am62-video> Web Component
 *        - Optional Unix domain socket (/run/am62-video-bridge.sock)
 *
 * SPDX-License-Identifier: MIT
 */

#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "am62_dmabuf_pool.h"
#include "am62_gf256.h"
#include "am62_h264_decoder.h"
#include "am62_nv12_pack.h"
#include "am62_proto.h"
#include "am62_raw_transport.h"
#include "am62_spsc_ring.h"
#include "am62_sw_rlnc.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <sys/mman.h>
#endif
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static bool try_mlockall_pages(void) {
#ifdef __linux__
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == 0) {
        return true;
    }
    fprintf(stderr,
            "[am62-rx-bridge] warning: mlockall(MCL_CURRENT|MCL_FUTURE) failed (%s); "
            "continuing unlocked (raise RLIMIT_MEMLOCK or CAP_IPC_LOCK to pin rings/CMA)\n",
            strerror(errno));
    return false;
#else
    return false;
#endif
}

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    /* Omit SA_RESTART so SIGINT/SIGTERM breaks blocking poll() immediately */
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}

typedef struct {
    uint16_t len;
    uint64_t enqueue_us;
    uint8_t  data[AM62_RLNC_MAX_SYM];
} pkt_slot_t;

#define POOL_SLOTS 128u
AM62_SPSC_DEFINE(am62_idx_ring_t, uint32_t, POOL_SLOTS)

typedef struct {
    pkt_slot_t       pool[POOL_SLOTS];
    am62_idx_ring_t  free_ring;
    am62_idx_ring_t  ready_ring;

    /* Event-driven consumer wakeup (0% idle CPU, zero lock overhead during bursts) */
    pthread_mutex_t  wake_mu;
    pthread_cond_t   wake_cv;
    _Atomic bool     consumer_sleeping;
    _Atomic uint32_t consumer_ewma_x10; /* Ring sojourn/tx EWMA in 0.1 ms units */

    int              out_fd;
    struct sockaddr_in out_addr;
    bool             use_stdout;
    bool             mlock_active;
    bool             raw_cobs_mode;

    /* Optional in-process slice-threaded H.264 decoder + direct CMA DMA-BUF pool */
    bool                    use_inproc_dec;
    uint32_t                dec_threads;
    am62_h264_thread_mode_t dec_thread_mode;
    am62_dmabuf_pool_t      dmabuf_pool;
    am62_h264_dec_t        *h264_dec;

    /* Hole-punch geometry synced from browser <am62-video> shim */
    int32_t          rect_x, rect_y, rect_w, rect_h, rect_z_order;
    bool             rect_visible;

    /* Optional external decoder EWMA (fed via POST /video/stats) */
    bool             ext_decode_valid;
    double           decode_ewma_ms;
    double           loss_ewma_pm;

    /* Raw COBS link diagnostics */
    am62_raw_rx_t    raw_rx;
} bridge_state_t;

static uint16_t read_free_ram_mb(void) {
#ifdef __linux__
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 256u;
    char line[128];
    unsigned long avail_kb = 0;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "MemAvailable: %lu kB", &avail_kb) == 1) {
            break;
        }
    }
    fclose(f);
    return (uint16_t)(avail_kb / 1024ul);
#else
    return 256u;
#endif
}

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static uint64_t now_ms(void) {
    return now_us() / 1000ull;
}

static void on_rlnc_deliver(uint32_t sym_id,
                            const uint8_t *data,
                            uint16_t len,
                            void *user_ctx) {
    (void)sym_id;
    bridge_state_t *st = (bridge_state_t *)user_ctx;
    uint32_t idx = 0;
    if (!am62_idx_ring_t_pop(&st->free_ring, &idx)) {
        return; /* Backpressure drop if consumer stalled */
    }
    st->pool[idx].len = len;
    st->pool[idx].enqueue_us = now_us();
    if (len > 0) {
        memcpy(st->pool[idx].data, data, len);
    }
    am62_idx_ring_t_push(&st->ready_ring, idx);

    /* Ensure ring store is visible before checking consumer_sleeping */
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_load_explicit(&st->consumer_sleeping, memory_order_relaxed)) {
        pthread_mutex_lock(&st->wake_mu);
        pthread_cond_signal(&st->wake_cv);
        pthread_mutex_unlock(&st->wake_mu);
    }
}

static void *consumer_thread(void *arg) {
    bridge_state_t *st = (bridge_state_t *)arg;
    double sojourn_ewma_ms = 0.0;

    while (g_running) {
        uint32_t idx = 0;
        if (!am62_idx_ring_t_pop(&st->ready_ring, &idx)) {
            /* Adaptive short spin for <20 us burst latency before zero-CPU condvar sleep */
            bool got = false;
            for (int spin = 0; spin < 64 && g_running; spin++) {
                sched_yield();
                if (am62_idx_ring_t_pop(&st->ready_ring, &idx)) {
                    got = true;
                    break;
                }
            }
            if (!got) {
                pthread_mutex_lock(&st->wake_mu);
                atomic_store_explicit(&st->consumer_sleeping, true, memory_order_seq_cst);
                while (g_running && !am62_idx_ring_t_pop(&st->ready_ring, &idx)) {
                    pthread_cond_wait(&st->wake_cv, &st->wake_mu);
                }
                atomic_store_explicit(&st->consumer_sleeping, false, memory_order_relaxed);
                pthread_mutex_unlock(&st->wake_mu);
                if (!g_running && am62_idx_ring_t_approx_size(&st->ready_ring) == 0) {
                    break;
                }
            }
        }

        if (!g_running) {
            am62_idx_ring_t_push(&st->free_ring, idx);
            break;
        }

        uint64_t t_done = now_us();
        if (t_done >= st->pool[idx].enqueue_us) {
            double ms = (double)(t_done - st->pool[idx].enqueue_us) * 1e-3;
            sojourn_ewma_ms = (sojourn_ewma_ms == 0.0)
                                  ? ms
                                  : (0.85 * sojourn_ewma_ms + 0.15 * ms);
            uint32_t x10 = (uint32_t)(sojourn_ewma_ms * 10.0 + 0.5);
            if (x10 > 65535u) x10 = 65535u;
            atomic_store_explicit(&st->consumer_ewma_x10, x10, memory_order_relaxed);
        }

        if (st->use_inproc_dec && st->h264_dec) {
            (void)am62_h264_dec_feed(st->h264_dec,
                                     st->pool[idx].data,
                                     st->pool[idx].len,
                                     st->pool[idx].enqueue_us);
        }

        if (st->use_stdout) {
            (void)fwrite(st->pool[idx].data, 1, st->pool[idx].len, stdout);
            fflush(stdout);
        } else if (st->out_fd >= 0) {
            (void)sendto(st->out_fd, st->pool[idx].data, st->pool[idx].len, 0,
                         (const struct sockaddr *)&st->out_addr, sizeof(st->out_addr));
        }
        am62_idx_ring_t_push(&st->free_ring, idx);
    }
    return NULL;
}

/* ---------------- Lightweight Geometry & Stats Control Parser ---------------- */

static bool parse_json_int(const char *src, const char *key, int32_t *out) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(src, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p && (*p == ' ' || *p == '\t' || *p == ':')) p++;
    if (!*p || (*p != '-' && !isdigit((unsigned char)*p))) return false;
    *out = (int32_t)strtol(p, NULL, 10);
    return true;
}

static bool parse_json_double(const char *src, const char *key, double *out) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(src, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p && (*p == ' ' || *p == '\t' || *p == ':')) p++;
    if (!*p || (*p != '-' && *p != '.' && !isdigit((unsigned char)*p))) return false;
    *out = strtod(p, NULL);
    return true;
}

static bool parse_json_bool(const char *src, const char *key, bool *out) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(src, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p && (*p == ' ' || *p == '\t' || *p == ':')) p++;
    if (strncmp(p, "true", 4) == 0 || *p == '1') {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0 || *p == '0') {
        *out = false;
        return true;
    }
    return false;
}

static bool parse_query_int(const char *query, const char *key, int32_t *out) {
    size_t klen = strlen(key);
    const char *p = query;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            *out = (int32_t)strtol(p + klen + 1, NULL, 10);
            return true;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return false;
}

static bool parse_query_double(const char *query, const char *key, double *out) {
    size_t klen = strlen(key);
    const char *p = query;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            *out = strtod(p + klen + 1, NULL);
            return true;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return false;
}

static void apply_rect_update(bridge_state_t *st, const char *query, const char *body) {
    int32_t v = 0;
    bool vis = st->rect_visible;
    if (query) {
        if (parse_query_int(query, "x", &v))       st->rect_x = v;
        if (parse_query_int(query, "y", &v))       st->rect_y = v;
        if (parse_query_int(query, "w", &v))       st->rect_w = v;
        if (parse_query_int(query, "h", &v))       st->rect_h = v;
        if (parse_query_int(query, "zOrder", &v))  st->rect_z_order = v;
        if (parse_query_int(query, "visible", &v)) st->rect_visible = (v != 0);
    }
    if (body && *body) {
        if (parse_json_int(body, "x", &v))         st->rect_x = v;
        if (parse_json_int(body, "y", &v))         st->rect_y = v;
        if (parse_json_int(body, "w", &v))         st->rect_w = v;
        if (parse_json_int(body, "h", &v))         st->rect_h = v;
        if (parse_json_int(body, "zOrder", &v))    st->rect_z_order = v;
        if (parse_json_bool(body, "visible", &vis)) st->rect_visible = vis;
    }
}

static int setup_http_listener(uint16_t port) {
    if (port == 0) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0) {
        close(fd);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    return fd;
}

static int setup_unix_listener(const char *path) {
    if (!path || !*path) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
    unlink(path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0) {
        close(fd);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    return fd;
}

static void handle_http_client(int listen_fd, bridge_state_t *st, const am62_rlnc_dec_t *dec) {
    int cfd = accept(listen_fd, NULL, NULL);
    if (cfd < 0) return;

    struct timeval tv = { 0, 20000 }; /* 20 ms read timeout so RX loop never stalls */
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char req[2048];
    ssize_t n = recv(cfd, req, sizeof(req) - 1, 0);
    if (n <= 0) {
        close(cfd);
        return;
    }
    req[n] = '\0';

    char method[16] = { 0 };
    char uri[256] = { 0 };
    if (sscanf(req, "%15s %255s", method, uri) != 2) {
        close(cfd);
        return;
    }

    const char *cors =
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Content-Type\r\n"
        "Connection: close\r\n";

    char resp[1280];
    int rlen = 0;

    if (strcmp(method, "OPTIONS") == 0) {
        rlen = snprintf(resp, sizeof(resp),
                        "HTTP/1.1 204 No Content\r\n%sContent-Length: 0\r\n\r\n", cors);
    } else {
        char *qmark = strchr(uri, '?');
        const char *query = NULL;
        if (qmark) {
            *qmark = '\0';
            query = qmark + 1;
        }
        const char *body = strstr(req, "\r\n\r\n");
        body = body ? (body + 4) : "";

        char json[768];
        int jlen = 0;
        const char *status = "200 OK";

        if (strcmp(uri, "/video/rect") == 0) {
            if (strcmp(method, "POST") == 0 || query != NULL) {
                apply_rect_update(st, query, body);
            }
            jlen = snprintf(json, sizeof(json),
                            "{\"ok\":true,\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,"
                            "\"visible\":%s,\"zOrder\":%d}",
                            st->rect_x, st->rect_y, st->rect_w, st->rect_h,
                            st->rect_visible ? "true" : "false", st->rect_z_order);
        } else if (strcmp(uri, "/video/stats") == 0) {
            double dms = 0.0;
            bool updated = false;
            if (query && parse_query_double(query, "decode_ms", &dms)) updated = true;
            if (parse_json_double(body, "decode_ms", &dms)) updated = true;
            if (updated && dms >= 0.0 && dms < 1000.0) {
                st->decode_ewma_ms = st->ext_decode_valid
                                         ? (0.8 * st->decode_ewma_ms + 0.2 * dms)
                                         : dms;
                st->ext_decode_valid = true;
            }
            jlen = snprintf(json, sizeof(json),
                            "{\"ok\":true,\"decode_ms\":%.2f}", st->decode_ewma_ms);
        } else if (strcmp(uri, "/health") == 0) {
            uint16_t dec_x10 = st->use_inproc_dec && st->h264_dec &&
                                       am62_h264_dec_ewma_ms_x10(st->h264_dec) > 0
                                   ? am62_h264_dec_ewma_ms_x10(st->h264_dec)
                                   : (st->ext_decode_valid
                                          ? (uint16_t)(st->decode_ewma_ms * 10.0 + 0.5)
                                          : (uint16_t)atomic_load_explicit(&st->consumer_ewma_x10,
                                                                           memory_order_relaxed));
            const char *tmode = (st->use_inproc_dec && st->h264_dec)
                                    ? am62_h264_thread_mode_name(
                                          am62_h264_dec_effective_thread_mode(st->h264_dec))
                                    : am62_h264_thread_mode_name(st->dec_thread_mode);
            uint32_t eff_threads = (st->use_inproc_dec && st->h264_dec)
                                       ? am62_h264_dec_effective_threads(st->h264_dec)
                                       : st->dec_threads;
            uint64_t ss_fallbacks = (st->use_inproc_dec && st->h264_dec)
                                        ? am62_h264_dec_single_slice_fallbacks(st->h264_dec)
                                        : 0ull;
            jlen = snprintf(json, sizeof(json),
                            "{\"ok\":true,\"rx_sys\":%llu,\"rx_rep\":%llu,"
                            "\"recovered\":%llu,\"drops\":%llu,\"hist_cancels\":%llu,"
                            "\"loss_pm\":%.1f,\"decode_ms_x10\":%u,\"free_ram_mb\":%u,"
                            "\"mlock\":%s,\"raw_cobs\":%s,\"raw_crc_err\":%llu,"
                            "\"thread_mode\":\"%s\",\"threads\":%u,\"single_slice_fallbacks\":%llu,"
                            "\"rect\":{\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,\"visible\":%s}}",
                            (unsigned long long)dec->rx_systematic,
                            (unsigned long long)dec->rx_repair,
                            (unsigned long long)dec->recovered_symbols,
                            (unsigned long long)dec->unrecoverable_drops,
                            (unsigned long long)dec->hist_cancellations,
                            st->loss_ewma_pm, (unsigned)dec_x10, (unsigned)read_free_ram_mb(),
                            st->mlock_active ? "true" : "false",
                            st->raw_cobs_mode ? "true" : "false",
                            (unsigned long long)st->raw_rx.crc_errors,
                            tmode, (unsigned)eff_threads, (unsigned long long)ss_fallbacks,
                            st->rect_x, st->rect_y, st->rect_w, st->rect_h,
                            st->rect_visible ? "true" : "false");
        } else {
            status = "404 Not Found";
            jlen = snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"not_found\"}");
        }

        rlen = snprintf(resp, sizeof(resp),
                        "HTTP/1.1 %s\r\nContent-Type: application/json\r\n%s"
                        "Content-Length: %d\r\n\r\n%s",
                        status, cors, jlen, json);
    }

    if (rlen > 0) {
        (void)send(cfd, resp, (size_t)rlen, 0);
    }
    close(cfd);
}

static void handle_unix_client(int listen_fd, bridge_state_t *st) {
    int cfd = accept(listen_fd, NULL, NULL);
    if (cfd < 0) return;

    struct timeval tv = { 0, 10000 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char buf[512];
    ssize_t n = recv(cfd, buf, sizeof(buf) - 1, 0);
    if (n > 0) {
        buf[n] = '\0';
        if (strchr(buf, '{')) {
            apply_rect_update(st, NULL, buf);
        } else {
            int32_t x, y, w, h, vis;
            if (sscanf(buf, "%d %d %d %d %d", &x, &y, &w, &h, &vis) == 5) {
                st->rect_x = x;
                st->rect_y = y;
                st->rect_w = w;
                st->rect_h = h;
                st->rect_visible = (vis != 0);
            }
        }
        char out[256];
        int olen = snprintf(out, sizeof(out),
                            "{\"ok\":true,\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,\"visible\":%s}\n",
                            st->rect_x, st->rect_y, st->rect_w, st->rect_h,
                            st->rect_visible ? "true" : "false");
        if (olen > 0) {
            (void)send(cfd, out, (size_t)olen, 0);
        }
    }
    close(cfd);
}

static uint16_t current_decode_ms_x10(const bridge_state_t *st) {
    if (st->use_inproc_dec && st->h264_dec) {
        uint16_t dec_x10 = am62_h264_dec_ewma_ms_x10(st->h264_dec);
        if (dec_x10 > 0) {
            return dec_x10;
        }
    }
    if (st->ext_decode_valid) {
        return (uint16_t)(st->decode_ewma_ms * 10.0 + 0.5);
    }
    return (uint16_t)atomic_load_explicit(&st->consumer_ewma_x10, memory_order_relaxed);
}

static void dispatch_wire_packet(am62_rlnc_dec_t *dec, const uint8_t *pkt, size_t n) {
    if (n < sizeof(am62_pkt_hdr_t)) {
        return;
    }
    am62_pkt_hdr_t hdr;
    memcpy(&hdr, pkt, sizeof(hdr));
    if (hdr.magic_ver != AM62_HDR_MAKE_MAGIC()) {
        return;
    }
    uint16_t payload_len = ntohs(hdr.payload_len);
    uint32_t sym_id      = ntohl(hdr.sym_id);
    uint16_t win_off     = ntohs(hdr.win_base_off);
    uint16_t seed_or_ts  = ntohs(hdr.seed_or_ts);

    if (n < sizeof(hdr) + payload_len) {
        return;
    }
    uint8_t pkt_type = hdr.flags & 0x03u;
    const uint8_t *payload = pkt + sizeof(hdr);

    if (pkt_type == AM62_PKT_SYSTEMATIC) {
        am62_rlnc_dec_feed_systematic(dec, sym_id, payload, payload_len);
    } else if (pkt_type == AM62_PKT_REPAIR) {
        am62_rlnc_dec_feed_repair(dec, sym_id, win_off, seed_or_ts,
                                  payload, payload_len);
    }
}

typedef struct {
    am62_rlnc_dec_t *dec;
    uint64_t        *last_pkt_ms;
    bool            *have_peer;
} raw_dispatch_ctx_t;

static void on_raw_cobs_frame(const uint8_t *frame, size_t len, void *user_ctx) {
    raw_dispatch_ctx_t *ctx = (raw_dispatch_ctx_t *)user_ctx;
    *ctx->have_peer = true;
    *ctx->last_pkt_ms = now_ms();
    dispatch_wire_packet(ctx->dec, frame, len);
}

static bool parse_thread_mode(const char *arg, am62_h264_thread_mode_t *out) {
    if (!arg || !out) return false;
    if (strcmp(arg, "auto") == 0) {
        *out = AM62_THREAD_AUTO;
        return true;
    }
    if (strcmp(arg, "slice") == 0) {
        *out = AM62_THREAD_SLICE;
        return true;
    }
    if (strcmp(arg, "frame") == 0) {
        *out = AM62_THREAD_FRAME;
        return true;
    }
    return false;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [-l listen_port | -R raw_cobs_dev] [-o local_udp_port | -S (stdout)] "
            "[-w rlnc_win] [-g http_ctrl_port] [-u unix_sock_path] [-D WxH (inproc H264 dec)] "
            "[-t decode_threads(1..4)] [-M auto|slice|frame]\n"
            "  Defaults: -l 5004 -o 5006 -w 16 -g 47292 -u /run/am62-video-bridge.sock -t 4 -M auto\n",
            prog);
}

int main(int argc, char **argv) {
    uint16_t listen_port = 5004;
    uint16_t out_port = 5006;
    uint16_t ctrl_port = 47292;
    const char *unix_sock_path = "/run/am62-video-bridge.sock";
    const char *raw_dev_path = NULL;
    uint32_t rlnc_win = 16;
    bool use_stdout = false;
    uint32_t dec_w = 0, dec_h = 0;
    uint32_t dec_threads = 4u;
    am62_h264_thread_mode_t dec_thread_mode = AM62_THREAD_AUTO;

    int opt;
    while ((opt = getopt(argc, argv, "l:o:w:g:u:R:D:t:M:Sh")) != -1) {
        switch (opt) {
        case 'l': listen_port    = (uint16_t)atoi(optarg); break;
        case 'o': out_port       = (uint16_t)atoi(optarg); break;
        case 'w': rlnc_win       = (uint32_t)atoi(optarg); break;
        case 'g': ctrl_port      = (uint16_t)atoi(optarg); break;
        case 'u': unix_sock_path = optarg; break;
        case 'R': raw_dev_path   = optarg; break;
        case 'D':
            if (sscanf(optarg, "%ux%u", &dec_w, &dec_h) != 2) {
                dec_w = 1280u;
                dec_h = 720u;
            }
            break;
        case 't': {
            int t = atoi(optarg);
            if (t < 1) t = 1;
            if (t > 4) t = 4;
            dec_threads = (uint32_t)t;
            break;
        }
        case 'M':
            if (!parse_thread_mode(optarg, &dec_thread_mode)) {
                fprintf(stderr, "Invalid thread mode: %s (expected auto|slice|frame)\n", optarg);
                return 1;
            }
            break;
        case 'S': use_stdout     = true; break;
        default: usage(argv[0]); return (opt == 'h') ? 0 : 1;
        }
    }

    install_signals();
    am62_gf256_init();

    static bridge_state_t st;
    memset(&st, 0, sizeof(st));
    st.use_stdout = use_stdout;
    st.raw_cobs_mode = (raw_dev_path != NULL && *raw_dev_path != '\0');
    st.mlock_active = try_mlockall_pages();
    st.dec_threads = dec_threads;
    st.dec_thread_mode = dec_thread_mode;
    am62_raw_rx_init(&st.raw_rx);

    pthread_mutex_init(&st.wake_mu, NULL);
    pthread_cond_init(&st.wake_cv, NULL);
    atomic_init(&st.consumer_sleeping, false);
    atomic_init(&st.consumer_ewma_x10, 0);
    am62_idx_ring_t_init(&st.free_ring);
    am62_idx_ring_t_init(&st.ready_ring);
    for (uint32_t i = 0; i < POOL_SLOTS - 1u; i++) {
        am62_idx_ring_t_push(&st.free_ring, i);
    }

    if (dec_w > 0 && dec_h > 0) {
        if (am62_dmabuf_pool_init(&st.dmabuf_pool, dec_w, dec_h,
                                  AM62_DMABUF_DEFAULT_SLOTS, NULL)) {
            am62_h264_dec_cfg_t dcfg;
            memset(&dcfg, 0, sizeof(dcfg));
            dcfg.thread_count            = dec_threads;
            dcfg.thread_mode             = dec_thread_mode;
            dcfg.skip_loop_filter_nonref = false;
            dcfg.enable_direct_y         = true;
            dcfg.dmabuf_pool             = &st.dmabuf_pool;
            st.h264_dec = am62_h264_dec_create(&dcfg);
            if (st.h264_dec) {
                st.use_inproc_dec = true;
            } else {
                am62_dmabuf_pool_destroy(&st.dmabuf_pool);
            }
        }
    }

    int rx_fd = -1;
    bool raw_can_write = false;
    if (st.raw_cobs_mode) {
        rx_fd = open(raw_dev_path, O_RDWR | O_NONBLOCK | O_NOCTTY);
        if (rx_fd >= 0) {
            raw_can_write = true;
        } else {
            rx_fd = open(raw_dev_path, O_RDONLY | O_NONBLOCK | O_NOCTTY);
        }
        if (rx_fd < 0) {
            perror("open raw_cobs_dev");
            return 1;
        }
    } else {
        rx_fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (rx_fd < 0) {
            perror("socket");
            return 1;
        }
        int rcvbuf = 256 * 1024;
        setsockopt(rx_fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

        struct sockaddr_in bind_addr;
        memset(&bind_addr, 0, sizeof(bind_addr));
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_addr.s_addr = INADDR_ANY;
        bind_addr.sin_port = htons(listen_port);
        if (bind(rx_fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
            perror("bind");
            close(rx_fd);
            return 1;
        }
    }

    st.out_fd = -1;
    if (!use_stdout) {
        st.out_fd = socket(AF_INET, SOCK_DGRAM, 0);
        memset(&st.out_addr, 0, sizeof(st.out_addr));
        st.out_addr.sin_family = AF_INET;
        st.out_addr.sin_port = htons(out_port);
        inet_pton(AF_INET, "127.0.0.1", &st.out_addr.sin_addr);
    }

    int http_fd = setup_http_listener(ctrl_port);
    int unix_fd = setup_unix_listener(unix_sock_path);

    static am62_rlnc_dec_t dec;
    am62_rlnc_dec_init(&dec, rlnc_win, on_rlnc_deliver, &st);

    pthread_t cthread;
    pthread_create(&cthread, NULL, consumer_thread, &st);

    fprintf(stderr,
            "[am62-rx-bridge] backend=%s transport=%s mlock=%s dec=%s -> %s win=%u http=%d unix=%s\n",
            am62_gf256_backend_name(),
            st.raw_cobs_mode ? raw_dev_path : "udp",
            st.mlock_active ? "locked" : "unlocked",
            st.use_inproc_dec ? am62_h264_dec_backend_name() : "external",
            use_stdout ? "stdout" : "127.0.0.1", rlnc_win,
            (http_fd >= 0) ? (int)ctrl_port : 0,
            (unix_fd >= 0) ? unix_sock_path : "disabled");

    uint8_t wire[AM62_RAW_MAX_WIRE];
    uint64_t last_telem_ms = now_ms();
    uint64_t last_pkt_ms = 0;
    uint64_t prev_rx_sys = 0;
    uint64_t prev_rec = 0;
    uint64_t prev_drops = 0;
    struct sockaddr_in peer_addr;
    bool have_peer = false;
    raw_dispatch_ctx_t raw_ctx = { &dec, &last_pkt_ms, &have_peer };

    while (g_running) {
        struct pollfd pfds[3];
        nfds_t nfds = 0;
        pfds[nfds].fd = rx_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;

        int http_idx = -1;
        if (http_fd >= 0) {
            http_idx = (int)nfds;
            pfds[nfds].fd = http_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int unix_idx = -1;
        if (unix_fd >= 0) {
            unix_idx = (int)nfds;
            pfds[nfds].fd = unix_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int pr = poll(pfds, nfds, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (pr > 0 && (pfds[0].revents & POLLIN)) {
            if (st.raw_cobs_mode) {
                ssize_t n = read(rx_fd, wire, sizeof(wire));
                if (n > 0) {
                    (void)am62_raw_rx_feed(&st.raw_rx, wire, (size_t)n,
                                           on_raw_cobs_frame, &raw_ctx);
                }
            } else {
                socklen_t plen = sizeof(peer_addr);
                ssize_t n = recvfrom(rx_fd, wire, sizeof(wire), 0,
                                     (struct sockaddr *)&peer_addr, &plen);
                if (n >= (ssize_t)sizeof(am62_pkt_hdr_t)) {
                    have_peer = true;
                    last_pkt_ms = now_ms();
                    dispatch_wire_packet(&dec, wire, (size_t)n);
                }
            }
        }

        if (http_idx >= 0 && (pfds[http_idx].revents & POLLIN)) {
            handle_http_client(http_fd, &st, &dec);
        }
        if (unix_idx >= 0 && (pfds[unix_idx].revents & POLLIN)) {
            handle_unix_client(unix_fd, &st);
        }

        /* Send 12-byte reverse health telemetry to AM64 every 100 ms while active */
        uint64_t t = now_ms();
        if (have_peer && (t - last_pkt_ms <= 2000ull) && (t - last_telem_ms >= 100ull)) {
            last_telem_ms = t;

            uint64_t d_sys   = dec.rx_systematic - prev_rx_sys;
            uint64_t d_rec   = dec.recovered_symbols - prev_rec;
            uint64_t d_drops = dec.unrecoverable_drops - prev_drops;
            prev_rx_sys = dec.rx_systematic;
            prev_rec    = dec.recovered_symbols;
            prev_drops  = dec.unrecoverable_drops;

            uint64_t d_total = d_sys + d_rec + d_drops;
            double inst_loss_pm = d_total > 0
                ? ((double)(d_rec + d_drops) * 1000.0) / (double)d_total
                : 0.0;
            st.loss_ewma_pm = 0.7 * st.loss_ewma_pm + 0.3 * inst_loss_pm;
            uint16_t loss_pm = (uint16_t)(st.loss_ewma_pm + 0.5);
            if (loss_pm > 1000u) loss_pm = 1000u;

            uint16_t decode_x10 = current_decode_ms_x10(&st);

            am62_telemetry_t telem;
            telem.magic_ver     = AM62_HDR_MAKE_MAGIC();
            telem.flags         = AM62_PKT_TELEMETRY;
            telem.loss_permille = htons(loss_pm);
            telem.last_ack_sym  = htonl(dec.win_base);
            telem.decode_ms_x10 = htons(decode_x10);
            telem.free_ram_mb   = htons(read_free_ram_mb());

            if (st.raw_cobs_mode) {
                if (raw_can_write) {
                    uint8_t twire[AM62_RAW_COBS_MAX_ENC(sizeof(telem) + AM62_RAW_CRC_LEN)];
                    size_t tlen = am62_raw_encode_telemetry(&telem, twire, sizeof(twire));
                    if (tlen > 0) {
                        ssize_t wr = write(rx_fd, twire, tlen);
                        (void)wr;
                    }
                }
            } else {
                (void)sendto(rx_fd, &telem, sizeof(telem), MSG_DONTWAIT,
                             (const struct sockaddr *)&peer_addr, sizeof(peer_addr));
            }
        }
    }

    /* Wake consumer thread immediately for clean shutdown */
    pthread_mutex_lock(&st.wake_mu);
    pthread_cond_broadcast(&st.wake_cv);
    pthread_mutex_unlock(&st.wake_mu);
    pthread_join(cthread, NULL);

    if (st.h264_dec) {
        am62_h264_dec_flush(st.h264_dec);
        am62_h264_dec_destroy(st.h264_dec);
        st.h264_dec = NULL;
    }
    if (st.use_inproc_dec) {
        am62_dmabuf_pool_destroy(&st.dmabuf_pool);
    }

    pthread_cond_destroy(&st.wake_cv);
    pthread_mutex_destroy(&st.wake_mu);
    close(rx_fd);
    if (st.out_fd >= 0) close(st.out_fd);
    if (http_fd >= 0) close(http_fd);
    if (unix_fd >= 0) {
        close(unix_fd);
        if (unix_sock_path && *unix_sock_path) {
            unlink(unix_sock_path);
        }
    }
    return 0;
}
