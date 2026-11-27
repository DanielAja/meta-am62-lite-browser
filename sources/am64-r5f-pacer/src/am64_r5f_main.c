/*
 * am64_r5f_main.c - Bare-metal / TI MCU+ SDK Cortex-R5F entry point for AM64x
 *
 * Target: TI AM64x MAIN_R5FSS0_CORE0 (ARMv7-R Cortex-R5F @ 800 MHz, 64 KiB TCM)
 *
 * Hardware Peripherals Wired:
 *   1. Main Global Timebase Counter (GTC) @ 0x00A90000 (200 MHz = 5 ns/tick)
 *      - Used for lock-free 64-bit sub-microsecond departure deadlines.
 *   2. PRU-ICSSG0 IEP0 Timer @ 0x3002E000 (optional 200/250 MHz hardware strobe)
 *      - Compile with -DAM64_R5F_USE_IEP0 to pace directly off PRU-ICSSG0 IEP0.
 *   3. Shared DDR IPC Carveout @ 0xA5000000 (2 MiB, no-map in Linux DT overlay,
 *      mapped Non-Cacheable Normal Shareable in R5F MPU).
 *   4. PPD TX Hardware Hook:
 *      - Default weak symbol `am64_r5f_board_tx_dma()` writes to MAIN_UART1
 *        (0x02810000, 16550 THR/LSR) or can be overridden by TI MCU+ SDK
 *        PKTDMA/BCDMA (`UDMA_ringQueueRaw`) / MCSPI DMA driver.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>

#include "am64_r5f_ipc.h"
#include "am64_r5f_pacer.h"

#if defined(__arm__) || defined(__ARM_ARCH_7R__)

/* ==========================================================================
 * TI AM64x Register Map Annotations (Ref: TI SPRUIM2 AM64x TRM)
 * ========================================================================== */

/* Main Global Timebase Counter (GTC) - 200 MHz default clock */
#define AM64_GTC_BASE               0x00A90000u
#define AM64_GTC_CFG1_CNTCR         (*(volatile uint32_t *)(AM64_GTC_BASE + 0x000u))
#define AM64_GTC_CFG1_CNTCV_LO      (*(volatile uint32_t *)(AM64_GTC_BASE + 0x008u))
#define AM64_GTC_CFG1_CNTCV_HI      (*(volatile uint32_t *)(AM64_GTC_BASE + 0x00Cu))
#define AM64_GTC_CFG1_CNTFID0       (*(volatile uint32_t *)(AM64_GTC_BASE + 0x020u))
#define AM64_GTC_CNTCR_EN_BIT       (1u << 0)

/* PRU-ICSSG0 Industrial Ethernet Peripheral Timer 0 (IEP0) */
#define AM64_ICSSG0_IEP0_BASE       0x3002E000u
#define AM64_IEP0_GLOBAL_CFG        (*(volatile uint32_t *)(AM64_ICSSG0_IEP0_BASE + 0x00u))
#define AM64_IEP0_COUNT_LO          (*(volatile uint32_t *)(AM64_ICSSG0_IEP0_BASE + 0x10u))
#define AM64_IEP0_COUNT_HI          (*(volatile uint32_t *)(AM64_ICSSG0_IEP0_BASE + 0x14u))
#define AM64_IEP0_CMP_CFG           (*(volatile uint32_t *)(AM64_ICSSG0_IEP0_BASE + 0x40u))
#define AM64_IEP0_CFG_ENABLE        (1u << 0)
#define AM64_IEP0_DEFAULT_INC_1     (1u << 4) /* Raw 200/250 MHz tick increment */

/* MAIN_UART1 (high-baud PPD serial fallback; override with PKTDMA/MCSPI in MCU+ SDK) */
#define AM64_MAIN_UART1_BASE        0x02810000u
#define AM64_UART1_THR              (*(volatile uint32_t *)(AM64_MAIN_UART1_BASE + 0x00u))
#define AM64_UART1_LSR              (*(volatile uint32_t *)(AM64_MAIN_UART1_BASE + 0x14u))
#define AM64_UART_LSR_TX_FIFO_E     (1u << 5) /* TX holding register empty */

