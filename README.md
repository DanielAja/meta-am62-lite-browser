# meta-am62-lite-browser

An open-source, MIT-licensed **Yocto Scarthgap** meta-layer and custom C11/ARM64-NEON media & touch-UI stack engineered to replace Chromium on **TI Sitara AM62x (512 MB RAM, no hardware VPU, Sway/Wayland)** paired with a **TI AM64x** over a bandwidth-constrained **PPD/PPP bridge**.

---

## Why Standard Browser Stacks Fail on AM62x (512 MB RAM)

The standard TI AM623/AM625 has three hard architectural limits:
1. **No Hardware Video Decoder (VPU):** Unlike the pin-compatible AM62A/AM62P, all H.264 decoding runs on the Cortex-A53 cores (ARMv8.0-A, in-order, 512 KB shared L2).
2. **16-bit DDR4/LPDDR4 Bus (~1.8–2.2 GB/s usable):** Naive Chromium + CPU YUV→RGB + Wayland GPU compositing touches **35 B/px** (`1,935 MB/s` at 720p60 — **97% bus saturation**) and consumes **450–650 MB RAM** (OOM killer).
3. **Only 2 `tidss` Hardware Planes (`VID` + `VIDL`):** `VID` supports hardware scaling + NV12 YUV→RGB CSC; `VIDL` has no scaler; there is no dedicated hardware cursor plane.

---

## Architecture & Measured Gains

```text
[External Video] ──Ethernet──► [TI AM64x]
                                │  am64-ppd-shaper (51 KB C11)
                                │  • H.264 NAL priority classifier (DPB-safe nal_ref_idc==0 shed)
                                │  • Lyapunov Drift-Plus-Penalty + CoDel + GCC Trendline pacer
                                │  • 12-byte compact header + UEP SW-RLNC over GF(2^8) NEON
                                ▼  PPD / PPP Bridge (asyncmap 0, tc fq, nftables MSS clamp)
                               [TI AM62x — 512 MB RAM, Sway/wlroots]
                                │  am62-rx-bridge (52 KB C11)
                                │  • NEON vqtbl1q_u8 SW-RLNC progressive Gauss-Jordan decoder
                                │  • 64-symbol delivered-history cache (RFC 9407 / CRLNC)
                                │  • 64B cache-aligned lock-free SPSC ring + NEON vst2q_u8 NV12
                                ▼
                   ┌──────────────────────────────┬──────────────────────────────┐
                   ▼                              ▼                              ▼
        [WPE WebKit + Cog]              [GStreamer / tidss]                [am62-osk]
        (~75-120 MB RSS, cgroup v2       (avdec_h264 slice-threaded,       (From-scratch C11
         MemoryHigh=180M, FTL off,        NV12 DMA-BUF hardware CSC,        Wayland OSK, ~3 MB,
         external hole-punching)          6 B/px vs 35 B/px Chromium)       60fps spring anim)
```

### Host ARM64 (Apple Silicon) Micro-Benchmarks (`-std=c11 -O3 -Wall -Wextra -Werror`)

> **Important Benchmark Caveat:** The micro-benchmark numbers below were measured on a **Host ARM64 (Apple Silicon)** development machine to validate algorithmic correctness, SIMD vectorization, and zero-copy data paths. **Real TI AM62x Cortex-A53 (1.4 GHz, in-order dual-issue, 512 KB shared L2) throughput will be ~5×–15× slower** than Apple Silicon. Total system RAM (~160–235 MB) and DDR bus load (221–332 MB/s) are **architectural estimates pending on-target verification** via `am62-video-bench` on physical AM62x hardware.

