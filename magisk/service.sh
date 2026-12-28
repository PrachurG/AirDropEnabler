#!/system/bin/sh
# Event-driven Quick Share <-> AirDrop (Mosey) enabler (v1.1.0).
# Listens to NearbySharing foreground events via logcat (0% idle CPU) and starts
# com.google.android.mosey/.ExternalSharingService as a regular background service
# (with Doze whitelist) so Android never kills it after the 30s FGS timeout.

TAG="AirDropEnabler"
PIDFILE="/data/adb/airdrop_enabler.pid"
PKG="com.google.android.mosey"
SVC="com.google.android.mosey/.ExternalSharingService"
ACT="com.google.android.nearby.SHARING_PROVIDER"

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
    log -t "$TAG" -p i "Quick Share foreground active — starting $SVC"
    am start-service -n "$SVC" -a "$ACT" >/dev/null 2>&1
}

# Apply battery/Doze whitelist once at boot
ensure_whitelist

(
    log -t "$TAG" -p i "Started event-driven Quick Share AirDrop watcher v1.1.0"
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
) >/dev/null 2>&1 &
echo "$!" > "$PIDFILE"
