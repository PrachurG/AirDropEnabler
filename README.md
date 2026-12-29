# Quick Share AirDrop Enabler (`AirDropEnabler`)

A lightweight, pure user-space Magisk module that enables and accelerates native **Quick Share ↔ AirDrop** interoperability on Android devices that ship Google's Quick Share Extension (`com.google.android.mosey`, e.g. Nothing Phone (3) on Nothing OS C5.0 / Android 17).

## Why This Exists

Some OEM builds include `com.google.android.mosey` (Quick Share Extension) and `mosey_server` out of the box, but:
1. Google Play Services (`NearbySharing`) does not reliably start `com.google.android.mosey/.ExternalSharingService` on demand.
2. Google's default Phenotype config leaves `driver_ampdu=false` (`AMPDU 0`) even when hardware reports `HW_AMPDU: true`, and Android's default TCP stack (`cubic` + 2 MB `tcp_rmem`) bottlenecks AWDL receive throughput.

`AirDropEnabler` solves both without touching the kernel, vendor partitions, or `/system`:

- **Zero kernel / `/system` modifications** — no Magic Mounts, no SELinux patches, no bootloop risk.
- **Event-driven (0% idle CPU)** — listens to `NearbySharing` foreground events via `logcat`.
- **Reliable long transfers** — Doze-whitelists `com.google.android.mosey` and starts `ExternalSharingService` with `am start-service` (`START_STICKY`), preventing Android's 30-second `ForegroundServiceDidNotStartInTimeException` crash.
- **Faster transfers** — tunes the Linux TCP stack (`bbr`, `tcp_slow_start_after_idle=0`, 16 MB `tcp_rmem`/`tcp_wmem`, 1 MB default socket buffers) and optionally applies a hardware A-MPDU Phenotype override when `mosey_shared.pb` is bundled.

## Benchmark (Nothing Phone (3) ↔ MacBook Pro, 100 MB random file)

| Direction | Before (`AMPDU 0`, `cubic`, 2 MB rmem) | After (`AMPDU 1`, `bbr`, 16 MB rmem/wmem) | Gain |
| :--- | ---: | ---: | ---: |
| **Receive (MacBook → Phone)** | 68.45 Mbps (`11.69s`) | **218.70 Mbps** (`3.66s`) | **3.20×** |
| **Send (Phone → MacBook)** | 136.03 Mbps (`5.88s`) | **201.92 Mbps** (`3.96s`) | **1.48×** |

## Building

```bash
./build.sh
```

Outputs `out/AirDropEnabler-<version>.zip`.

## Changelog

### v1.2.0
- Added Linux TCP throughput tuning on boot (`bbr`, `tcp_slow_start_after_idle=0`, 16 MB `tcp_rmem`/`tcp_wmem`, 1 MB default buffers, `netdev_max_backlog=4096`).
- Added optional hardware 802.11 A-MPDU Phenotype override hook (`mosey_shared.pb`) enabling `driver_ampdu=true` and 16 MB `pcap` ring buffer on hardware reporting `HW_AMPDU: true`.

### v1.1.0
- Fixed long AirDrop transfers failing at ~30 seconds by switching from `am start-foreground-service` to Doze-whitelisted `am start-service`.
- Hardened service liveness check and single-instance PID tracking.

### v1.0.0
- Initial event-driven release for Quick Share ↔ AirDrop (`com.google.android.mosey`).
