/*
 * test_r5f_pacer.c - Host deterministic simulation, verification & benchmark harness
 *                    for the TI AM64x Cortex-R5F sub-microsecond hardware pacer
 *
 * Tests:
 *   1. 10,000-packet paced burst: exact bitrate accuracy (< 0.5% error) &
 *      sub-microsecond departure deadline adherence (< 1 us p99 & max jitter)
 *   2. Priority bypass (AM62_FLAG_KEYFRAME preemption) & stale disposable expiry
 *   3. Zero-alloc COBS + CRC16-CCITT wire framing round-trip, corruption checks,
 *      and real wall-clock throughput benchmark (MiB/s)
 *   4. Multi-threaded lock-free A53 -> R5F IPC ring stress test (200,000 packets)
 *
 * SPDX-License-Identifier: MIT
 */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "am64_r5f_ipc.h"
#include "am64_r5f_pacer.h"

/* --------------------------------------------------------------------------
 * Utilities
 * -------------------------------------------------------------------------- */
static uint64_t wall_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* --------------------------------------------------------------------------
 * Deterministic Virtual AM64x GTC Hardware Simulator (200 MHz = 5 ns/tick)
 * -------------------------------------------------------------------------- */
#define SIM_TX_RECORD_MAX 16384u

typedef struct {
    uint64_t tx_ns;
    uint32_t wire_len;
    uint32_t decoded_seq;
    uint8_t  flags;
} sim_tx_rec_t;

typedef struct {
    uint64_t      ticks;
    uint32_t      freq_hz;
    uint32_t      rng;
    uint64_t      tx_count;
    uint64_t      tx_wire_bytes;
    uint64_t      first_tx_ns;
    uint64_t      last_tx_ns;
    bool          verify_cobs;
    bool          record_seq;
    sim_tx_rec_t *records;
    uint32_t      records_cap;
    uint32_t      records_len;
} sim_hw_ctx_t;

static uint64_t sim_read_ticks(void *vctx) {
    sim_hw_ctx_t *ctx = (sim_hw_ctx_t *)vctx;
    /* Simulate 1-tick GTC read latency (5 ns at 200 MHz) */
    ctx->ticks += 1ull;
    return ctx->ticks;
}

static uint64_t sim_wait_until_ticks(void *vctx, uint64_t target_ticks) {
    sim_hw_ctx_t *ctx = (sim_hw_ctx_t *)vctx;
    if (ctx->ticks < target_ticks) {
        /* Simulate realistic 800 MHz R5F GTC poll-loop quantization: 0..15 ticks (0..75 ns) */
        uint64_t poll_overshoot = (uint64_t)(xorshift32(&ctx->rng) & 0x0Fu);
        ctx->ticks = target_ticks + poll_overshoot;
    }
    return ctx->ticks;
}

static int sim_tx_wire_frame(void *vctx, const uint8_t *frame, uint32_t len, uint8_t flags) {
    sim_hw_ctx_t *ctx = (sim_hw_ctx_t *)vctx;
    uint64_t now_ns = am64_r5f_ticks_to_ns(ctx->ticks, ctx->freq_hz);

    if (ctx->tx_count == 0ull) {
        ctx->first_tx_ns = now_ns;
    }
    ctx->last_tx_ns = now_ns;
    ctx->tx_count++;
    ctx->tx_wire_bytes += (uint64_t)len;

    uint32_t decoded_seq = 0u;
    if (ctx->verify_cobs) {
        uint8_t dec[AM64_R5F_MAX_PKT_BYTES];
        int dec_len = am64_r5f_cobs_crc16_decode(frame, len, dec, sizeof(dec));
        if (dec_len < 4) {
            fprintf(stderr, "FAIL: wire frame COBS+CRC16 decode failed (len=%u)\n", len);
            abort();
        }
        memcpy(&decoded_seq, dec, sizeof(uint32_t));
    }

    if (ctx->record_seq && ctx->records != NULL && ctx->records_len < ctx->records_cap) {
        ctx->records[ctx->records_len].tx_ns       = now_ns;
        ctx->records[ctx->records_len].wire_len    = len;
        ctx->records[ctx->records_len].decoded_seq = decoded_seq;
        ctx->records[ctx->records_len].flags       = flags;
        ctx->records_len++;
    }

    /* Simulate DMA descriptor kick latency: 8 ticks (40 ns) */
    ctx->ticks += 8ull;
    return 0;
}