| Subsystem | Implementation | Host ARM64 (Apple Silicon) Result | Industry Baseline |
| :--- | :--- | :--- | :--- |
| **GF(2⁸) Erasure Math** | 4×-unrolled `vqtbl1q_u8` + 16B NEON tail (8 KB L1D LUT) | **35.3–38.5 GiB/s** (`130×–245×` vs scalar) | Scalar / 64 KB thrashing LUT |
| **Burst Loss Recovery** | Zero-copy SW-RLNC + 64-sym history cancel + RFC 1982 wrap | **100% recovery** (`22/22` lost + `3/3` wrap), **3.28-pkt** mean delay | Block RS(24,8): ~12–16 pkt delay; TCP: RTT+HoL stall |
| **Zero-IP Raw PPD Framing** | 14-byte header (12B + CRC16-CCITT) + COBS streaming | **259 MiB/s** enc / **232 MiB/s** dec (`1048/1048` bit-flips rejected) | UDP/IP/PPP: 44–48 B/pkt + skb allocs |
| **AM64 Cortex-R5F Pacer** | Zero-FP (`-mgeneral-regs-only`) BTCM 64-bit GTC/IEP pacer | **63–75 ns** p99 jitter (`0.000%` rate err), **39.9 Mpps** A53→R5F IPC (host sim) | Linux `nanosleep`: 50–200 µs jitter |
| **Packet Handoff** | 64B cache-aligned lock-free SPSC ring + adaptive spin/condvar | **211.7–258.5 M ops/sec** (0% idle CPU, <20 µs wake) | Mutex/IPC copies / polling |
| **CMA DMA-BUF Direct-Y NV12** | `/dev/dma_heap/linux,cma` + `get_buffer2` + NEON `vst2q_u8` | **0.011 ms/frame** (4.0 B/px, **3.5×** faster than 6.0 B/px) | CPU `swscale` RGBA: 6–12 ms + 35 B/px |
| **Custom Wayland OSK (`am62-osk`)** | Pure C11 + NEON dirty-rect/slide blit + SHM reclaim on hide | **0.039 ms** keypress / **0.027–0.037 ms** 60fps slide / **0–29 KB** hidden | GTK/Qt OSK: 30–80 MB RSS |
| **DDR Bus Load @ 720p60** *(est.)* | NV12 CMA DMA-BUF + `tidss` CSC (`4.0–6.0 B/px`) | **~221–332 MB/s** *architectural estimate* (`11–16.6%` of AM62x bus) | Chromium (`35 B/px`): **1,935 MB/s** (`97%` bus!) |
| **Total System RAM** *(est.)* | WPE WebKit + Cog + `am62-rx-bridge` + `am62-osk` + FFmpeg | **~160–235 MB** *architectural estimate* (`CPUAffinity=0` vs `1-3` RT) | Chromium + WebRTC: **500–650 MB** (OOM!) |

### On-Target TI AM62x Cortex-A53 Measurement Template

Run `am62-video-bench` directly on a target **TI AM62x (1.4 GHz Cortex-A53, 512 MB RAM)** board to populate real on-target numbers:

| Target Metric | Measurement Command / Tool | Architectural Budget | Measured (TI AM62x A53) | Status |
| :--- | :--- | :--- | :--- | :--- |
| **720p30 H.264 Decode FPS & CPU%** | `am62-video-bench --res 720p30` | `>= 30 fps`, `< 75%` Cores 1–3 | _TBD on target_ | Pending |
| **720p60 H.264 Decode FPS (`AVDISCARD_NONREF`)** | `am62-video-bench --res 720p60` | `>= 60 fps` (or graceful shed) | _TBD on target_ | Pending |
| **Total System RAM (Kiosk + Video + OSK)** | `free -m` / `systemd-cgtop` | `<= 235 MB` (`> 250 MB` free) | _TBD on target_ | Pending |
| **WPE WebKit + Cog RSS (Steady State)** | `systemctl status am62-sway-kiosk` | `<= 180 MB` (`MemoryHigh=180M`) | _TBD on target_ | Pending |
| **CMA DMA-BUF NV12 Zero-Copy Frame Time** | `am62-rx-bridge --stats` | `< 1.5 ms/frame` (A53) | _TBD on target_ | Pending |
| **SW-RLNC Burst Loss Recovery Latency** | `am62-rx-bridge --stats` over PPD | `< 10 ms` mean recovery | _TBD on target_ | Pending |
| **`am62-osk` Touch-to-Frame Latency & RSS** | `am62-osk --bench` / `ps -o rss` | `< 16.6 ms` (60 fps), `< 5 MB` | _TBD on target_ | Pending |

---

## Quick Start — Multi-Version Yocto Compatibility (`Scarthgap` / `Kirkstone` / `Thud`)