/* MAIN_MCSPI0 base reference for high-speed SPI PPD bridge */
#define AM64_MAIN_MCSPI0_BASE       0x20100000u

/* ==========================================================================
 * Linux remoteproc ELF Resource Table (.resource_table)
 * Allows `ti_k3_r5_remoteproc` to load & boot this firmware on remoteproc0.
 * ========================================================================== */
#define RPROC_RSC_TRACE             2u

typedef struct __attribute__((packed)) {
    uint32_t ver;
    uint32_t num;
    uint32_t reserved[2];
    uint32_t offset[1];
    struct {
        uint32_t type;
        uint32_t da;
        uint32_t len;
        uint32_t reserved;
        uint8_t  name[32];
    } trace;
} am64_r5f_rsc_table_t;

static char g_r5f_trace_buf[2048] __attribute__((section(".bss.tracebuf"), aligned(64)));

__attribute__((section(".resource_table"), used))
const am64_r5f_rsc_table_t g_am64_r5f_rsc_table = {
    .ver = 1u,
    .num = 1u,
    .reserved = {0u, 0u},
    .offset = { offsetof(am64_r5f_rsc_table_t, trace) },
    .trace = {
        .type = RPROC_RSC_TRACE,
        .da   = (uint32_t)(uintptr_t)g_r5f_trace_buf,
        .len  = sizeof(g_r5f_trace_buf),
        .reserved = 0u,
        .name = "r5f0-0-ppd-pacer",
    },
};

/* Place pacer state (including 36 KiB TCM queues + COBS buffer) in BTCM */
static am64_r5f_pacer_t g_pacer __attribute__((section(".bss.tcm"), aligned(64)));

/* ==========================================================================
 * Hardware Counter Accessors (Lock-free 64-bit hi-lo-hi rollover-safe read)
 * ========================================================================== */
static uint64_t am64_read_gtc_ticks(void *ctx) {
    (void)ctx;
    uint32_t hi0, lo, hi1;
    do {
        hi0 = AM64_GTC_CFG1_CNTCV_HI;
        lo  = AM64_GTC_CFG1_CNTCV_LO;
        hi1 = AM64_GTC_CFG1_CNTCV_HI;
    } while (hi0 != hi1);
    return (((uint64_t)hi1) << 32) | (uint64_t)lo;
}

#ifdef AM64_R5F_USE_IEP0
static uint64_t am64_read_iep0_ticks(void *ctx) {
    (void)ctx;
    uint32_t hi0, lo, hi1;
    do {
        hi0 = AM64_IEP0_COUNT_HI;
        lo  = AM64_IEP0_COUNT_LO;
        hi1 = AM64_IEP0_COUNT_HI;
    } while (hi0 != hi1);
    return (((uint64_t)hi1) << 32) | (uint64_t)lo;
}
#endif

static uint64_t am64_wait_until_hw_ticks(void *ctx, uint64_t target_ticks) {
    uint64_t (*reader)(void *) = (uint64_t (*)(void *))ctx;
    uint64_t now;
    do {
        now = reader(NULL);
    } while (now < target_ticks);
    return now;
}

/* ==========================================================================
 * PPD TX Hardware Hook (Weak default: MAIN_UART1; override with PKTDMA/MCSPI)
 * ========================================================================== */
__attribute__((weak))
int am64_r5f_board_tx_dma(const uint8_t *frame, uint32_t len, uint8_t flags) {
    (void)flags;
    /* In TI MCU+ SDK builds, override this symbol with UDMA/PKTDMA ring push
     * (BCDMA TX channel -> MCSPI0/UART1/PRU-ICSSG TX FIFO) for zero-CPU-copy TX. */
    for (uint32_t i = 0u; i < len; i++) {
        while ((AM64_UART1_LSR & AM64_UART_LSR_TX_FIFO_E) == 0u) {
            /* Spin until TX holding register accepts next byte */
        }
        AM64_UART1_THR = (uint32_t)frame[i];
    }
    return 0;
}