/* --------------------------------------------------------------------------
 * Test 1: 10,000-packet paced burst (exact bitrate accuracy & < 1 us jitter)
 * -------------------------------------------------------------------------- */
static void run_paced_burst_case(uint32_t target_bps,
                                 uint32_t gtc_freq_hz,
                                 uint32_t num_pkts,
                                 uint16_t payload_len) {
    am64_r5f_ipc_shm_t *shm = calloc(1, sizeof(*shm));
    am64_r5f_pacer_t   *pacer = calloc(1, sizeof(*pacer));
    assert(shm != NULL && pacer != NULL);

    /* Zero burst credit for strict smooth inter-packet pacing measurement */
    am64_r5f_ipc_init(shm, target_bps, 0u, 50000u, gtc_freq_hz);

    sim_hw_ctx_t hw_ctx = {
        .ticks       = 1000000ull,
        .freq_hz     = gtc_freq_hz,
        .rng         = 0xC0FFEE11u ^ target_bps,
        .verify_cobs = true,
    };

    am64_r5f_hw_ops_t ops = {
        .ctx                = &hw_ctx,
        .counter_freq_hz    = gtc_freq_hz,
        .read_counter_ticks = sim_read_ticks,
        .wait_until_ticks   = sim_wait_until_ticks,
        .tx_wire_frame      = sim_tx_wire_frame,
    };

    am64_r5f_pacer_init(pacer, shm, &ops);

    uint8_t payload[AM64_R5F_MAX_PKT_BYTES];
    uint32_t prng = 0x12345678u;
    for (uint16_t i = 0; i < payload_len; i++) {
        payload[i] = (uint8_t)(xorshift32(&prng) & 0xFFu);
    }

    uint32_t pushed = 0u;
    while (hw_ctx.tx_count < num_pkts) {
        /* Keep IPC ring fed from A53 side */
        uint64_t now_ns = am64_r5f_ticks_to_ns(hw_ctx.ticks, gtc_freq_hz);
        while (pushed < num_pkts && am64_r5f_ipc_lo_depth(shm) < 256u) {
            memcpy(payload, &pushed, sizeof(uint32_t));
            bool ok = am64_r5f_ipc_push(shm, payload, payload_len,
                                        AM62_PKT_SYSTEMATIC | AM62_FLAG_REF_FRAME,
                                        AM64_R5F_PRIO_REF, now_ns, 0u, pushed);
            assert(ok);
            pushed++;
        }

        am64_r5f_step_res_t res = am64_r5f_pacer_step(pacer, true);
        assert(res == AM64_PACER_SENT);
    }

    /* Final telemetry check via shared IPC header */
    uint64_t ipc_paced  = am64_ipc_load_relaxed_u64(&shm->telem.pkts_paced);
    uint64_t ipc_framed = am64_ipc_load_relaxed_u64(&shm->telem.bytes_framed);
    uint32_t ipc_p99    = am64_ipc_load_relaxed_u32(&shm->telem.p99_jitter_ns);
    uint32_t ipc_max    = am64_ipc_load_relaxed_u32(&shm->telem.max_jitter_ns);
    uint32_t ipc_mean   = am64_ipc_load_relaxed_u32(&shm->telem.mean_jitter_ns);

    assert(ipc_paced == num_pkts);
    assert(ipc_framed == hw_ctx.tx_wire_bytes);

    /* Bitrate measured from start of first packet to end of last packet's wire time */
    double elapsed_sec = (double)(pacer->next_tx_ns - hw_ctx.first_tx_ns) / 1e9;
    double actual_bps  = ((double)hw_ctx.tx_wire_bytes * 8.0) / elapsed_sec;
    double err_pct     = fabs(actual_bps - (double)target_bps) * 100.0 / (double)target_bps;

    printf("  [PASS] %u pkts @ %.3f Mbps (GTC %u MHz): actual=%.6f Mbps, err=%.5f%%, "
           "jitter mean=%u ns p99=%u ns max=%u ns\n",
           num_pkts, (double)target_bps / 1e6, gtc_freq_hz / 1000000u,
           actual_bps / 1e6, err_pct, ipc_mean, ipc_p99, ipc_max);

    assert(err_pct < 0.5);
    assert(ipc_p99 < 1000u);
    assert(ipc_max < 1000u);

    free(pacer);
    free(shm);
}