| Target Hardware | Yocto Release | Layer Path to Add to `bblayers.conf` | One-Line `local.conf` Drop-In |
| :--- | :--- | :--- | :--- |
| **TI AM62x** (512 MB, Sway/Weston/DRM) | **Scarthgap (5.0 LTS)** | `meta-am62-lite-browser` | `require conf/include/am62-lite-browser.inc` |
| **TI AM62x** (512 MB, Sway/Weston/DRM) | **Kirkstone (4.0 LTS)** | `meta-am62-lite-browser` | `require conf/include/am62-lite-browser.inc` |
| **TI AM64x** (PPD Bridge + R5F Pacer) | **Scarthgap / Kirkstone** | `meta-am62-lite-browser` | `IMAGE_INSTALL:append = " packagegroup-am64-ppd-bridge"` |
| **TI AM64x** (PPD Bridge + R5F Pacer) | **Thud (2.6 / BitBake 1.40)** | `meta-am62-lite-browser/meta-am64-thud` | `require conf/include/am64-ppd-bridge-thud.inc` |

> **Why `meta-am64-thud/` is a sub-layer on `main`:** Yocto Thud (BitBake 1.40) only understands legacy underscore overrides (`RDEPENDS_${PN}`, `IMAGE_INSTALL_append`), whereas Kirkstone & Scarthgap require colon overrides (`RDEPENDS:${PN}`, `IMAGE_INSTALL:append`). Isolating Thud into `meta-am64-thud/` compiles the exact same C11/NEON sources (via direct `${CC}`, bypassing Meson 0.47 limits) with zero BitBake parse errors!

### Option 1: Drop-in Replacement in Your Existing AM62 Yocto Build (Kirkstone or Scarthgap)

Add `meta-am62-lite-browser` (plus `Igalia/meta-webkit` matching your branch: `kirkstone` or `scarthgap`) to `bblayers.conf`, then add one line to `conf/local.conf`:

```bitbake
require conf/include/am62-lite-browser.inc
```

> **Kirkstone Cog Note:** On older Kirkstone `meta-webkit` commits using Cog 0.14–0.16 where the Wayland PACKAGECONFIG is still named `fdo`, add `AM62_COG_WAYLAND_PKGCONFIG = "fdo"` in `local.conf`.
>
> **Vendor Packagegroup Note:** If your existing image pulls `chromium-ozone-wayland` via a vendor `packagegroup`'s `RDEPENDS`, add a `.bbappend` for that packagegroup:
> ```bitbake
> RDEPENDS:${PN}:remove = "chromium-ozone-wayland"
> RDEPENDS:${PN}:append = " packagegroup-am62-lite-browser"
> ```

### Option 2: Build a Standalone AM62x Image via `kas`

```bash
# Scarthgap (5.0 LTS)
kas-container build kas/am62-lite-sway.yml
kas-container build kas/am62-lite-weston.yml   # 0% GPU compositing even in split-screen UI!
kas-container build kas/am62-lite-drm.yml      # Zero compositor overhead

# Kirkstone (4.0 LTS)
kas-container build kas/am62-lite-kirkstone-sway.yml
kas-container build kas/am62-lite-kirkstone-weston.yml
kas-container build kas/am62-lite-kirkstone-drm.yml
```

Flash the resulting `.wic.xz` with `bmaptool`:

```bash
sudo bmaptool copy build/tmp/deploy/images/am62xx-evm/am62-lite-sway-image-am62xx-evm.wic.xz /dev/sdX
```

### Option 3: Pre-Compiled `aarch64` Binaries (CI)

Tagging a release (`v*`) runs `.github/workflows/build-release.yml`, which executes the `yocto-recipe-audit` job (static BitBake recipe/`SRC_URI` checks across root + `meta-am64-thud`, `PyYAML` parsing of all Scarthgap/Kirkstone `kas/*.yml` & workflow files, and `node --check` on both JS shims), runs all unit tests, and publishes stripped Cortex-A53-tuned (`-mcpu=cortex-a53+crc -O3 -flto`) `aarch64` tarballs containing `am62-rx-bridge`, `am64-ppd-shaper`, `am62-osk`, `am62-edge-proxy`, and `am64-wan-proxy`.

