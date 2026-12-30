#!/system/bin/sh
# Quick Share <-> AirDrop (Mosey) Enabler & Turbo Optimizer (Magisk Module v1.3.1)
# Pure user-space — zero kernel, vendor, or /system modifications.
#
# What this does:
# 1. Tunes Linux networking (FQ pacing + BBR, 32 MB TCP buffers, netdev_budget=600)
#    and disables IPv6 DAD on new interfaces to eliminate the ~1.5s EADDRNOTAVAIL stall.
# 2. Dynamically locates & patches com.google.android.mosey's Phenotype snapshot via
#    bin/mosey_tune (works on any device without hardcoded hashes or experiment tokens):
#      - 45768304=true      : driver_ampdu (HW 802.11 A-MPDU + 16 MB pcap ring)
#      - 45768305=false     : channel_hopping off (full 16/16 AWDL airtime)
#      - 45858082=true      : StartTransfer / EndTransfer daemon notifications
#      - 45841782=2         : MaxAmsduSizeMode::Jumbo (7,935-byte A-MSDU frames)
#      - 45717312/45717314  : 100 ms daemon restart cooldown (down from 1000 ms)
#      - 45822634=16777216  : 16 MB HTTP buffer
#      - 45846284=1048576   : 1 MB transfer chunk size
# 3. Exempts com.google.android.mosey from Doze/AppOps/Cached App Freezer
#    (cmd activity unfreeze --sticky + bg-restriction exempted + standby active),
#    pre-starts ExternalSharingService at boot via am start-service (eliminating
#    cold-start discovery lag & 30s FGS crash), and auto-recovers if Android ever
#    freezes, demotes (oom_score_adj >= 800), or respawns Mosey.
# 4. Runs event-driven mosey_tune watch-net (0% idle CPU, RTNL RTMGRP_LINK) to unlock
#    VHT MCS 9 (866.7 Mbps PHY vs stock MCS 7) on wonder0 and raise mosey0 txqlen=4096
#    within <1 ms of radio bring-up.

TAG="AirDropEnabler"
MODDIR="${0%/*}"
TUNE="$MODDIR/bin/mosey_tune"
PIDFILE="/data/adb/airdrop_enabler.pid"
NETPIDFILE="/data/adb/airdrop_enabler_net.pid"
PKG="com.google.android.mosey"
SVC="com.google.android.mosey/.ExternalSharingService"
ACT="com.google.android.nearby.SHARING_PROVIDER"
LAST_UNFROZEN_PID=""

# Wait for boot completion
n=0
while [ "$(getprop sys.boot_completed)" != "1" ]; do
    sleep 2
    n=$((n + 1))
    [ "$n" -ge 90 ] && exit 1
done

# Give GMS time to settle on cold boots
UPTIME_SEC=$(cut -d. -f1 /proc/uptime 2>/dev/null || echo 999)
if [ "$UPTIME_SEC" -lt 90 ]; then
    sleep 10
fi

# Single-instance guard: terminate any prior watchers
stop_pidfile() {
    local pf="$1"
    if [ -f "$pf" ]; then
        OLD_PID=$(cat "$pf" 2>/dev/null)
        if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
            pkill -P "$OLD_PID" 2>/dev/null
            kill "$OLD_PID" 2>/dev/null
            sleep 1
        fi
        rm -f "$pf"
    fi
}
stop_pidfile "$PIDFILE"
stop_pidfile "$NETPIDFILE"