static void test_paced_burst_10k(void) {
    printf("[Test 1] 10,000-packet hardware-paced burst accuracy & sub-us jitter...\n");
    /* Standard 10 Mbps over 200 MHz AM64x GTC */
    run_paced_burst_case(10000000u, 200000000u, 10000u, 1372u);
    /* Non-round bitrate 7,654,321 bps over 250 MHz PRU-ICSSG IEP0 (stresses fixed-point rem) */
    run_paced_burst_case(7654321u, 250000000u, 10000u, 1360u);
}

/* --------------------------------------------------------------------------
 * Test 2: Priority Bypass (AM62_FLAG_KEYFRAME) & Stale Disposable Expiry
 * -------------------------------------------------------------------------- */
static void test_priority_bypass_and_expiry(void) {
    printf("[Test 2] Keyframe priority bypass & deterministic stale disposable expiry...\n");

    am64_r5f_ipc_shm_t *shm   = calloc(1, sizeof(*shm));
    am64_r5f_pacer_t   *pacer = calloc(1, sizeof(*pacer));
    sim_tx_rec_t       *recs  = calloc(128, sizeof(*recs));
    assert(shm != NULL && pacer != NULL && recs != NULL);

    /* 2 Mbps link: ~5.5 ms per 1372 B packet so waiting packets age visibly */
    am64_r5f_ipc_init(shm, 2000000u, 0u, 15000u, 200000000u);

    sim_hw_ctx_t hw_ctx = {
        .ticks       = 2000000ull, /* t = 10 ms */
        .freq_hz     = 200000000u,
        .rng         = 0x55AA33CCu,
        .verify_cobs = true,
        .record_seq  = true,
        .records     = recs,
        .records_cap = 128u,
    };

    am64_r5f_hw_ops_t ops = {
        .ctx                = &hw_ctx,
        .counter_freq_hz    = 200000000u,
        .read_counter_ticks = sim_read_ticks,
        .wait_until_ticks   = sim_wait_until_ticks,
        .tx_wire_frame      = sim_tx_wire_frame,
    };

    am64_r5f_pacer_init(pacer, shm, &ops);

    uint8_t buf[256];
    memset(buf, 0xA5, sizeof(buf));
    uint64_t t0_ns = am64_r5f_ticks_to_ns(hw_ctx.ticks, hw_ctx.freq_hz);

    /* Part A: Enqueue 5 normal reference packets (seq 1..5), then 2 keyframes (seq 100, 101):
     *   - seq 100 routed via express ring (am64_r5f_ipc_push)
     *   - seq 101 pushed into normal ring (am64_r5f_ipc_push_lo) to test TCM promotion! */
    for (uint32_t seq = 1u; seq <= 5u; seq++) {
        memcpy(buf, &seq, sizeof(seq));
        assert(am64_r5f_ipc_push(shm, buf, 200u, AM62_FLAG_REF_FRAME,
                                 AM64_R5F_PRIO_REF, t0_ns, 0u, seq));
    }
    uint32_t kf1 = 100u;
    memcpy(buf, &kf1, sizeof(kf1));
    assert(am64_r5f_ipc_push(shm, buf, 200u, AM62_FLAG_KEYFRAME,
                             AM64_R5F_PRIO_CRITICAL, t0_ns, 0u, kf1));

    uint32_t kf2 = 101u;
    memcpy(buf, &kf2, sizeof(kf2));
    assert(am64_r5f_ipc_push_lo(shm, buf, 200u, AM62_FLAG_KEYFRAME,
                                AM64_R5F_PRIO_CRITICAL, t0_ns, 0u, kf2));

    /* Drain all 7 packets: both keyframes MUST preempt all 5 reference packets! */
    for (int i = 0; i < 7; i++) {
        assert(am64_r5f_pacer_step(pacer, true) == AM64_PACER_SENT);
    }

    assert(hw_ctx.records_len == 7u);
    assert(recs[0].decoded_seq == 100u && (recs[0].flags & AM62_FLAG_KEYFRAME));
    assert(recs[1].decoded_seq == 101u && (recs[1].flags & AM62_FLAG_KEYFRAME));
    for (uint32_t i = 0u; i < 5u; i++) {
        assert(recs[2u + i].decoded_seq == i + 1u);
    }
    assert(am64_ipc_load_relaxed_u64(&shm->telem.pkts_hi_preempt) == 2ull);

    /* Part B: Stale disposable expiry vs protected ref/keyframe packets */
    uint64_t t_enq_ns = am64_r5f_ticks_to_ns(hw_ctx.ticks, hw_ctx.freq_hz);

    /* Push 4 disposable frames with max_age_us = 2000 us (2 ms) */
    for (uint32_t seq = 200u; seq < 204u; seq++) {
        memcpy(buf, &seq, sizeof(seq));
        assert(am64_r5f_ipc_push(shm, buf, 200u, AM64_R5F_FLAG_DISPOSABLE,
                                 AM64_R5F_PRIO_DISPOSABLE, t_enq_ns, 2000u, seq));
    }
    /* Push 1 reference frame with same old timestamp (must NEVER be dropped!) */
    uint32_t ref_seq = 300u;
    memcpy(buf, &ref_seq, sizeof(ref_seq));
    assert(am64_r5f_ipc_push(shm, buf, 200u, AM62_FLAG_REF_FRAME,
                             AM64_R5F_PRIO_REF, t_enq_ns, 2000u, ref_seq));
    /* Push 1 fresh disposable frame with generous max_age_us = 20000 us (20 ms) */
    uint32_t fresh_seq = 301u;
    memcpy(buf, &fresh_seq, sizeof(fresh_seq));
    assert(am64_r5f_ipc_push(shm, buf, 200u, AM64_R5F_FLAG_DISPOSABLE,
                             AM64_R5F_PRIO_DISPOSABLE, t_enq_ns, 20000u, fresh_seq));

    /* Advance GTC clock by 5 ms (1,000,000 ticks @ 200 MHz) -> seq 200..203 are stale! */
    hw_ctx.ticks += 1000000ull;

    /* Run pacer until idle */
    int guard = 0;
    while (guard++ < 32) {
        am64_r5f_step_res_t r = am64_r5f_pacer_step(pacer, true);
        if (r == AM64_PACER_IDLE) {
            break;
        }
    }

    uint64_t stale_drops = am64_ipc_load_relaxed_u64(&shm->telem.pkts_stale_dropped);
    assert(stale_drops == 4ull);
    assert(hw_ctx.records_len == 9u);
    assert(recs[7].decoded_seq == 300u); /* Reference frame survived */
    assert(recs[8].decoded_seq == 301u); /* Fresh disposable frame survived */

    /* Confirm none of stale seq 200..203 ever hit the wire */
    for (uint32_t i = 0u; i < hw_ctx.records_len; i++) {
        assert(recs[i].decoded_seq < 200u || recs[i].decoded_seq >= 204u);
    }

    printf("  [PASS] Keyframes seq=100,101 preempted 5 queued P-frames; "
           "4/4 stale disposable frames dropped in TCM; ref + fresh survived.\n");

    free(recs);
    free(pacer);
    free(shm);
}

