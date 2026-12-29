#!/system/bin/sh
# Event-driven Quick Share <-> AirDrop (Mosey) enabler & speed optimizer (v1.2.0).
# - Whitelists com.google.android.mosey from Doze/AppOps & starts ExternalSharingService
#   via am start-service (eliminating the 30s FGS crash on long transfers).
# - Enables hardware 802.11 A-MPDU + larger HTTP/chunk buffers in Mosey's Phenotype snapshot.
# - Tunes Linux TCP stack (BBR, 16MB rmem/wmem, no slow-start-after-idle) for AWDL throughput.

TAG="AirDropEnabler"
MODDIR="${0%/*}"
PIDFILE="/data/adb/airdrop_enabler.pid"
PKG="com.google.android.mosey"
SVC="com.google.android.mosey/.ExternalSharingService"
ACT="com.google.android.nearby.SHARING_PROVIDER"
PB_SRC="$MODDIR/mosey_shared.pb"
PB_DST="/data/user/0/com.google.android.gms/app_phenotype_shared/s5RFvqvtlbXHj_6aZb7usA==/QheAx_hRQRlcc32GD8w5vA==.pb"

# Wait for boot completion
n=0
while [ "$(getprop sys.boot_completed)" != "1" ]; do
    sleep 2
    n=$((n + 1))
    [ "$n" -ge 90 ] && exit 1
done

# Give GMS time to finish post-boot initialization on fresh boots
UPTIME_SEC=$(cut -d. -f1 /proc/uptime 2>/dev/null || echo 999)
if [ "$UPTIME_SEC" -lt 90 ]; then
    sleep 10
fi

# Single-instance guard: terminate any prior watcher and its logcat child
if [ -f "$PIDFILE" ]; then
    OLD_PID=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
        pkill -P "$OLD_PID" 2>/dev/null
        kill "$OLD_PID" 2>/dev/null
        sleep 1
    fi
fi

tune_tcp() {
    if grep -qw bbr /proc/sys/net/ipv4/tcp_available_congestion_control 2>/dev/null; then
        echo bbr > /proc/sys/net/ipv4/tcp_congestion_control 2>/dev/null
    fi
    echo 0 > /proc/sys/net/ipv4/tcp_slow_start_after_idle 2>/dev/null
    echo 1 > /proc/sys/net/ipv4/tcp_no_metrics_save 2>/dev/null
    echo 16777216 > /proc/sys/net/core/rmem_max 2>/dev/null
    echo 16777216 > /proc/sys/net/core/wmem_max 2>/dev/null
    echo 1048576 > /proc/sys/net/core/rmem_default 2>/dev/null
    echo 1048576 > /proc/sys/net/core/wmem_default 2>/dev/null
    echo 4096 > /proc/sys/net/core/netdev_max_backlog 2>/dev/null
    echo "524288 2097152 16777216" > /proc/sys/net/ipv4/tcp_rmem 2>/dev/null
    echo "524288 2097152 16777216" > /proc/sys/net/ipv4/tcp_wmem 2>/dev/null
}

ensure_mosey_ampdu() {
    if [ -f "$PB_SRC" ] && [ -f "$PB_DST" ]; then
        if ! cmp -s "$PB_SRC" "$PB_DST" 2>/dev/null; then
            OWNER=$(stat -c '%u:%g' "$PB_DST" 2>/dev/null)
            SECTX=$(ls -Z "$PB_DST" 2>/dev/null | awk '{print $1}')
            cp "$PB_SRC" "$PB_DST" 2>/dev/null
            [ -n "$OWNER" ] && chown "$OWNER" "$PB_DST" 2>/dev/null
            chmod 644 "$PB_DST" 2>/dev/null
            [ -n "$SECTX" ] && chcon "$SECTX" "$PB_DST" 2>/dev/null
            log -t "$TAG" -p i "Applied Mosey HW A-MPDU Phenotype override"
        fi
    fi
}

ensure_whitelist() {
    dumpsys deviceidle whitelist "+$PKG" >/dev/null 2>&1
    cmd appops set "$PKG" RUN_IN_BACKGROUND allow >/dev/null 2>&1
    cmd appops set "$PKG" RUN_ANY_IN_BACKGROUND allow >/dev/null 2>&1
}

trigger_mosey() {
    if pidof "$PKG" >/dev/null 2>&1 && \
       dumpsys activity services "$PKG" 2>/dev/null | grep -q "app=ProcessRecord"; then
        return 0
    fi
    ensure_whitelist
    ensure_mosey_ampdu
    log -t "$TAG" -p i "Quick Share foreground active — starting $SVC"
    am start-service -n "$SVC" -a "$ACT" >/dev/null 2>&1
}

# Apply optimizations once at boot
tune_tcp
ensure_whitelist
ensure_mosey_ampdu

(
    log -t "$TAG" -p i "Started Quick Share AirDrop watcher v1.2.0 (BBR + HW A-MPDU)"
    LAST_TRIGGER=0
    while true; do
        logcat -T 1 -s NearbySharing:I 2>/dev/null | while IFS= read -r line; do
            case "$line" in
                *"A SendSurface(FOREGROUND)"*|*"A ReceiveSurface(FOREGROUND)"*|*"Checking if provider com.google.android.mosey is enabled"*)
                    NOW=$(date +%s)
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