static int am64_hw_tx_wire_frame(void *ctx, const uint8_t *frame, uint32_t len, uint8_t flags) {
    (void)ctx;
    return am64_r5f_board_tx_dma(frame, len, flags);
}

/* ==========================================================================
 * Cortex-R5F Entry Point
 * ========================================================================== */
int main(void) {
    am64_r5f_ipc_shm_t *shm = (am64_r5f_ipc_shm_t *)(uintptr_t)AM64_R5F_IPC_PHYS_ADDR;

    /* Ensure hardware timer is enabled */
#ifdef AM64_R5F_USE_IEP0
    AM64_IEP0_GLOBAL_CFG = AM64_IEP0_CFG_ENABLE | AM64_IEP0_DEFAULT_INC_1;
    uint64_t (*tick_fn)(void *) = am64_read_iep0_ticks;
    uint32_t freq_hz = 250000000u; /* PRU-ICSSG0 IEP0 @ 250 MHz (4 ns/tick) */
#else
    if ((AM64_GTC_CFG1_CNTCR & AM64_GTC_CNTCR_EN_BIT) == 0u) {
        AM64_GTC_CFG1_CNTCR |= AM64_GTC_CNTCR_EN_BIT;
    }
    uint64_t (*tick_fn)(void *) = am64_read_gtc_ticks;
    uint32_t freq_hz = AM64_GTC_CFG1_CNTFID0;
    if (freq_hz == 0u) {
        freq_hz = 200000000u; /* Default AM64x GTC 200 MHz (5 ns/tick) */
    }
#endif

    /* Wait for Linux Cortex-A53 (`am64-ppd-shaper`) to initialize IPC magic */
    am64_ipc_store_release_u32(&shm->telem.r5f_state, AM64_R5F_STATE_INIT);
    while (am64_ipc_load_acquire_u32((const am64_ipc_u32_t *)&shm->ctrl.magic) !=
           AM64_R5F_IPC_MAGIC) {
        __asm__ volatile("nop");
    }

    uint32_t ipc_freq = am64_ipc_load_relaxed_u32(&shm->ctrl.gtc_freq_hz);
    if (ipc_freq >= 1000000u) {
        freq_hz = ipc_freq;
    }

    am64_r5f_hw_ops_t hw = {
        .ctx                = (void *)tick_fn,
        .counter_freq_hz    = freq_hz,
        .read_counter_ticks = tick_fn,
        .wait_until_ticks   = am64_wait_until_hw_ticks,
        .tx_wire_frame      = am64_hw_tx_wire_frame,
    };

    am64_r5f_pacer_init(&g_pacer, shm, &hw);

    /* Hard real-time pacing loop in TCM */
    for (;;) {
        uint32_t ctrl = am64_ipc_load_acquire_u32(&shm->ctrl.control_flags);
        if ((ctrl & AM64_R5F_CTRL_SHUTDOWN) != 0u) {
            am64_ipc_store_release_u32(&shm->telem.r5f_state, AM64_R5F_STATE_OFFLINE);
            break;
        }
        if ((ctrl & AM64_R5F_CTRL_ENABLE) == 0u) {
            __asm__ volatile("nop");
            continue;
        }

        am64_r5f_step_res_t res = am64_r5f_pacer_step(&g_pacer, true);
        if (res == AM64_PACER_IDLE) {
            /* Brief low-latency poll yield while waiting for next A53 descriptor */
            __asm__ volatile("nop");
        }
    }

    for (;;) {
        __asm__ volatile("wfi");
    }
}

#else /* Non-ARM host build: keep translation unit valid for static analysis */

int am64_r5f_main_host_placeholder(void) {
    return 0;
}

#endif /* __arm__ || __ARM_ARCH_7R__ */