/* --------------------------------------------------------------------------
 * Test 3: Zero-alloc COBS + CRC16-CCITT round-trip, negative checks & bench
 * -------------------------------------------------------------------------- */
static void verify_cobs_roundtrip(const uint8_t *in, size_t len) {
    uint8_t wire[AM64_R5F_MAX_WIRE_FRAME];
    uint8_t out[AM64_R5F_MAX_PKT_BYTES];

    size_t wlen = am64_r5f_cobs_crc16_encode(in, len, wire, sizeof(wire));
    assert(wlen >= len + 4u && wlen <= sizeof(wire));

    /* Verify strict COBS invariant: zero 0x00 bytes before final delimiter */
    for (size_t i = 0u; i + 1u < wlen; i++) {
        assert(wire[i] != 0x00u);
    }
    assert(wire[wlen - 1u] == 0x00u);

    int dlen = am64_r5f_cobs_crc16_decode(wire, wlen, out, sizeof(out));
    assert(dlen == (int)len);
    if (len > 0u) {
        assert(memcmp(in, out, len) == 0);
    }

    /* Negative test: flip a bit in body -> must be rejected by CRC16 or COBS */
    if (wlen > 4u) {
        wire[wlen / 2u] ^= 0x01u;
        if (wire[wlen / 2u] == 0x00u) {
            wire[wlen / 2u] = 0x02u;
        }
        assert(am64_r5f_cobs_crc16_decode(wire, wlen, out, sizeof(out)) == -1);
    }
}