tune_kernel_net() {
    echo fq > /proc/sys/net/core/default_qdisc 2>/dev/null
    if grep -qw bbr /proc/sys/net/ipv4/tcp_available_congestion_control 2>/dev/null; then
        echo bbr > /proc/sys/net/ipv4/tcp_congestion_control 2>/dev/null
    fi
    echo 0 > /proc/sys/net/ipv4/tcp_slow_start_after_idle 2>/dev/null
    echo 1 > /proc/sys/net/ipv4/tcp_no_metrics_save 2>/dev/null
    echo 0 > /proc/sys/net/ipv4/tcp_autocorking 2>/dev/null
    echo 3 > /proc/sys/net/ipv4/tcp_fastopen 2>/dev/null
    echo 131072 > /proc/sys/net/ipv4/tcp_notsent_lowat 2>/dev/null
    echo 2 > /proc/sys/net/ipv4/tcp_adv_win_scale 2>/dev/null
    echo 33554432 > /proc/sys/net/core/rmem_max 2>/dev/null
    echo 33554432 > /proc/sys/net/core/wmem_max 2>/dev/null
    echo 2097152 > /proc/sys/net/core/rmem_default 2>/dev/null
    echo 2097152 > /proc/sys/net/core/wmem_default 2>/dev/null
    echo 1048576 > /proc/sys/net/core/optmem_max 2>/dev/null
    echo 4096 > /proc/sys/net/core/netdev_max_backlog 2>/dev/null
    echo 600 > /proc/sys/net/core/netdev_budget 2>/dev/null
    echo 8000 > /proc/sys/net/core/netdev_budget_usecs 2>/dev/null
    echo "1048576 4194304 33554432" > /proc/sys/net/ipv4/tcp_rmem 2>/dev/null
    echo "1048576 4194304 33554432" > /proc/sys/net/ipv4/tcp_wmem 2>/dev/null

    # Eliminate IPv6 DAD tentative delay (~1-1.5s EADDRNOTAVAIL on mosey0)
    echo 0 > /proc/sys/net/ipv6/conf/default/dad_transmits 2>/dev/null
    echo 0 > /proc/sys/net/ipv6/conf/all/dad_transmits 2>/dev/null
    echo 0 > /proc/sys/net/ipv6/conf/default/accept_dad 2>/dev/null
    echo 0 > /proc/sys/net/ipv6/conf/all/accept_dad 2>/dev/null
    echo 1 > /proc/sys/net/ipv6/conf/default/optimistic_dad 2>/dev/null
    echo 1 > /proc/sys/net/ipv6/conf/all/optimistic_dad 2>/dev/null
}

ensure_mosey_flags() {
    [ -x "$TUNE" ] || return 0
    OUT=$("$TUNE" patch-flags \
        45768304=b:1 \
        45768305=b:0 \
        45858082=b:1 \
        45841782=i:2 \
        45717312=i:100 \
        45717314=i:100 \
        45822634=i:16777216 \
        45846284=i:1048576 2>&1)
    case "$OUT" in
        patched:*)
            log -t "$TAG" -p i "Phenotype flags updated: $OUT"
            return 10
            ;;
    esac
    return 0
}

ensure_whitelist() {
    dumpsys deviceidle whitelist "+$PKG" >/dev/null 2>&1
    cmd appops set "$PKG" RUN_IN_BACKGROUND allow >/dev/null 2>&1
    cmd appops set "$PKG" RUN_ANY_IN_BACKGROUND allow >/dev/null 2>&1
    am set-standby-bucket "$PKG" active >/dev/null 2>&1
    cmd activity set-bg-restriction-level --user 0 "$PKG" exempted >/dev/null 2>&1
}

promote_mosey() {
    [ -x "$TUNE" ] && "$TUNE" promote >/dev/null 2>&1
}

# Returns 0 if frozen (cgroup.freeze == 1), 1 otherwise
is_pid_frozen() {
    local pid="$1"
    local cgpath
    cgpath=$(awk -F: '$1=="0"{print $3}' "/proc/$pid/cgroup" 2>/dev/null)
    if [ -n "$cgpath" ] && [ -f "/sys/fs/cgroup${cgpath}/cgroup.freeze" ]; then
        [ "$(cat "/sys/fs/cgroup${cgpath}/cgroup.freeze" 2>/dev/null)" = "1" ] && return 0
    fi
    return 1
}

ensure_sticky_unfreeze() {
    local pid
    pid=$(pidof "$PKG" 2>/dev/null | awk '{print $1}')
    [ -z "$pid" ] && return 1
    if [ "$pid" != "$LAST_UNFROZEN_PID" ] || is_pid_frozen "$pid"; then
        promote_mosey
        cmd activity unfreeze --sticky "$PKG" >/dev/null 2>&1
        LAST_UNFROZEN_PID="$pid"
        log -t "$TAG" -p i "Applied sticky unfreeze to $PKG (pid=$pid)"
    fi
    return 0
}

