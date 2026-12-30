# AirDropEnabler — Quick Share ↔ AirDrop Enabler & Turbo (Magisk Module)

[![Module Type](https://img.shields.io/badge/Magisk-Module-00AF9C?style=flat-square&logo=magisk)](releases/AirDropEnabler-v1.3.1.zip)
[![Latest Release](https://img.shields.io/badge/Release-v1.3.1-3fb950?style=flat-square)](releases/AirDropEnabler-v1.3.1.zip)
[![Android](https://img.shields.io/badge/Android-17%20%2F%20Nothing%20OS%20C5.0-blue?style=flat-square)](#requirements--supported-stock-firmware)
[![Safety](https://img.shields.io/badge/Pure%20User--Space-Zero%20Kernel%20Mods-success?style=flat-square)](#how-it-works)

A lightweight, **pure user-space Magisk module** (also compatible with KernelSU / APatch) that enables reliable, ultra-fast native **Quick Share ↔ AirDrop** transfers and near-instant discovery on Android devices shipping Google's Quick Share Extension (`com.google.android.mosey`).

![AirDropEnabler Speed Benchmark](docs/benchmark.png)

## Download (Release Build)

- **Direct Flashable Magisk Module Zip:** [`AirDropEnabler-v1.3.1.zip`](releases/AirDropEnabler-v1.3.1.zip) (`20 KB`, portable ARM64 — works on any compatible device, no device-specific tokens bundled)
- **GitHub Releases / Tags:** [Releases](https://github.com/PrachurG/AirDropEnabler/releases) · [Tag `v1.3.1`](https://github.com/PrachurG/AirDropEnabler/releases/tag/v1.3.1)

### Installation (Magisk / KernelSU / APatch)

1. Download [`AirDropEnabler-v1.3.1.zip`](releases/AirDropEnabler-v1.3.1.zip) to your phone.
2. Open **Magisk** → **Modules** → **Install from storage** → select `AirDropEnabler-v1.3.1.zip`.
3. Reboot your phone.
4. No manual configuration required — everything applies automatically at boot and dynamically adapts to your device.

---

## Requirements & Supported Stock Firmware

> [!IMPORTANT]
> **This Magisk module does NOT backport AirDrop onto older firmware.** Your phone must already be running stock firmware that ships Google's Quick Share Extension (`com.google.android.mosey`), `/system_ext/bin/mosey_server`, and the `wonder.ko` + `wcn7750` wondertap kernel drivers.

| Requirement | Verified Configuration |
| :--- | :--- |
| **Device** | **Nothing Phone (3)** (`A024` / `Metroid` / `MetroidIND`) |
| **Required Stock Firmware** | **Nothing OS `C5.0-261127-1550`** (Nothing OS 5.0 / Android 17 / API 37, build `CQ2A.260522.002-CP2A.260605.016`) **or newer** |
| **Required System Components** | Stock `com.google.android.mosey` (Quick Share Extension), `/system_ext/bin/mosey_server`, and `wonder.ko` |
| **Root Manager** | Magisk `v30.x` (tested on `v30.7`), KernelSU, or APatch |

If you are on an older Nothing OS version (e.g., Nothing OS 3.x / 4.x / Android 15–16) without `com.google.android.mosey`, you **must update to stock Nothing OS `C5.0-261127-1550` or later** first.

---

## Benchmark (Nothing Phone (3) ↔ MacBook Pro 14" M1 Pro)

Measured end-to-end by `com.google.android.mosey` (including TLSv1.3 encryption, CPIO archiving, and UFS disk I/O) transferring a **100 MiB incompressible `/dev/urandom` file**:

| Direction | Stock Baseline (`AMPDU 0`, `cubic`, MCS 7) | `v1.2.0` (`AMPDU 1`, `bbr`, 16 MB) | `v1.3.0` (VHT MCS 9, Jumbo A-MSDU, `top-app`, FQ+BBR) | Total Gain |
| :--- | ---: | ---: | ---: | ---: |
| **Receive (MacBook → Phone)** | 68.45 Mbps (`11.69s`) | 218.70 Mbps (`3.66s`, 3.20×) | **351.34 Mbps** (`2.28s`) | **5.13×** |
| **Send (Phone → MacBook)** | 136.03 Mbps (`5.88s`) | 201.92 Mbps (`3.96s`, 1.48×) | **272.29 Mbps** (`2.94s`, peak **295.53 Mbps** / `2.71s`) | **2.00×** |
| **Discovery Resolve** | ~2.5–4.0s (cold start + DAD retries) | ~1.5–2.0s (3× `EADDRNOTAVAIL`) | **0.46s** resolve / **1.17s** ready (0 DAD retries) | **~3× faster** |

---

## How It Works

Zero kernel modifications, zero vendor partition edits, zero `/system` Magic Mounts, and zero SELinux patches — everything runs cleanly in user space with `0%` idle CPU:

1. **Unlocks VHT MCS 9 (`866.7 Mbps` PHY vs stock `Max Mcs=7` / `650 Mbps`):**
   Stock `wonder.ko` hardcodes `Max Pre=2, Max Mcs=7, Max Bw=2, Max Nss=2` on init. Our lightweight native ARM64 helper (`bin/mosey_tune watch-net`) listens passively on Linux `NETLINK_ROUTE` (`RTMGRP_LINK`, `0%` idle CPU) and sends the built-in `NL80211_CMD_VENDOR` (`OUI 0x001a11`, `subcmd=15`) to `wonder0` within `<2 ms` of bring-up — raising `qca_cld3_wcn7750.ko`'s rate-adaptation ceiling to **VHT 80 MHz 2×2 MCS 9** before peer association.
2. **Portable Dynamic Phenotype Optimization (`bin/mosey_tune patch-flags`):**
   Dynamically locates your device's Mosey Phenotype snapshot via `com.google.android.mosey`'s `storage-info.pb` (preserving all existing flags, GMS experiment tokens, ownership, permissions, and SELinux context) and enables:
   - `45768304=true` — Hardware 802.11 **A-MPDU** (`driver_ampdu`) + 16 MB `pcap` ring buffer.
   - `45841782=2` — **`MaxAmsduSizeMode::Jumbo`** (7,935-byte A-MSDU frame aggregation).
   - `45768305=false` — Full **16/16 AWDL airtime** (avoids the 6/16 STA channel-hopping stalls).
   - `45858082=true` — `StartTransfer` / `EndTransfer` daemon notifications.
   - `45822634=16777216` & `45846284=1048576` — 16 MB HTTP buffer & 1 MB transfer chunks.
   - `45717312=100` & `45717314=100` — 100 ms daemon restart cooldown (down from 1,000 ms).
3. **Unthrottles CPU & Disk I/O (`top-app` Cgroups + `renice -10`):**
   Android normally traps `com.google.android.mosey` in `/background` cgroups (locked to LITTLE/Mid cores `0-1,5-6` with throttled `uclamp` and `blkio`). `mosey_tune` promotes both `com.google.android.mosey` and `mosey_server` into `top-app` (`0-7` all Big/Prime cores + unthrottled UFS I/O + nice `-10`).
4. **Linux Network Stack & Zero-DAD Instant Discovery:**
   - `fq` packet pacing + `bbr` congestion control, 32 MB `tcp_rmem`/`tcp_wmem`, 2 MB default socket buffers, `tcp_adv_win_scale=2`, `tcp_fastopen=3`, `tcp_autocorking=0`, `tcp_slow_start_after_idle=0`, `netdev_budget=600`, and `mosey0` `txqueuelen=4096`.
   - Disables IPv6 Duplicate Address Detection (`dad_transmits=0`, `accept_dad=0`, `optimistic_dad=1`) on `mosey0`, eliminating the ~1.5s `EADDRNOTAVAIL` `/Discover` retry loop.
   - Doze-whitelists `com.google.android.mosey`, marks it `exempted` from background restrictions, locks out Android's **Cached App Freezer** (`cmd activity unfreeze --sticky com.google.android.mosey` + direct cgroup v2 `cgroup.freeze=0`), and pre-starts `ExternalSharingService` at boot via `am start-service` (`START_STICKY`) — preventing both the 30-second FGS timeout crash and the multi-hour idle freeze where Apple devices stopped appearing until reboot.

### Quicker Discovery on Both Devices (Phone + Mac/iPhone)

- **On Phone (handled automatically by this module):** `ExternalSharingService` stays pre-warmed at `0%` idle CPU, IPv6 `fe80::` binds in `0 ms` with zero DAD retries, and Mosey runs on all Big/Prime cores during mDNS/TLS handshakes.
- **On Mac / iPhone (recommended settings):**
  - Keep **AirDrop** set to **Everyone** (or **Everyone for 10 Minutes** on iOS) so Apple's `sharingd` responds immediately without waiting for Contacts hash resolution.
  - Keep Wi-Fi and Bluetooth enabled; using a 5 GHz Wi-Fi network on **Channel 149** (AWDL's primary social channel) avoids off-channel switching delays during discovery and transfers.

---

## Building From Source

Requires Android NDK (or reuses the prebuilt ARM64 `magisk/bin/mosey_tune` binary) and `zip`:

```bash
./build.sh
```

Compiles [`jni/mosey_tune.c`](jni/mosey_tune.c) for ARM64 (`aarch64-linux-android33-clang -O2 -lz`) and outputs `out/AirDropEnabler-<version>.zip`.

---

## Changelog

### v1.3.1
- **Fixed Apple devices failing to appear after hours of uptime until reboot:**
  - Root cause: Android's `OomAdjuster` eventually demotes an idle `ExternalSharingService` to `oom_score_adj=985` (`cch +85 SVC`), causing the **Cached App Freezer** (`cgroup.freeze=1`) to freeze `com.google.android.mosey` so async `NearbySharing` binder discovery calls silently piled up and never executed.
  - Applied `cmd activity unfreeze --sticky com.google.android.mosey`, `set-bg-restriction-level exempted`, and `set-standby-bucket active` at boot and automatically on every `am_proc_bound` respawn of `com.google.android.mosey`.
  - Added kernel cgroup v2 `cgroup.freeze=0` unfreeze inside `mosey_tune promote` and added live frozen/`oom_score_adj >= 800` detection + automatic wake/restart inside `trigger_mosey()`.
  - Switched `logcat` watcher to C++-side regex filtering (`-e`) watching both `NearbySharing` UI/tile triggers (`StartTrackingScreen`, `ReceiveManagerStart`, `SendSurface`, `ReceiveSurface`) and `am_proc_bound` respawns, cutting idle watcher CPU from minutes to ~0s.

### v1.3.0
- Added portable ARM64 native helper (`bin/mosey_tune`, compiled from `jni/mosey_tune.c`):
  - Event-driven `RTNL` (`RTMGRP_LINK`) watcher unlocking **VHT MCS 9 (866.7 Mbps PHY)** via `NL80211_CMD_VENDOR` (`0x001a11`, `subcmd=15`) and setting `mosey0` `txqueuelen=4096`.
  - Dynamic on-device Phenotype snapshot patcher (no hardcoded GMS paths or device-specific `.pb` files).
  - Automatic `top-app` CPU/cpuset/blkio cgroup promotion + `renice -10` for `com.google.android.mosey` and `mosey_server`.
- Enabled **`MaxAmsduSizeMode::Jumbo`** (`45841782=2`), `StartTransfer`/`EndTransfer` notifications (`45858082=true`), 16 MB HTTP buffer, 1 MB transfer chunks, and 100 ms restart cooldown (`45717312/45717314`).
- Upgraded kernel networking to `fq` qdisc + `bbr` + 32 MB TCP buffers + `netdev_budget=600` + `tcp_fastopen=3` + `tcp_autocorking=0`.
- Eliminated discovery stalls via IPv6 `dad_transmits=0` / `optimistic_dad=1` and boot pre-warming of `ExternalSharingService`.
- Benchmarked **351.34 Mbps Receive (5.13×)** and **272.29 Mbps Send (2.00×, peak 295.53 Mbps)** on 100 MiB random files.

### v1.2.0
- Added Linux TCP throughput tuning on boot (`bbr`, `tcp_slow_start_after_idle=0`, 16 MB `tcp_rmem`/`tcp_wmem`, 1 MB default buffers, `netdev_max_backlog=4096`).
- Added hardware 802.11 A-MPDU Phenotype override enabling `driver_ampdu=true` and 16 MB `pcap` ring buffer.

### v1.1.0
- Fixed long AirDrop transfers failing at ~30 seconds by switching from `am start-foreground-service` to Doze-whitelisted `am start-service`.
- Hardened service liveness check and single-instance PID tracking.

### v1.0.0
- Initial event-driven Magisk module release for Quick Share ↔ AirDrop (`com.google.android.mosey`).