static void test_cobs_crc16_and_bench(void) {
    printf("[Test 3] Zero-alloc COBS + CRC16-CCITT round-trip & throughput benchmark...\n");

    /* Standard CRC16-CCITT-FALSE check vector: "123456789" -> 0x29B1 */
    const uint8_t check_vec[] = "123456789";
    uint16_t crc_check = am64_r5f_crc16_ccitt(check_vec, 9u);
    assert(crc_check == 0x29B1u);

    uint8_t buf[AM64_R5F_MAX_PKT_BYTES];

    /* Edge cases: 0 B, 1 B, all-zeros, all-0xFF, exact 253/254/255/256 B COBS runs */
    verify_cobs_roundtrip(buf, 0u);
    buf[0] = 0x00u; verify_cobs_roundtrip(buf, 1u);
    buf[0] = 0xFFu; verify_cobs_roundtrip(buf, 1u);

    memset(buf, 0x00u, 512u); verify_cobs_roundtrip(buf, 512u);
    memset(buf, 0xFFu, 512u); verify_cobs_roundtrip(buf, 512u);
    memset(buf, 0x42u, 256u);
    verify_cobs_roundtrip(buf, 252u);
    verify_cobs_roundtrip(buf, 253u);
    verify_cobs_roundtrip(buf, 254u);
    verify_cobs_roundtrip(buf, 255u);
    verify_cobs_roundtrip(buf, 256u);

    /* Truncation & inner-zero rejection */
    uint8_t wire[AM64_R5F_MAX_WIRE_FRAME];
    uint8_t dec[AM64_R5F_MAX_PKT_BYTES];
    size_t wlen = am64_r5f_cobs_crc16_encode(buf, 64u, wire, sizeof(wire));
    assert(am64_r5f_cobs_crc16_decode(wire, wlen - 3u, dec, sizeof(dec)) == -1);
    wire[10] = 0x00u;
    assert(am64_r5f_cobs_crc16_decode(wire, wlen, dec, sizeof(dec)) == -1);

    /* Random payloads across MTU range including 1360 B and 1472 B */
    uint32_t rng = 0xDEADBEEFu;
    for (int trial = 0; trial < 256; trial++) {
        size_t len = (trial == 0) ? 1360u : (trial == 1) ? 1472u : (size_t)(xorshift32(&rng) % 1472u);
        for (size_t i = 0; i < len; i++) {
            buf[i] = (uint8_t)(xorshift32(&rng) & 0xFFu);
        }
        verify_cobs_roundtrip(buf, len);
    }

    /* Throughput benchmark: 200,000 x 1,360 B packets (~259.4 MiB raw payload) */
    const uint32_t iters = 200000u;
    const size_t pkt_len = 1360u;
    for (size_t i = 0; i < pkt_len; i++) {
        buf[i] = (uint8_t)((i * 37u + 11u) & 0xFFu);
    }

    volatile uint64_t sink = 0ull;
    uint64_t t0 = wall_now_ns();
    for (uint32_t i = 0u; i < iters; i++) {
        buf[0] = (uint8_t)(i & 0xFFu);
        size_t flen = am64_r5f_cobs_crc16_encode(buf, pkt_len, wire, sizeof(wire));
        sink += (uint64_t)flen + wire[flen - 2u];
    }
    uint64_t t1 = wall_now_ns();

    double sec = (double)(t1 - t0) / 1e9;
    double raw_mib = ((double)iters * (double)pkt_len) / (1024.0 * 1024.0);
    double mib_s = raw_mib / sec;
    double ns_per_pkt = (double)(t1 - t0) / (double)iters;

    printf("  [PASS] CRC16-CCITT check=0x%04X, all COBS edge cases verified; "
           "bench (%u x 1360 B): %.1f MiB/s (%.1f ns/pkt, sink=%" PRIu64 ")\n",
           crc_check, iters, mib_s, ns_per_pkt, (uint64_t)sink);
}

/* --------------------------------------------------------------------------
 * Test 4: Multi-threaded Lock-Free A53 -> R5F IPC Ring Stress Test
 * -------------------------------------------------------------------------- */
typedef struct {
    am64_r5f_ipc_shm_t *shm;
    uint32_t            total_lo;
    uint32_t            total_hi;
    uint64_t            elapsed_ns;
} ipc_stress_ctx_t;

