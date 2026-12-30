#!/system/bin/sh
ui_print "********************************************"
ui_print "  Quick Share AirDrop Enabler (Magisk)"
ui_print "  v1.3.1 — Pure User-Space Turbo Edition"
ui_print "********************************************"

if ! pm path com.google.android.mosey >/dev/null 2>&1; then
    ui_print "! WARNING: com.google.android.mosey not found."
    ui_print "! Requires stock Nothing OS C5.0-261127-1550+"
    ui_print "! (Android 17) with Quick Share Extension."
fi

ui_print "- Setting permissions..."
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/bin/mosey_tune" 0 0 0755

ui_print "- Features enabled on next boot:"
ui_print "  * Portable HW A-MPDU + Jumbo A-MSDU patching"
ui_print "  * VHT MCS 9 (866.7 Mbps PHY) via RTNL netlink"
ui_print "  * top-app CPU/IO promotion + FQ/BBR 32MB TCP"
ui_print "  * Sticky App Freezer immunity & auto-recovery"
ui_print "  * Zero-DAD instant discovery + pre-warmed Mosey"
ui_print "  * Zero /system or kernel modifications"
ui_print "- Reboot to activate!"