---

## Opt-In Integration Variables & Runtime Knobs

All potentially invasive BSP overrides (kernel defconfig fragments, minimal FFmpeg stripping, Sway session ownership, and AM64 PPD network tuning) default to **`0` (disabled)** so adding this layer to an existing TI/vendor Yocto build is safe by default.

### Kernel & Multimedia (`local.conf`)

| Variable | Default | Purpose |
| :--- | :--- | :--- |
| `AM62_KERNEL_MEDIA_CFG` | `"0"` | Set `"1"` to append `am62-media-core.cfg` (safe, non-destructive enablers: `DRM_TIDSS`, `DMA_CMA`, `DMABUF_HEAPS`, LZ4 `ZRAM`, `PPP`, `NET_SCH_FQ`, `NF_TABLES`). Does **not** disable IPv6, Wi-Fi, BT, or filesystems. |
| `AM62_KERNEL_AGGRESSIVE_TRIM` | `"0"` | Set `"1"` to append `am62-512mb-trim.cfg` (strictly opt-in 512 MB appliance trim: `CMA_SIZE_MBYTES=64`, `PREEMPT`, `NO_HZ_FULL`, disables `BT`, `WLAN`, `NFC`, `IPV6`, `EXT2/3`, `BTRFS`, `XFS`). |
| `AM62_MINIMAL_FFMPEG` | `"0"` | Set `"1"` to strip FFmpeg to H.264/AAC/RTP/UDP/RTSP decode-only to save rootfs/RAM (leave `"0"` if other apps on the image require full FFmpeg codecs). |

### Decoupled Sway Integration (`am62-sway-kiosk`)

Instead of overwriting an existing vendor `/etc/sway/config`, `am62-sway-kiosk` installs a drop-in fragment at **`/etc/sway/config.d/90-am62-lite-browser.conf`** and disables its own systemd session unit by default:

| Variable | Default | Purpose |
| :--- | :--- | :--- |
| `AM62_SWAY_OWN_SESSION` | `"0"` | Set `"1"` to enable `am62-sway-kiosk.service` as the sole Sway compositor session (standalone kiosk images). Leave `"0"` when integrating into an existing Sway session that includes `/etc/sway/config.d/*.conf`. |
| `AM62_SWAY_OUTPUT` | `"*"` | Target Wayland output connector name (e.g., `DSI-1`, `HDMI-A-1`, `DPI-1`). |
| `AM62_SWAY_MODE` | `""` | Optional display resolution/refresh (e.g., `1280x720@60Hz`). |
| `AM62_SWAY_TRANSFORM` | `""` | Optional output rotation/transform (e.g., `90`, `180`, `270`). |
| `AM62_SWAY_TOUCH_DEVICE` | `""` | Optional `libinput` touch device identifier to map onto `AM62_SWAY_OUTPUT`. |

### AM64x Yocto Thud (`meta-am64-thud/`) & PPD Shaper

`meta-am64-thud/` supports both **SysVinit** (`update-rc.d` via `/etc/init.d/am64-ppd-shaper`) and **systemd** depending on `DISTRO_FEATURES`:

| Variable | Default | Purpose |
| :--- | :--- | :--- |
| `AM64_PPD_TUNING` | `"0"` | Set `"1"` to install and activate `am64-ppd-tuning` (`pppd` options, `tc fq` pacing, and `nftables` SYN MSS clamping). |
| `AM64_SHAPER_BIND_ADDR` | `"127.0.0.1"` | Bind address for `am64-ppd-shaper` UDP/control ingest (defaults to loopback for safety; set to your Ethernet interface IP when receiving external camera streams). |
| `AM64_SHAPER_DST_IP` | _peer IP_ | Destination AM62x PPD peer IP address for `am64-ppd-shaper` egress. |

### Device URL Probe Launcher & CSP-Safe OSK