static void *a53_producer_thread(void *arg) {
    ipc_stress_ctx_t *ctx = (ipc_stress_ctx_t *)arg;
    uint8_t payload[64];
    uint32_t lo_seq = 0u;
    uint32_t hi_seq = 0u;

    uint64_t t0 = wall_now_ns();
    while (lo_seq < ctx->total_lo || hi_seq < ctx->total_hi) {
        if (hi_seq < ctx->total_hi && ((lo_seq & 0x0Fu) == 0u || lo_seq == ctx->total_lo)) {
            memset(payload, (int)(hi_seq & 0xFFu), sizeof(payload));
            memcpy(payload, &hi_seq, sizeof(hi_seq));
            if (am64_r5f_ipc_push(ctx->shm, payload, sizeof(payload),
                                  AM62_FLAG_KEYFRAME, AM64_R5F_PRIO_CRITICAL,
                                  hi_seq, 0u, hi_seq)) {
                hi_seq++;
            }
        }
        if (lo_seq < ctx->total_lo) {
            memset(payload, (int)((lo_seq ^ 0x5Au) & 0xFFu), sizeof(payload));
            memcpy(payload, &lo_seq, sizeof(lo_seq));
            if (am64_r5f_ipc_push(ctx->shm, payload, sizeof(payload),
                                  AM62_FLAG_REF_FRAME, AM64_R5F_PRIO_REF,
                                  lo_seq, 0u, lo_seq)) {
                lo_seq++;
            }
        }
    }
    ctx->elapsed_ns = wall_now_ns() - t0;
    return NULL;
}

static void test_ipc_ring_stress(void) {
    printf("[Test 4] Lock-free A53 -> R5F IPC ring stress test (200,000 packets)...\n");

    am64_r5f_ipc_shm_t *shm = calloc(1, sizeof(*shm));
    assert(shm != NULL);
    am64_r5f_ipc_init(shm, 10000000u, 2048u, 10000u, 200000000u);

    ipc_stress_ctx_t ctx = {
        .shm      = shm,
        .total_lo = 180000u,
        .total_hi = 20000u,
    };

    pthread_t prod_tid;
    int rc = pthread_create(&prod_tid, NULL, a53_producer_thread, &ctx);
    assert(rc == 0);

    uint32_t rx_lo = 0u;
    uint32_t rx_hi = 0u;
    am64_r5f_slot_t slot;

    uint64_t t0 = wall_now_ns();
    while (rx_lo < ctx.total_lo || rx_hi < ctx.total_hi) {
        if (am64_r5f_ipc_pop_hi(shm, &slot)) {
            uint32_t s = 0u;
            memcpy(&s, slot.data, sizeof(s));
            assert(slot.seq == rx_hi);
            assert(s == rx_hi);
            assert(slot.payload_len == 64u);
            assert(slot.data[63] == (uint8_t)(rx_hi & 0xFFu));
            assert((slot.flags & AM62_FLAG_KEYFRAME) != 0u);
            rx_hi++;
        }
        if (am64_r5f_ipc_pop_lo(shm, &slot)) {
            uint32_t s = 0u;
            memcpy(&s, slot.data, sizeof(s));
            assert(slot.seq == rx_lo);
            assert(s == rx_lo);
            assert(slot.payload_len == 64u);
            assert(slot.data[63] == (uint8_t)((rx_lo ^ 0x5Au) & 0xFFu));
            rx_lo++;
        }
    }
    uint64_t t1 = wall_now_ns();

    pthread_join(prod_tid, NULL);

    uint32_t total = ctx.total_lo + ctx.total_hi;
    double sec = (double)(t1 - t0) / 1e9;
    double mpps = ((double)total / 1e6) / sec;

    assert(rx_lo == ctx.total_lo && rx_hi == ctx.total_hi);
    assert(am64_r5f_ipc_lo_depth(shm) == 0u);
    assert(am64_r5f_ipc_hi_depth(shm) == 0u);

    printf("  [PASS] %u packets (180k lo + 20k hi) transferred lock-free with 0 errors "
           "in %.2f ms (%.2f Mpps)\n",
           total, sec * 1e3, mpps);

    free(shm);
}

int main(void) {
    printf("=== TI AM64x Cortex-R5F Sub-Microsecond Hardware Pacer Test Suite ===\n");
    printf("IPC Shared-Memory Footprint: %zu bytes (%.2f MiB / 2.00 MiB carveout)\n",
           sizeof(am64_r5f_ipc_shm_t),
           (double)sizeof(am64_r5f_ipc_shm_t) / (1024.0 * 1024.0));
    printf("R5F TCM Pacer State Size:    %zu bytes (%.1f KiB / 64.0 KiB BTCM)\n\n",
           sizeof(am64_r5f_pacer_t),
           (double)sizeof(am64_r5f_pacer_t) / 1024.0);

    test_paced_burst_10k();
    test_priority_bypass_and_expiry();
    test_cobs_crc16_and_bench();
    test_ipc_ring_stress();

    printf("\n=== ALL AM64 R5F PACER TESTS & BENCHMARKS PASSED ===\n");
    return 0;
}
