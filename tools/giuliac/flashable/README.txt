iOS on the OnePlus Ace 5: the start image as a flashable zip

FOR THE PHONE IT WAS MADE WITH ONLY. Do not pass it on: it holds Apple's software, this phone's own firmware and device trees,
and the made-up serial number its iOS goes by.

It writes one partition, the Recovery of the slot Android runs from. It does not bring iOS itself: that is on the phone's storage
(patcher.sh puts it there), and the zip stops if it is not. Android, its apps and iOS's data are not touched.

What it is for: an Android update may put Android's own Recovery back. This brings iOS's start image again, without a computer.

INSTALL, one of:
  Root app       FolkPatch/APatch, KernelSU or Magisk: Modules > install from storage > this zip. It needs no restart; the entry in the
                 list goes away by itself after one. (Tried with FolkPatch.)
  Computer       unpack the zip; Android running, USB debugging on:  bash flash-from-pc.sh
  Recovery       a custom recovery started from memory (fastboot boot ...), with the phone's storage unlocked. Not tried.

It stops, with nothing written, on another phone, on the other slot, or if the image or the backup is not whole.

START iOS:       restart into Recovery. A normal restart is Android.
BACKUP:          the Recovery until now is kept in  Internal storage/ios-recovery-backup/recovery-XXXXXXXXXXXX.img
GO BACK:         bash flash-from-pc.sh --restore /data/media/0/ios-recovery-backup/recovery-XXXXXXXXXXXX.img
