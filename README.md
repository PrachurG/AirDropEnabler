# Quick Share AirDrop Enabler (`AirDropEnabler`)

A lightweight, pure user-space Magisk module that enables native **Quick Share ↔ AirDrop** interoperability on Android devices that ship Google's Quick Share Extension (`com.google.android.mosey`, e.g. Nothing Phone (3) on Nothing OS C5.0 / Android 17).

## Why This Exists

Some OEM builds include `com.google.android.mosey` (Quick Share Extension) and `mosey_server` out of the box, but Google Play Services (`NearbySharing`) does not reliably start `com.google.android.mosey/.ExternalSharingService` on demand.

`AirDropEnabler` bridges that gap without touching the kernel, vendor partitions, or `/system`:

- **Zero kernel / `/system` modifications** — no Magic Mounts, no SELinux patches, no bootloop risk.
- **Event-driven (0% idle CPU)** — blocks on `logcat -T 1 -s NearbySharing:I` waiting for Quick Share foreground events (`SendSurface(FOREGROUND)`, `ReceiveSurface(FOREGROUND)`, or provider checks).
- **Reliable long transfers** — whitelists `com.google.android.mosey` in Doze / AppOps and starts `ExternalSharingService` as a regular background service (`am start-service`, `START_STICKY`), avoiding Android's 30-second `ForegroundServiceDidNotStartInTimeException` crash that cuts off transfers > 30 seconds.

## Requirements

- Root via Magisk / KernelSU / APatch
- `com.google.android.mosey` (Quick Share Extension) pre-installed on the device

## Installation

1. Build the zip with `./build.sh` (or download from Releases).
2. Flash `AirDropEnabler-v1.1.0.zip` in Magisk Manager.
3. Reboot.

## Building

```bash
./build.sh
```

Outputs `out/AirDropEnabler-<version>.zip`.

## Changelog

### v1.1.0
- Fixed long AirDrop transfers failing at ~30 seconds by switching from `am start-foreground-service` to Doze-whitelisted `am start-service`.
- Whitelisted `com.google.android.mosey` in `deviceidle` and `appops` (`RUN_IN_BACKGROUND`, `RUN_ANY_IN_BACKGROUND`) to prevent App Freezer / Doze from interrupting active transfers.
- Hardened service liveness check (`pidof` + `app=ProcessRecord`) and fixed single-instance PID tracking (`$!`).

### v1.0.0
- Initial event-driven release for Quick Share ↔ AirDrop (`com.google.android.mosey`).