- **`am62-device-probe` (D-Bus URL Probe Launcher):** Probes a comma- or space-separated list of candidate device/companion web UI endpoints configured via **`AM62_PROBE_URLS`** (in `/etc/default/am62-kiosk`) and switches Cog's active URL over D-Bus (`org.wpewebkit.Cog`) as soon as a target responds — avoiding hard-coded startup races when the AM64x or local web server boots after Sway.
- **CSP-Safe OSK Fallback:** When a web app enforces a strict `Content-Security-Policy` (`connect-src 'self'`) that blocks loopback `fetch("http://127.0.0.1:47291/osk")`, `am62-touch-shim.js` degrades gracefully without uncaught errors and relies on Wayland `zwp_input_method_v2` / `text-input-v3` or a same-origin/proxy trigger.

---

## Custom From-Scratch Wayland OSK (`am62-osk`)

Built in pure C11 (`sources/am62-osk/`) with zero GTK/Qt/Cairo/Pango dependencies:
- **Automatic Show/Hide:** Dual-path — Wayland `zwp_input_method_v2` (with exact `done()` double-buffering and serial tracking) **plus** a CSP-safe loopback HTTP trigger (`127.0.0.1:47291/osk`) paired with `am62-touch-shim.js` for Scarthgap WPE/Cog builds without `text-input-v3`.
- **Zero-Dependency XKB Virtual Keyboard:** Static in-memory XKB keymap uploaded via `memfd_create` (`evdev + 8` rule) + `zwp_virtual_keyboard_v1` raw evdev keycodes and `timerfd` hold-to-repeat.
- **6 Touch-Optimized Layouts:** QWERTY Lower, Upper/Caps Lock, `?123` Symbols, `#+=` Extended Symbols, URL/Email bar (`.com`, `/`, `@`), and oversized 3×4 Numpad — with password popup suppression (`hidden_text`/`sensitive_data`).
- **60 fps Smooth Slide Animation:** Cubic ease-out synchronized to `wl_surface.frame`, click-through popup headroom (`wl_surface_set_input_region`), and single-commit `set_exclusive_zone()` so Sway/WPE only reflow once.
- **High-Contrast Legibility:** WCAG AAA (>12:1 contrast), linear-space gamma-correct alpha blending, FreeType2 pre-baked glyph atlas (with crisp built-in vector fallback), pure-C anti-aliased vector icons, and zero-dead-zone midpoint hitboxes.

### Rendered Touchscreen Previews (`am62-osk --render-preview`)

| 1280×720 QWERTY (FreeType2) | 800×480 QWERTY (Zero-Dep SDF Font) | 1280×720 Numpad |
| :---: | :---: | :---: |
| ![720p QWERTY](docs/previews/preview_720p_lower_ft.png) | ![480p QWERTY](docs/previews/preview_480p_lower_vec.png) | ![720p Numpad](docs/previews/preview_720p_numpad_ft.png) |

---

## Angular + 720p Video Split Architecture over 3 Mbaud PPP UART

Running a modern Angular HMI alongside a live 720p H.264 stream over a **3 Mbaud PPP UART (~2.4 Mbps effective payload)** stalls standard HTTP/TCP stacks: multi-megabyte JS bundles starve video frames on cold load, and repeated API/DOM polling wastes link budget. `sources/am62-wan-proxy/` splits HTTP/HMI traffic from real-time video with two cooperative C11 daemons:

```text
[WPE WebKit / Angular HMI] ──HTTP:8080──► [am62-edge-proxy (AM62x, Core 0, 24 MB cache)]
                                            │  • Serves hashed Angular JS/CSS/fonts locally (0 UART bytes)
                                            │  • Demuxes FastCDC/Zstd frames + 64×64 NEON tile deltas
                                            ▼  3 Mbaud PPP UART (169.254.254.1:8081)
                                          [am64-wan-proxy (AM64x, Thud/Kirkstone/Scarthgap)]
                                            │  • FastCDC content-defined dedup + Zstd streaming compression
                                            │  • Priority mux: interactive REST/WS preempts bulk asset sync
                                            │  • NEON 64×64 tile-delta path for low-motion HMI surfaces
                                            │  • Full-motion 720p H.264 stays on am64-ppd-shaper pass-through
                                            ▼
                                          [Upstream Device Web Server (127.0.0.1:80)]
```

