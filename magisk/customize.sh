#!/system/bin/sh
SKIPUNZIP=0

ui_print "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
ui_print "  Quick Share AirDrop Enabler v1.1.0"
ui_print "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"

if ! pm path com.google.android.mosey >/dev/null 2>&1; then
    ui_print "! WARNING: com.google.android.mosey (Quick Share Extension) not found"
else
    ui_print "- Found com.google.android.mosey"
fi

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/service.sh" 0 0 0755
ui_print "- Installed cleanly (pure user-space, no system modifications)"
