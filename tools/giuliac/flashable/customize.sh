# (run by the root app that installs module zips: FolkPatch/APatch, Magisk, KernelSU)
SKIPUNZIP=1
unzip -oq "$ZIPFILE" recovery.img recovery.sha256 slot flash.sh -d "$TMPDIR" || abort "! the zip cannot be unpacked"
ui_print "- iOS for the OnePlus Ace 5: the start image in Recovery"
sh "$TMPDIR/flash.sh" "$TMPDIR/recovery.img" "$(cut -c1-64 "$TMPDIR/recovery.sha256")" "$(cat "$TMPDIR/slot")"
rc=$?
rm -f "$TMPDIR/recovery.img"
[ $rc = 0 ] || abort "! not installed (see the line above)"
unzip -oq "$ZIPFILE" module.prop -d "$MODPATH"
# nothing is to stay as a module: gone at the next restart
touch "$MODPATH/remove"
ui_print "- to start iOS: restart into Recovery. A normal restart is Android"