trigger_mosey() {
    ensure_mosey_flags
    local patched=$?
    if [ "$patched" -eq 10 ]; then
        am force-stop "$PKG" >/dev/null 2>&1
        LAST_UNFROZEN_PID=""
        sleep 1
    fi

    local mpid adj frozen
    mpid=$(pidof "$PKG" 2>/dev/null | awk '{print $1}')
    if [ -n "$mpid" ] && \
       dumpsys activity services "$PKG" 2>/dev/null | grep -q "app=ProcessRecord"; then
        adj=$(cat "/proc/$mpid/oom_score_adj" 2>/dev/null || echo 500)
        frozen=0
        is_pid_frozen "$mpid" && frozen=1

        if [ "$frozen" -eq 1 ] || [ "$adj" -ge 800 ]; then
            log -t "$TAG" -p w "Mosey frozen/cached (pid=$mpid adj=$adj frozen=$frozen) — unfreezing & waking $SVC"
            ensure_whitelist
            promote_mosey
            cmd activity unfreeze --sticky "$PKG" >/dev/null 2>&1
            am start-service -n "$SVC" -a "$ACT" >/dev/null 2>&1
            sleep 1
            # If lmkd killed the just-unfrozen cached process, ensure a fresh one is up & sticky-unfrozen
            mpid=$(pidof "$PKG" 2>/dev/null | awk '{print $1}')
            if [ -z "$mpid" ]; then
                am start-service -n "$SVC" -a "$ACT" >/dev/null 2>&1
                sleep 1
            fi
            LAST_UNFROZEN_PID=""
            ensure_sticky_unfreeze
            promote_mosey
            return 0
        fi

        ensure_sticky_unfreeze
        promote_mosey
        return 0
    fi

    ensure_whitelist
    log -t "$TAG" -p i "Starting $SVC (pre-warmed, sticky-unfrozen, top-app)"
    am start-service -n "$SVC" -a "$ACT" >/dev/null 2>&1
    sleep 1
    LAST_UNFROZEN_PID=""
    ensure_sticky_unfreeze
    promote_mosey
}

# 1. Apply kernel network & IPv6 zero-DAD tuning at boot
tune_kernel_net
ensure_whitelist
ensure_mosey_flags
if [ "$?" -eq 10 ]; then
    am force-stop "$PKG" >/dev/null 2>&1
    sleep 1
fi

# 2. Pre-warm ExternalSharingService at boot & lock out Cached App Freezer
am start-service -n "$SVC" -a "$ACT" >/dev/null 2>&1
sleep 1
ensure_sticky_unfreeze
promote_mosey

# 3. Start event-driven RTNL link watcher (VHT MCS 9 = pre:2 bw:2 nss:2 mcs:9, txqlen:4096)
if [ -x "$TUNE" ]; then
    "$TUNE" watch-net 2 2 2 9 4096 </dev/null >/dev/null 2>&1 &
    echo "$!" > "$NETPIDFILE"
fi

# 4. Event-driven Quick Share & Mosey lifecycle watcher (C++ logcat regex = ~0% idle CPU)
# Watches both NearbySharing UI/provider events AND am_proc_bound respawns of com.google.android.mosey
# so any respawned PID immediately receives sticky unfreeze + top-app promotion.
(
    log -t "$TAG" -p i "Started Quick Share AirDrop Enabler v1.3.1 (VHT MCS 9 + HW A-MPDU + Jumbo A-MSDU + FQ/BBR + Freezer Immunity)"
    LAST_TRIGGER=0
    FILTER='SendSurface\(FOREGROUND\)|ReceiveSurface\(FOREGROUND\)|StartTrackingScreen|External sharing provider|ReceiveManagerStart|com\.google\.android\.mosey'
    while true; do
        logcat -T 1 -b main -b events -e "$FILTER" NearbySharing:I am_proc_bound:I *:S 2>/dev/null | while IFS= read -r line; do
            NOW=$(date +%s)
            case "$line" in
                *"am_proc_bound"*"com.google.android.mosey"*)
                    sleep 1
                    LAST_UNFROZEN_PID=""
                    ensure_sticky_unfreeze
                    promote_mosey
                    ;;
                *)
                    if [ $((NOW - LAST_TRIGGER)) -ge 2 ]; then
                        LAST_TRIGGER=$NOW
                        trigger_mosey
                    fi
                    ;;
            esac
        done
        sleep 3
    done
) </dev/null >/dev/null 2>&1 &
echo "$!" > "$PIDFILE"