- **`am62-edge-proxy` (AM62x, `am62-wan-proxy` package):** Pinned to `CPUAffinity=0` with `MemoryHigh=32M` / `MemoryMax=48M` (`24 MB` default in-RAM asset cache via `/etc/default/am62-wan-proxy`). Static Angular bundles (`main.*.js`, CSS, SVGs, fonts) hit local cache after first boot, eliminating multi-second UART stalls.
- **`am64-wan-proxy` (AM64x, root `am64-wan-proxy` split package + `meta-am64-thud` SysVinit/systemd recipe):** Applies FastCDC chunk deduplication and Zstd compression across HTTP/JSON/WebSocket payloads while prioritizing interactive HMI control calls ahead of background transfers.
- **Low-Motion HMI vs. Full-Motion 720p Video Split:** Mostly-static HMI overlays and remote canvases use the NEON-accelerated **64×64 tile-delta** encoder (sending only dirty tiles), while continuous 720p30/720p60 camera feeds bypass the HTTP proxy entirely and travel over the zero-copy `am64-ppd-shaper` → `am62-rx-bridge` H.264 SW-RLNC path.

---

## Recommended H.264 Stream Profile (External Device / AM64x)

For smooth zero-latency software decode on AM62x Cortex-A53:
- **Codec:** H.264 Constrained Baseline / Main, **720p30** (or 720p60 with `AVDISCARD_NONREF`)
- **Structure:** `bframes=0`, `ref=1`, **`slices=4`** (ideal for `FF_THREAD_SLICE` 0-frame-delay 4-core parallelism), **GDR intra-refresh** (eliminates 5–10× IDR spikes), `max_dec_frame_buffering=1`
- **Single-Slice IP / Sensor Cameras:** Off-the-shelf IP/RTSP cameras often emit `slices=1` bitstreams where `FF_THREAD_SLICE` cannot parallelize across cores. Pass **`am62-rx-bridge -t <threads> -M <auto|slice|frame>`** (default `auto`: uses zero-delay `slice` threading for multi-slice streams and falls back to `frame` threading for single-slice cameras, with explicit `-M slice` or `-M frame` overrides).
- **Reference sender script:** `scripts/am64-stream-sender.sh`

---

## Repository Layout

- `conf/include/am62-lite-browser.inc` — Drop-in Chromium replacement include
- `conf/distro/am62-lite.conf` — Minimal 512 MB Scarthgap distro
- `kas/` — Turnkey `kas-container` manifests (`sway` & `drm` modes)
- `sources/am62-stream-bridge/` — Pure C11 + ARM64 NEON SW-RLNC, Lyapunov/CoDel/GCC pacer, lock-free SPSC ring, CMA DMA-BUF 4.0 B/px direct-Y pool, slice-threaded `libavcodec` H.264 decoder, 14B zero-IP raw COBS+CRC16 transport, `am64-ppd-shaper`, `am62-rx-bridge`, and unit/benchmark suite
- `sources/am64-r5f-pacer/` — Bare-metal / MCU+ SDK TI AM64x Cortex-R5F sub-microsecond GTC/IEP hardware pacer (zero-FP, 38.1 KiB BTCM) + lock-free A53→R5F IPC + K3 DT overlay
- `sources/am62-osk/` — Pure C11 + ARM64 NEON from-scratch Wayland On-Screen Keyboard (0.039 ms keypress, 100% hidden SHM reclaim) + visual preview & benchmark CLI
- `sources/am62-wan-proxy/` — Pure C11 + ARM64 NEON split WAN optimizer (`am62-edge-proxy` local Angular asset cache + `am64-wan-proxy` FastCDC/Zstd priority mux & 64×64 tile-delta)
- `recipes-core/`, `recipes-browser/`, `recipes-connectivity/`, `recipes-graphics/`, `recipes-multimedia/`, `recipes-support/`, `recipes-am64/`, `recipes-kernel/` — Complete Yocto Scarthgap/Kirkstone recipes, systemd cgroup v2 memory guards, LZ4 zram, Sway kiosk config, JS shims, WAN proxy units, and AM64 PPD bridge tuning
- `scripts/check-layer.sh` — Local Yocto Scarthgap & shell syntax validator

## License

MIT — see [LICENSE](LICENSE).
