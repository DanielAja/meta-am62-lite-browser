/*
 * SPDX-License-Identifier: MIT
 *
 * test_wan_proxy.c - Comprehensive Unit Tests & Benchmarks for am62-wan-proxy
 */

#define _POSIX_C_SOURCE 200809L

#include "am62_fastcdc.h"
#include "am62_tile_delta.h"
#include "am62_wan_mux.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failures = 0;

#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg));    \
            g_failures++;                                                          \
            return;                                                                \
        }                                                                          \
    } while (0)

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint64_t xorshift64(uint64_t *state) {
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

/* Fill buffer with realistic synthetic Angular JS/JSON bundle content */
static void fill_angular_bundle(uint8_t *buf, size_t len, uint64_t seed) {
    uint64_t st = seed;
    size_t pos = 0U;
    uint32_t mod_id = 0U;

    while (pos < len) {
        char tmp[256];
        uint64_t r = xorshift64(&st);
        int n = snprintf(
            tmp, sizeof(tmp),
            "export const ngMod_%04u={id:%u,ts:%llu,route:'/hmi/panel/%u',metrics:[%.2f,%.2f],hash:'%08llx'};\n",
            mod_id, mod_id, (unsigned long long)(r & 0xFFFFFULL),
            (unsigned)(r % 64U),
            (double)(r % 1000U) * 0.1,
            (double)((r >> 16) % 1000U) * 0.1,
            (unsigned long long)(r >> 24));
        if (n <= 0) {
            break;
        }
        size_t copy_len = (size_t)n;
        if (pos + copy_len > len) {
            copy_len = len - pos;
        }
        memcpy(buf + pos, tmp, copy_len);
        pos += copy_len;
        mod_id++;
    }
}

static void test_fastcdc_and_dedup(void) {
    printf("[TEST 1] FastCDC Gear-Hash Throughput, Exact Round-Trip & Dedup Ratio\n");

    /* 1A. Benchmark raw Gear-hash chunking throughput on 16 MiB buffer */
    const size_t bench_size = 16U * 1024U * 1024U;
    uint8_t *bench_buf = (uint8_t *)malloc(bench_size);
    CHECK(bench_buf != NULL, "malloc bench_buf");
    uint64_t st = 0xCAFEBABE12345678ULL;
    for (size_t i = 0; i < bench_size; i += 8U) {
        uint64_t v = xorshift64(&st);
        memcpy(bench_buf + i, &v, 8U);
    }

    double t0 = now_sec();
    size_t pos = 0U;
    size_t chunks = 0U;
    while (pos < bench_size) {
        size_t c = am62_fastcdc_cut(bench_buf + pos, bench_size - pos);
        CHECK(c >= AM62_CDC_MIN_CHUNK || pos + c == bench_size, "chunk >= MIN_CHUNK");
        CHECK(c <= AM62_CDC_MAX_CHUNK, "chunk <= MAX_CHUNK");
        pos += c;
        chunks++;
    }
    double t1 = now_sec();
    double mib_s = ((double)bench_size / (1024.0 * 1024.0)) / (t1 - t0);
    double avg_chunk = (double)bench_size / (double)chunks;
    printf("  -> Gear-Hash FastCDC throughput: %.1f MiB/s (chunks=%zu, avg=%.0f B)\n",
           mib_s, chunks, avg_chunk);
    CHECK(avg_chunk > 2500.0 && avg_chunk < 7000.0, "average chunk size near 4 KiB target");
    free(bench_buf);

    /* 1B. Synchronized LRU round-trip & dedup ratio on 512 KiB Angular JS/JSON bundle */
    const size_t bundle_size = 512U * 1024U;
    const size_t wire_cap = bundle_size + 65536U;
    uint8_t *bundle = (uint8_t *)malloc(bundle_size);
    uint8_t *bundle_mod = (uint8_t *)malloc(bundle_size);
    uint8_t *wire = (uint8_t *)malloc(wire_cap);
    uint8_t *decoded = (uint8_t *)malloc(bundle_size);
    CHECK(bundle && bundle_mod && wire && decoded, "malloc bundle buffers");

    fill_angular_bundle(bundle, bundle_size, 0x1122334455667788ULL);

    am62_cdc_store_t enc, dec;
    CHECK(am62_cdc_store_init(&enc, AM62_CDC_DEFAULT_SLOTS) == AM62_CDC_OK, "enc init");
    CHECK(am62_cdc_store_init(&dec, AM62_CDC_DEFAULT_SLOTS) == AM62_CDC_OK, "dec init");

    /* Pass 1: Cold cache */
    size_t wire_len1 = 0U, dec_len1 = 0U;
    CHECK(am62_cdc_encode_stream(&enc, bundle, bundle_size, wire, wire_cap, &wire_len1) == AM62_CDC_OK,
          "cold encode");
    CHECK(am62_cdc_decode_stream(&dec, wire, wire_len1, decoded, bundle_size, &dec_len1) == AM62_CDC_OK,
          "cold decode");
    CHECK(dec_len1 == bundle_size && memcmp(bundle, decoded, bundle_size) == 0,
          "cold round-trip bit-exact");

    /* Pass 2: Warm cache, identical Angular bundle reload */
    size_t wire_len2 = 0U, dec_len2 = 0U;
    CHECK(am62_cdc_encode_stream(&enc, bundle, bundle_size, wire, wire_cap, &wire_len2) == AM62_CDC_OK,
          "warm identical encode");
    CHECK(am62_cdc_decode_stream(&dec, wire, wire_len2, decoded, bundle_size, &dec_len2) == AM62_CDC_OK,
          "warm identical decode");
    CHECK(dec_len2 == bundle_size && memcmp(bundle, decoded, bundle_size) == 0,
          "warm identical round-trip bit-exact");

    double pure_ratio = (double)bundle_size / (double)wire_len2;
    printf("  -> Repeated Angular bundle (512 KiB): wire=%zu B -> %.1f:1 dedup ratio\n",
           wire_len2, pure_ratio);
    CHECK(pure_ratio >= 200.0, "pure repeat dedup ratio >= 200:1");

    /* Pass 3: Mutated Angular bundle (dynamic JSON telemetry update in 2 small regions) */
    memcpy(bundle_mod, bundle, bundle_size);
    memcpy(bundle_mod + 12345, "LIVE_TELEMETRY_UPDATE_V2", 24);
    memcpy(bundle_mod + 300000, "ANGULAR_SESSION_TOKEN_99", 24);

    size_t wire_len3 = 0U, dec_len3 = 0U;
    CHECK(am62_cdc_encode_stream(&enc, bundle_mod, bundle_size, wire, wire_cap, &wire_len3) == AM62_CDC_OK,
          "mutated encode");
    CHECK(am62_cdc_decode_stream(&dec, wire, wire_len3, decoded, bundle_size, &dec_len3) == AM62_CDC_OK,
          "mutated decode");
    CHECK(dec_len3 == bundle_size && memcmp(bundle_mod, decoded, bundle_size) == 0,
          "mutated round-trip bit-exact");

    double delta_ratio = (double)bundle_size / (double)wire_len3;
    printf("  -> Mutated Angular bundle (512 KiB, 2 live edits): wire=%zu B -> %.1f:1 dedup ratio\n",
           wire_len3, delta_ratio);
    CHECK(delta_ratio >= 20.0, "mutated bundle dedup ratio >= 20:1");

    /* Pass 4: LRU eviction lockstep stress test (64 slots, 512 KiB stream > 64 chunks) */
    am62_cdc_store_t enc_small, dec_small;
    CHECK(am62_cdc_store_init(&enc_small, 64U) == AM62_CDC_OK, "small enc init");
    CHECK(am62_cdc_store_init(&dec_small, 64U) == AM62_CDC_OK, "small dec init");
    for (int round = 0; round < 3; ++round) {
        size_t wl = 0U, dl = 0U;
        CHECK(am62_cdc_encode_stream(&enc_small, bundle, bundle_size, wire, wire_cap, &wl) == AM62_CDC_OK,
              "eviction encode");
        CHECK(am62_cdc_decode_stream(&dec_small, wire, wl, decoded, bundle_size, &dl) == AM62_CDC_OK,
              "eviction decode");
        CHECK(dl == bundle_size && memcmp(bundle, decoded, bundle_size) == 0,
              "eviction round-trip bit-exact");
    }

    am62_cdc_store_destroy(&enc_small);
    am62_cdc_store_destroy(&dec_small);
    am62_cdc_store_destroy(&enc);
    am62_cdc_store_destroy(&dec);
    free(bundle);
    free(bundle_mod);
    free(wire);
    free(decoded);
    printf("  [PASS] FastCDC + Synchronized LRU verified.\n\n");
}

static void test_neon_tile_delta(void) {
    printf("[TEST 2] ARM64 NEON 64x64 Tile-Delta & Motion Physics Guard\n");

    const uint32_t W = 1280U;
    const uint32_t H = 720U;
    const size_t frame_bytes = (size_t)W * H;
    uint8_t *prev = (uint8_t *)malloc(frame_bytes);
    uint8_t *cur = (uint8_t *)malloc(frame_bytes);
    uint8_t *recon = (uint8_t *)malloc(frame_bytes);
    uint8_t *pkt = (uint8_t *)malloc(frame_bytes + 4096U);
    CHECK(prev && cur && recon && pkt, "malloc 720p frames");

    /* Generate realistic static HMI dashboard luma plane */
    uint64_t st = 0x9876543210ABCDEFULL;
    for (size_t i = 0; i < frame_bytes; ++i) {
        prev[i] = (uint8_t)((i * 3U + (xorshift64(&st) & 7U)) & 0xFFU);
    }

    /* Test 2A: Low-motion HMI (5% motion = 12 of 240 tiles changed) */
    memcpy(cur, prev, frame_bytes);
    uint32_t tiles_x = (W + 63U) / 64U; /* 20 */
    for (uint32_t t = 0; t < 12U; ++t) {
        uint32_t tx = (t * 3U) % tiles_x;
        uint32_t ty = (t * 2U) % 12U;
        uint32_t x0 = tx * 64U;
        uint32_t y0 = ty * 64U;
        uint32_t th = (y0 + 64U <= H) ? 64U : (H - y0);
        for (uint32_t y = 0; y < th; ++y) {
            for (uint32_t x = 0; x < 64U; ++x) {
                cur[(size_t)(y0 + y) * W + (x0 + x)] ^= (uint8_t)(0x5AU ^ (x + y));
            }
        }
    }

    am62_tile_config_t cfg = { .max_motion_ratio = 0.15f };
    am62_tile_stats_t stats;
    size_t pkt_len = 0U;

    const int iters = 200;
    double t0 = now_sec();
    am62_tile_status_t rc = AM62_TILE_OK;
    for (int i = 0; i < iters; ++i) {
        rc = am62_tile_delta_encode(prev, cur, W, H, W, &cfg, pkt, frame_bytes + 4096U, &pkt_len, &stats);
    }
    double t1 = now_sec();
    double avg_ms = ((t1 - t0) * 1000.0) / (double)iters;

    CHECK(rc == AM62_TILE_OK, "5% motion returns AM62_TILE_OK");
    CHECK(stats.total_tiles == 240U, "720p has 240 tiles");
    CHECK(stats.changed_tiles == 12U, "12 changed tiles detected");

    double reduction = (double)frame_bytes / (double)pkt_len;
    printf("  -> 720p HMI (5%% motion, %u/%u tiles): %zu -> %zu B (%.1f:1 reduction), encode=%.3f ms\n",
           stats.changed_tiles, stats.total_tiles, frame_bytes, pkt_len, reduction, avg_ms);
    CHECK(reduction >= 15.0, "5% motion reduction >= 15:1");

    memcpy(recon, prev, frame_bytes);
    CHECK(am62_tile_delta_apply(recon, W, H, W, pkt, pkt_len) == AM62_TILE_OK, "apply 720p delta");
    CHECK(memcmp(recon, cur, frame_bytes) == 0, "720p reconstruction bit-exact");

    /* Test 2B: Full-motion video (40% motion = 96 of 240 tiles changed) -> H.264 passthrough */
    memcpy(cur, prev, frame_bytes);
    for (uint32_t t = 0; t < 96U; ++t) {
        uint32_t tx = t % tiles_x;
        uint32_t ty = t / tiles_x;
        uint32_t x0 = tx * 64U;
        uint32_t y0 = ty * 64U;
        cur[(size_t)y0 * W + x0] ^= 0xFFU;
    }

    size_t pkt_len_hi = 0U;
    am62_tile_status_t rc_hi = am62_tile_delta_encode(
        prev, cur, W, H, W, &cfg, pkt, frame_bytes + 4096U, &pkt_len_hi, &stats);
    CHECK(rc_hi == AM62_TILE_USE_H264_PASSTHROUGH, "40% motion triggers AM62_TILE_USE_H264_PASSTHROUGH");
    printf("  -> 720p Video (40%% motion): triggered AM62_TILE_USE_H264_PASSTHROUGH (early exit at %u/%u tiles)\n",
           stats.changed_tiles, stats.total_tiles);

    /* Test 2C: 1024x600 edge-tile alignment check (bottom row height = 24) */
    const uint32_t W2 = 1024U, H2 = 600U;
    memcpy(cur, prev, (size_t)W2 * H2);
    /* Modify bottom-right partial edge tile (tx=15, ty=9, y=576..599) */
    for (uint32_t y = 576U; y < 600U; ++y) {
        for (uint32_t x = 960U; x < 1024U; ++x) {
            cur[(size_t)y * W2 + x] ^= 0x33U;
        }
    }
    CHECK(am62_tile_delta_encode(prev, cur, W2, H2, W2, &cfg, pkt, frame_bytes + 4096U, &pkt_len, &stats) == AM62_TILE_OK,
          "1024x600 edge tile encode");
    memcpy(recon, prev, (size_t)W2 * H2);
    CHECK(am62_tile_delta_apply(recon, W2, H2, W2, pkt, pkt_len) == AM62_TILE_OK,
          "1024x600 edge tile apply");
    CHECK(memcmp(recon, cur, (size_t)W2 * H2) == 0, "1024x600 edge tile bit-exact");

    free(prev);
    free(cur);
    free(recon);
    free(pkt);
    printf("  [PASS] NEON Tile-Delta + Motion Guard verified.\n\n");
}

static void test_mux_priority_and_crc32c(void) {
    printf("[TEST 3] Priority-Multiplexed Wire Framer & Hardware CRC32C\n");

    /* 3A. Castagnoli CRC32C check vector */
    const uint8_t vec[] = "123456789";
    uint32_t crc = am62_crc32c(vec, 9U);
    printf("  -> CRC32C(\"123456789\") = 0x%08X (expected 0xE3069283)\n", crc);
    CHECK(crc == 0xE3069283U, "CRC32C check vector matches 0xE3069283");

    /* Verify DSCP values */
    CHECK(am62_mux_dscp_for_prio(AM62_PRIO_INTERACTIVE) == AM62_DSCP_EF, "DSCP EF for interactive");
    CHECK(am62_mux_dscp_for_prio(AM62_PRIO_BULK) == AM62_DSCP_AF41, "DSCP AF41 for bulk");

    /* 3B. Strict priority preemption: 64 bulk frames vs 1 interactive Angular API frame */
    am62_mux_scheduler_t sched;
    am62_mux_scheduler_init(&sched);

    static uint8_t bulk_payloads[64][32];
    for (uint16_t i = 0; i < 64U; ++i) {
        memset(bulk_payloads[i], (int)(0x40U + i), sizeof(bulk_payloads[i]));
        CHECK(am62_mux_enqueue(&sched, AM62_PRIO_BULK, 0U, (uint16_t)(100U + i),
                               bulk_payloads[i], (uint16_t)sizeof(bulk_payloads[i])) == AM62_MUX_OK,
              "enqueue bulk frame");
    }

    const uint8_t asset_payload[] = "angular-main.js-chunk";
    const uint8_t api_payload[] = "{\"event\":\"touch\",\"x\":412,\"y\":288}";
    CHECK(am62_mux_enqueue(&sched, AM62_PRIO_ASSET, AM62_MUX_FLAG_CDC, 200U,
                           asset_payload, (uint16_t)sizeof(asset_payload)) == AM62_MUX_OK,
          "enqueue asset frame");
    CHECK(am62_mux_enqueue(&sched, AM62_PRIO_INTERACTIVE, AM62_MUX_FLAG_HTTP_REQ, 1U,
                           api_payload, (uint16_t)sizeof(api_payload)) == AM62_MUX_OK,
          "enqueue interactive frame");

    am62_mux_frame_t f;
    CHECK(am62_mux_dequeue(&sched, &f) == AM62_MUX_OK, "dequeue 1st");
    CHECK(f.prio == AM62_PRIO_INTERACTIVE && f.stream_id == 1U,
          "Priority 0 interactive frame preempts all 64 bulk frames");

    CHECK(am62_mux_dequeue(&sched, &f) == AM62_MUX_OK, "dequeue 2nd");
    CHECK(f.prio == AM62_PRIO_ASSET && f.stream_id == 200U,
          "Priority 1 asset frame dequeues before bulk");

    for (uint16_t i = 0; i < 64U; ++i) {
        CHECK(am62_mux_dequeue(&sched, &f) == AM62_MUX_OK, "dequeue bulk");
        CHECK(f.prio == AM62_PRIO_BULK && f.stream_id == (uint16_t)(100U + i) && f.seq == i,
              "bulk frames dequeue in strict FIFO order");
    }
    CHECK(am62_mux_dequeue(&sched, &f) == AM62_MUX_ERR_EMPTY, "scheduler empty after drain");
    printf("  -> Strict priority preemption: Priority 0 preempted 64 queued Priority 2 frames\n");

    /* 3C. Wire encode/decode + single-bit corruption rejection */
    am62_mux_frame_t tx;
    tx.prio = AM62_PRIO_INTERACTIVE;
    tx.flags = AM62_MUX_FLAG_HTTP_REQ | AM62_MUX_FLAG_ZSTD;
    tx.stream_id = 42U;
    tx.seq = 7U;
    tx.payload = api_payload;
    tx.payload_len = (uint16_t)sizeof(api_payload);

    uint8_t wire[256];
    size_t wire_len = 0U;
    CHECK(am62_mux_encode_frame(&tx, wire, sizeof(wire), &wire_len) == AM62_MUX_OK, "encode wire frame");

    am62_mux_hdr_t rx_hdr;
    uint8_t rx_payload[256];
    size_t rx_len = 0U, consumed = 0U;
    CHECK(am62_mux_decode_frame(wire, wire_len, &rx_hdr, rx_payload, sizeof(rx_payload), &rx_len, &consumed) == AM62_MUX_OK,
          "decode wire frame");
    CHECK(consumed == wire_len && rx_len == sizeof(api_payload) &&
          memcmp(rx_payload, api_payload, rx_len) == 0,
          "wire frame payload bit-exact");
    CHECK(rx_hdr.stream_id == 42U && rx_hdr.seq == 7U &&
          (rx_hdr.prio_flags & AM62_MUX_PRIO_MASK) == AM62_PRIO_INTERACTIVE,
          "wire header fields match");

    /* Flip 1 bit in header (byte 2), payload (byte 10), and CRC trailer (last byte) */
    size_t flip_offsets[3] = { 2U, AM62_MUX_HDR_SIZE + 2U, wire_len - 1U };
    for (int i = 0; i < 3; ++i) {
        wire[flip_offsets[i]] ^= 0x04U;
        am62_mux_status_t st = am62_mux_decode_frame(
            wire, wire_len, &rx_hdr, rx_payload, sizeof(rx_payload), &rx_len, &consumed);
        CHECK(st == AM62_MUX_ERR_CRC, "single-bit corruption rejected with AM62_MUX_ERR_CRC");
        wire[flip_offsets[i]] ^= 0x04U;
    }
    printf("  -> Wire framing (8B hdr + 4B CRC32C) & single-bit corruption rejection verified\n");
    printf("  [PASS] Priority Mux + CRC32C verified.\n\n");
}

int main(void) {
    printf("=== am62-wan-proxy Unit Tests & Benchmarks ===\n");
#if defined(__aarch64__) || defined(_M_ARM64)
    printf("Platform: ARM64 NEON enabled");
#else
    printf("Platform: Portable C11 fallback");
#endif
#if defined(__ARM_FEATURE_CRC32)
    printf(" | Hardware CRC32C (__crc32cd/__crc32cb)\n");
#else
    printf(" | Software CRC32C (256-entry table)\n");
#endif
#ifdef HAVE_ZSTD
    printf("Compression: Zstd enabled\n\n");
#else
    printf("Compression: Zstd optional (passthrough mode)\n\n");
#endif

    test_fastcdc_and_dedup();
    test_neon_tile_delta();
    test_mux_priority_and_crc32c();

    if (g_failures == 0) {
        printf("ALL TESTS PASSED (0 failures).\n");
        return 0;
    }
    fprintf(stderr, "TESTS FAILED (%d failures).\n", g_failures);
    return 1;
}
