# OnePlus Ace 5 (giuliac: PKG110, project 23851, SM8650)

Started 2026-12-28 from the phone's own live device tree. Features on: `cpufreq-epss` (for the speed cap), `buttons-pmic`, `touch-s3910`.

| Verified on the phone, 2026-12-28 | How |
| --- | --- |
| The bootloader takes RAM boots | the ROM's own unrooted boot.img by `fastboot boot`: Android came up without root |
| UEFI, boot shim and loader start | `fastboot getvar product`: `xnuloader`; about 20 s after the boot command |
| The board is recognised | log: `platform giuliac`, `display 1264 x 2780 at d5100000` |
| USB | the loader's commands and log over fastboot |
| Storage, read only | `oem ufs`: 6 units, every GPT checksum right |

| XNU 12377.121.6 on one and on eight cores | runs that came back with their logs, no panic |
| init, then iOS 27.0's launchd, daemons and SpringBoard starting, from RAM | the Apple logo on the screen, 2026-12-28 12:13 |
| Temperature sensors (thermal=1) | 47.9 C at start, 95 C in iOS's start without a speed cap |
| The lock screen of iOS 27.0, drawn in software, from RAM | screenshot 12:27, about a minute after the start; 53-58 C with the cap |
| Power and volume keys found and read (buttons=1) | log: PMIC arbiter 0x70010000 (version 7, 896 channels), both keys' blocks of the kind expected; no press tried yet |
| Touch (touchscreen=1) | chip "S3910PA0B0-15.2", config AA577013; a swipe followed from the bottom edge up, and it unlocked iOS, 12:39 |
| The home screen of iOS 27.0, reached by touch | screenshot 12:39, 58 C then, 70.5 C at most in that run |

**Heat.** The bootloader leaves cpu2-4, cpu5-6 and cpu7 at their tables' top rows. With every core busy iOS's start took the chip
to 95 C in 20 s; an earlier run with cpufreq=1 as well ended in the bootloader's crash dump mode (heat is the likely reason, not
proved: that run left no log). Always run with `cpu_cap=1500 thermal=2`.

Not tried: the drivers of the GPU, Wi-Fi, sound, cameras, modem; anything on the phone's storage.

## Build and start (nothing is written to the phone)

    LOADER_CFLAGS="-DPAYLOAD_BASE=0xE2000000ULL -DLOADER_NO_LOG_PARTITION" LOADER_BASE=0xE8000000 arch/arm64/boot/build.sh
    python3 arch/arm64/boot/mkpayload.py -o payload.bin loader.efi=arch/arm64/boot/loader.efi --usb
    uefi/build-giuliac.sh MU SILICIUM_UEFI.fd
    FD_BASE=0xA7100000 PAYLOAD_BASE=0xE2000000 python3 tools/ios-hyper/mkbase.py --mu MU --fd SILICIUM_UEFI.fd \
        --dtb MU/Resources/DTBs/giulia.dtb --payload payload.bin -o base.img
    python3 tools/ios-hyper/mkgiuliac.py base.img -o test.img
    avbtool add_hash_footer --image test.img --partition_name boot --partition_size 201326592 \
        --algorithm SHA256_RSA4096 --key testkey_rsa4096.pem --rollback_index 1796428800
    fastboot boot test.img

- `LOADER_NO_LOG_PARTITION`: without it the loader writes its log to this phone's `logdump` partition at every start.
- `mkgiuliac.py`: the gzip image with a ramdisk was refused ("Invalid Parameter"); with the BootShim's own kernel header
  the bootloader said OKAY and stayed in fastboot. Uncompressed with a GKI-like header starts. Whether the AVB footer is
  needed was not tried.

## Pieces of old pictures on the screen (found and fixed 2026-12-28)

Seen: strips of an older frame, a faded scroll bar's dots, at random in every app and staying while the screen stood still. Each piece one row
high and 64 bytes wide: a cache line. The GPU draws the window server's three buffers past the processor's caches, and the display's
driver read them through the caches without dropping what it had kept from the time before. `fb_fresh=1` (the default) drops the rows before
they are read; `fb_fresh=2` counts what would have been wrong: 190,415 pieces in about a minute of use. `gpu_coh=1` (the default) closes a
second gap: Turnip's transport tells the kernel that the plug-in pushes shared surfaces out of the cache, the plug-in, on iOS 27, leaves it to
the kernel; no picture has been tied to that one alone. Screenshots of a moving screen mix several frames: only still ones say anything.

## Wi-Fi (`nw=1`, 2026-12-28)

The chip is a WCN7850 ("kiwi", 17cb:1107) on PCIe 0. Seen on the phone: the link at Gen 2 x2 in 15 ms, the phone's own firmware
(WLAN.HMT.2.0-01788) up to "firmware ready" 1.4 s after the start, a scan over both bands.

- **The loader** (`loader { uefi-wifi; }`, `src/wifi_power.c`) turns on nine supplies, two power domains, twelve clocks and CESTA's D0
  request through the UEFI's own drivers, once a stay. `src/giulia_wifi/` is github.com/tycykp/UniXNU-OnePlus-Ace5's
  (BSD-2-Clause-Patent, commit aaa100d1), as it is. `nw_loader=1` looks and switches nothing on.
- **The kernel** (`drivers/board/pcie.c`, the `kiwi_` steps) makes the controller and its PHY, trains the link, and gives the chip memory
  through the touch screen's SMMU bank (70): touch has to be on. On the way back it puts the chip in reset and gives its streams back.
  `pcie=1` to `pcie=6` does it a step at a time and stops.
- **The runtime** is the Xiaomi's (`external/ath12k/build.sh`), with Linux's own settings for this chip (`nw_kiwi()` in `nw.c`).
  The object links GPL-2.0-only files of Linux (MHI host, QMI) into the kernel: a kernel with it in is for your own phone, not to pass on.
- **Its memory** is non-cacheable on both sides (`pcie_radio_attr` 0x44 with `nw_uncached=1`): write-back on the chip's side alone, 5 starts
  of 17 went wrong; so, 14 of 14 were good.
- **5 GHz** needs WMI_PDEV_SET_MAC_CONFIG at the start (`nw_hwmode=0x1ff`, the default here), which OnePlus's driver sends and ath12k does
  not: without it the chip hears nothing there and says so nowhere (its busy counters stay at 68 of 50000). Tried and not the cause: the
  board data file, BOB1, the cold-boot calibration, the shared-antenna question.
- **The firmware** is the phone's own: `tools/giuliac/get-wifi-fw.sh ROM`. The board answers id 0xff; OnePlus's driver then
  picks the board data by region: `bdwlan.b0c` here.

## Starting without the PC (works, 2026-12-28)

`make-recovery.sh` makes `out/ios-recovery.img` for the recovery partition of the slot in use: the UEFI and the loader, and at 8 MB the start-up
disk, the kernel, the small image and the boot arguments (`mkrecovery.py`'s bundle). iOS then starts by "restart to recovery"; a normal
start stays Android's, no slot is switched, no other firmware touched. Android's own recovery is gone until it is written back.

- For a recovery with a kernel of its own this phone's bootloader loads `recovery` and `dtbo` only, while an image of header version 3 or 4
  needs `vendor_boot` too: it goes back to fastboot without a word. Version 2, with the device trees inside (`mkv2.py`), starts, from memory
  and as the recovery. The bundle is at 32 MB then, not 8.
- "boot-recovery" left in misc brings every start back to fastboot when the image is refused; `fastboot boot out/ios-recovery.img` takes it out.
- Android leaves "boot-recovery" in misc, for which the bootloader would come back at every start: the loader takes that word out first.
- Volume Down held at the start: the loader waits for the PC. A bundle that is missing or damaged: the same.
- `rtc=1`: the PMK8550's clock and the offset kept by a start with the PC. `usb=0`: the loader keeps answering the PC.

## Garbled labels, and Maps' satellite view (2026-12-28)

- Whole labels and symbols came out as stripes: Turnip's darwin backend remembered which IOSurface lay at an address for good. A program's memory
  mapped there later, a label's picture, was taken for that surface: its pixels, the label's rows. An address is the surface's only while an
  import of it lives now (`tu_darwin_forget_surface`). `memory at ... where surface N was` in the log counts what would have been taken.
- Maps' satellite view gives its passes a tile size and an imageblock sample length, for which all its command buffers were refused (the map
  stood still). Nothing that is let through reads them: ignored.
- WebGL 2 (Windy.com's map): Safari's ANGLE makes no such context below GPU family Apple 4, and the driver says Apple 3. ANGLE alone is told 4.
- `remote_touch=1` and `fastboot oem touch X0 Y0 X1 Y1 MS`: a finger from the PC, for tests with nobody at the phone.

## Still to do (as of 2026-12-28; today: [the handover](../../../../../Documentation/giuliac-handover.md))

- GPU: Adreno 750. The drivers here are for the A660 family and the Adreno 840; without one iOS draws in software.
- Touch: synaptics.c now has this phone's wiring beside the Xiaomi's (syna_wirings[]) and reads the report's layout from the chip.
- Modem, sensors, cameras: other parts than the Xiaomi's.
- AegirPoster (a wallpaper extension) crashed 40 times in the first nine minutes: started again and again, not looked into.
- (At that time) the battery shown was not the phone's: see the last section.

The scripts beside this checkout do the whole of it from RAM: `build-kernel.sh`, `prepare-ios.sh`, `build-images.sh`, then
`run-ios.sh NAME SECONDS "touchscreen=1 syna_pins=0"` (upload about 3 minutes, screenshots in logs/shots-NAME).

## Graphics: what there is to build from (looked at 2026-12-28, nothing taken yet)

- User space: Mesa at external/turnip's pinned commit already has this GPU (freedreno_devices.py: "FD750", KGSL id 0x43051401, the
  live tree's qcom,chipid). It talks to the kernel through UniXNU/Adreno740's NativeAdrenoABI.h (MIT), as here on the Xiaomi.
- Kernel: a driver for the Adreno 750 (gen7-9-1) is missing. The shape to follow is drivers/board/adreno_gen8.c (hakios_gpu_*, called by
  drivers/iokit/BoardGPU.cpp). lonzzi/UniXNU-houji (Xiaomi 14, same chip) carries vendor/Ace5Gmu: giulia_gpu_{firmware,hfi,
  memory,scm}.h, BSD-2-Clause-Patent. UniXNU/Adreno740 (MIT) is the nearest whole driver. The Y700 port's own work is GPL-2.0: not
  for a kernel under the APSL.
- Firmware from the phone's own /vendor/firmware: gmu_gen70900.bin, gen70900_sqe.fw, gen70900_aqe.fw, gen70900_zap.mbn.

## The GPU (2026-12-28)

`drivers/board/adreno_gen7.c`, feature `gpu-gen7`: an Adreno 750v2, made from the Xiaomi's `adreno_gen8.c`; registers from
`tools/gen7-regs.py`. Needs `firmware/giuliac/fw/{gmu_gen70900.bin,gen70900_sqe.fw,gen70900_zap.mbn}`, read off the phone's
`/vendor/firmware` (not in the repository). `gpu7=N` runs phases 1 to N and undoes them; `gpu=1` runs all and keeps the GPU.

Seen on the phone, each phase from RAM: GMU firmware 4.2.20 up, TrustZone's `gpu_init_regs` 0, the 3D core powered, the
command processor started, the zap shader authenticated, a word written on command, an indirect buffer run; 45 C, no panic.

- The GMU's always-on counter (0x1f888) reads 0 even with the GMU running: nothing here relies on it.
- Before "prepare slumber" the GBIF has to be halted *and released*: left halted, the GMU does not answer and the core keeps its power.
- The phone's speeds are the twelve of `qcom,gpu-pwrlevels-0` (231 to 903 MHz); 680 is the ceiling by default (`gpu7_speed=8`).

`buttons { volume-swapped; }`: OnePlus's tree labels the GPIO "volume_up" but gives it key code 114, volume down.

Android must have finished starting (`sys.boot_completed`) before `adb reboot`: asked at 21 s, its shutdown locks up for five minutes.

## Speed (2026-12-28)

(The first settings; since then cpu_cap=3200 park_small=1, and the guard below.) `cpu_cap=2200 cpu_gov=1 park_small=0 thermal=1 th_gtrip=740 th_gclear=680 th_period_ms=300`: the cores by their load, at most 2.2 GHz,
200 MHz less for each step of the heat guard. iOS's start peaks at 75 C, idle is 53 C. (Before: 1.5 GHz all along with thermal=2.)
The guard does not park "the prime cores" here: the loader calls six of the seven that.

The guard's limits are 85 / 77 C since the evening of 2026-12-28 (th_gtrip=850 th_gclear=770). With 74 / 68 one peak of a second took it to
step 8 of 9 and it stood at 6 six seconds later, at 71 C: the big cores at 1.8 to 2.2 GHz of 3.2. While a finger drags a page of the home
screen its main thread runs three quarters of the time and more (prof=SpringBoard prof_main=1), so at that speed the page stood still for one
to five frames and then jumped. Android's own limits on this phone (its device tree): the cores 108 C and more, one sensor 90, the GPU 95,
the memory 90.

(Until 2026-12-31; see "Heat in use" for what is there now.) `fast_cores=0x80`: the Cortex-X4 is in one MPIDR cluster with the others, so fast_pri= (interface threads to the prime cores) did nothing;
now its number is given. The kernel's own threads (the display driver's scale every frame) stay off it, and on its way to idle it pulls the
thread of the frontmost program's priority or above from a slower core (`fast_pull=0`: off). Calendar's main thread, busy 78 to 92 % of a scroll:
on the X4 12 %, 24 to 27 % without the kernel's threads, 82 to 84 % with the pull; 87 frames a second, then 94 to 95.

`identity=`: always give it (tools/identity.py giuliac; run-ios.sh and make-recovery.sh do). Without it iOS has another serial number and
ECID at every start. With it, and with the icon service left to finish once (about 78 s of core time, under a minute and a half), the next
start used 2 s for icons and the phone was quiet half a minute after its start.

Measured then, home screen pages: 111 to 115 frames a second while moving, 4 to 5 % late. YouTube in Safari with its video playing: 86, 28 %
late: the video is a layer of its own, and the display driver lays the page over it on the processor, 7.5 to 8.2 ms a frame (2 of 7 cores).
`cadetach=0` (the default here now; it froze the screen on popsicle, not here): iOS draws the video into the one frame with the GPU. 112 to 115
frames a second in a playlist, 95 in 100 on time, 2.3 to 3 ms in the driver, half the processor time; on the page of the 86 above 99 to 110,
93 in 100, 3.4 to 4.2 ms. The one layer is still scaled by the processor (1.5 ms).

What is left of the lag in a run from RAM: shaders compiled at first use (12.5 s of the window server's time, up to 0.5 s each) are lost at
every start, as is iOS's first-start work, and the system image takes 5.3 GB of the memory. All three end with iOS on the storage.

## No text on the screen (2026-12-28, evening)

The UEFI drew its whole debug log into the framebuffer (FrameBufferSerialPortLib: now only once an exception or a failed assertion is in it),
the loader said each step (`-DLOADER_QUIET`: the start picture instead; a start without a computer that fails shows the text again), and starts
from the PC had `-v` (configs/phone_quiet_defconfig has not). The log over USB is as before. With the text: `LOADER_TEXT= build-loader.sh`,
`DEFCONFIG=phone_first run-ios.sh`.

## iOS on the storage (2026-12-28)

`IOS_HYPER_DEVICE=OP5D2BL1 tools/ios-hyper/phone/install-system.sh SYSTEM.apfs 128`, then `tools/giuliac/start-ios.sh NAME SECONDS`. Clover's gsid
wants the slot named (`--install-dir /data/gsi/dsu/dsu`) and restarts into the image unless told `--no-reboot`: the script does both.
Undo: `gsi_tool wipe` as root in Android (iOS's data goes too).

Checked before the first write: the loader read all 5.26 GB of the system back the same; first, middle and last block of every later
extent (127) read as zeros through the raw partition; Clover started, `boot_b` unchanged. The kernel's reads of six other partitions
gave the hashes Android gives.

Brightness: `backlight=2 backlight_dma=1 fb_hz=60`, 10 to 3515 (the panel's normal range; 4094 is its boost). The registers backlight.c
names POPSICLE_* are SM8850's and are never mapped on another board.

The first run wrote 622 MB of iOS's data in 637 writes, all read back the same. The second start took it from there: the window server's
shader compiling 7.1 s -> 0.7 s, its longest pause 406 -> 77 ms. Without a light sensor automatic brightness is kept off (inject_brightness.c):
CoreBrightness took the silence for the dark.

## 120 Hz (2026-12-28)

The panel refreshes every 8.378 ms (119.4 Hz) as the bootloader leaves it, read out in 6.95 ms ("display-scan"; the display clock block had
to be mapped past 16 KB, its power switch is at 0x9000). No panel command is sent. `fb_hz=120` tells iOS, `fb_scan=2` gives it the panel's
own refresh and writes frames at once: 0.7 to 1.5 ms each. `fb_scan=1` writes behind the readout and cannot keep up here (10.8 ms each, the
readout takes 83% of a refresh): `fb_flip=1`, below, is what is free of tearing.

While something moves: the cores at 1.8 GHz at least (`cpu_floor`), the GPU at 578 MHz (`gpu7_least`). Half the frames within 9 ms of the
one before (16 to 17 before), 95 in 100 within 35.

Open: iconservicesagent draws its icons again at every start (86 of 86 the same icon and size as the start before), a core and more for two minutes.

`fb_flip=1` (board/adreno.c, hakios_flip_*): VIG0 and VIG1 fetch the two halves from one address, autorefresh is on and the display's SMMU bank
translates nothing, so a frame is drawn into one of three buffers (the bootloader's, two in lowdma) and the address turned; the hardware takes
it within a refresh. `fb_flip_test=900` with a trial: 900 turns at 119.5 a second, none lost, the GPU and the brightness commands at work beside it.
Settings scrolled: 109 frames a second, 95 in 100 within 13 ms. Screenshots over USB show the bootloader's buffer, so one frame in three.

The loader takes a boot line of 607 characters, its own words included; a longer one ended in a reset here. The usual options are the kernel's
own for "giuliac" (pexpert/arm/pe_bootargs.c), and `bench run` refuses a line that is too long.

fs/ramfs: a commit takes in what programs changed through mappings of files (298 files at the first look): before, those were lost at every end.
The icons are drawn again at every start all the same (98): not found yet.

## Heat in use: which core, and how fast (2026-12-31)

In use the chip reached 95 C, and four of five of its hottest looks were at one place, the Cortex-X4: `fast_cores=0x80` sent it all the interface's work, and
every touch took it and the others to 2.9 GHz for 0.7 s. EPSS keeps each row's voltage beside its speed (0x200, mV); with the figures of
Android's device tree (`dynamic-power-coefficient`) that gives what a cycle takes, in pJ:

| | 1.8 GHz | 2.3 GHz | 2.9 GHz |
|---|---|---|---|
| A720 | 124 | 157 | 212 |
| X4 | 301 | 376 | 493 |

So now the programs' work goes to the three A720 of cores 2 to 4 first (`fast_cores=0x1c`), the X4 takes what the others have no room for (`spare_cores=0x80`),
at 2.5 GHz at most (`cpu_prime=2500`), a touch raises the others to 2.3 GHz (`cpu_boost=2300`), and a burst of work runs no faster than that for its first 32 ms
(`cpu_burst=2300`); what takes longer has the top row after it. That alone cost the programs whose main thread is busy all the time they are scrolled:
Calendar (98 % of a core) drew 78 frames a second for 104. So while one core has nearly all it can do for longer than an eighth of a second, the programs' work
goes to the X4 after all, at up to 2.7 GHz (`cpu_heavy=2700`), until it is calm again.

The same swipes, the two ways in turn every 6 s of one run (`cpu_ab=6`), before and now: the Home Screen, Search and Settings 884 and 464 mW,
11.4 and 6.6 mJ a frame, 87.9 and 88.2 % of the frames on time (48 s of each); Calendar 11.0 and 10.3 mJ a frame, 79.7 and 81.0 % on time (24 s of each). The processors
alone, reckoned from their load (`tl: e` in the log, every 10 s): not measured, and without leakage and the rest of the chip.

## The video chip (2026-12-31)

H.264 and HEVC are decoded by the SM8650's own codec ("Iris33", `drivers/board/vidc_sm8650.c`, `vidc=4`, the default), no longer by FFmpeg on the
processors. Its firmware is the phone's own (`vpu33_4v.mbn` from the vendor partition, `pull-phone.sh`); without the file, or for what it does not take
(interlaced H.264, over 4096 pixels), or after an error of its own, FFmpeg decodes as before. `/private/var/tmp/hwdec-off` keeps programs off it.

Through VideoToolbox, as an application has it (`rc.jobs.video`), every picture the same as FFmpeg's, bit for bit:

| | to decode one | to copy it into iOS's surface |
|---|---|---|
| H.264 1280 x 720 | 1.7 ms | 0.3 ms |
| H.264 1920 x 1080 | 3.3 ms | 0.6 ms |
| HEVC 3840 x 2160, ten bits | 5.3 ms | 3.6 ms |

videocodecd's processor time for the same 720p stream: 2.2 to 2.4 s in 10, with FFmpeg 4.0 (H.264) to 6.9 (HEVC).

What it took, each found the hard way (a block touched without power, or a bus left waiting, ends in Qualcomm's crash mode, USB 05c6:900e:
`fastboot` does not see the phone until it is restarted):

- **The SMMU bank is shared** with the touch screen, the Wi-Fi chip and the cameras. Without `SCTLR.HUPCF` one device's fault stops everybody's
  accesses: a stray write of the video chip's had silenced the Wi-Fi.
- **The queues are uncached.** The chip's "read" lies beside our "write" in one line of the cache.
- **Its power stays on once it is.** The codec itself is off between pictures by the firmware's hand (its GDSC is given to the hardware, as Android
  does), and with nobody decoding for three seconds all its clocks and the PLL stop. The controller's GDSC, once off, never went on again.
- **A line's length is told in pixels**, not in bytes: ten bits said in bytes went past the picture's end.
- The live log is one to three seconds behind when the phone goes down: the last line in it is not the last thing that happened.

VP9 decodes too (`vidc=3`), but iOS does not ask for it here. YouTube's HDR is not switched on by this.

## The flashlight (2026-12-31)

The PM8350C's flash LED (`torch=3` in the loader's line: it tells iOS that there is a flash), at Android's 125 mA at most and 30 s at a time. It is on the
lock screen. Control Center keeps the layout it was first given, without one: hold an empty place, "Add a Control", Flashlight.

Its brightness is iOS's: SpringBoard's four levels are 0.2, 0.4, 0.7 and all of those 125 mA (components/flashlight/sb_flashlight.c). While it is on, and a second
after, iOS is told of the light there was before (`ssc_light_told()`, drivers/board/ssc_sm8850.h): it raised the screen from 430 to 860 of 1000 within two seconds
of the light coming on, most likely for what the sensor under the screen saw of it. Not tried on the phone yet; the log says what the sensor saw.

## Photographs of the main camera (2026-12-31)

The preview is the IMX906 at 2048 x 1536 (sixteen pixels as one). For a photograph the sensor goes to 4096 x 3072 for one frame and back
(`HAKIOS_CAMERA_FULL`, camera_sm8650.c `full_take()`); the preview stands for some 0.3 s. Every pixel, 8192 x 6144, can be taken the same way (a: 2, 0.35 s).

- Both lists are the phone's own (`com.qti.sensormodule.sunny_imx906.bin`, by tools/giuliac/phone-tables.py). The 12 million pixels come over the preview's link. The 50 million
  need their own, faster one (0x0552, the line receiver's settings for 3.3 Gsym/s) and their own line length, 11424: with any other the sensor leaves out
  pieces of 512 pixels, sends fewer lines, and every checksum is right.
- The frames go to memory of their own, the last gigabyte of the bank the cameras share with touch and Wi-Fi, and are read apart from the preview's
  (`HAKIOS_CAMERA_FULL_AT`).
- The shutter (components/camera/src/camera_device.c `full_frame()`) takes the 12 million up to a gain of 16; darker, or when no frame comes, the preview's. It is exposed for
  1/60 s where that takes no more gain than 8. The picture is made in camera_isp.c `isp_render_still_nv12()`.
- iOS's file is 12 megapixels either way: this image has the iPhone 11's camera description only.
- To test without a scene: `cam65_bars=1` puts the sensor's own colour bars in (`darwin/userland/rc.jobs.full`, `rc.jobs.photo`). A "1" or "2" in
  `/private/var/tmp/camera-full` takes 12 or 50 million in any light and tells the photograph's colours in the log.

## The display dark: the doze (2026-12-31)

The screen never went off by itself: `noautolock=1`, from the first days, was still among the default boot arguments. It is an option for tests now.

With it dark, a still phone's processors did 2.1 s of work in 12, and 85 % of that was asking: the Wi-Fi's loop, the links to the modem and the audio DSP,
the speakers' feeder, the touch chip and the governor every 2 to 8 ms, and in backboardd the sensors' threads, seventy looks a second. Three seconds after the
display went dark, with nothing heard and no call, they all wait for the same moments, 40 ms apart (`drivers/board/doze.c`, `hw.doze`), and the
sensors' threads for 250 ms; the governed cores stay under 1.4 GHz. The display on, or a sound, ends it at once (`doze=0`: never). 0.93 s in 12 instead of 2.17, with everything in it
(one start of each, looked at four minutes after it).

**The Wi-Fi is left out of it.** In one of six starts with the Wi-Fi's loop and the look at its pins in the doze (`nw_doze=3`) the Wi-Fi lost the network twice, joined
again, and then carried no frame for two minutes. Five others were fine, as were three without a doze and three with it but for those two, which is the
default. Its frames are in the log at every stage now (`nw:   data:`). Without the two the processors' time in the dark is some 1.3 s in 12.

"Off" is brightness 0, and the interface went on sending the panel its picture 120 times a second. It is a command-mode panel with a memory of its own,
so `INTF_TEAR_AUTOREFRESH_CONFIG` is 0 while it is dark and has its old value again when it is lit (24 frames in 200 ms at once). What does
not work: `CTL_START` for a single frame meanwhile. When it meets another update the flush stays pending (0x20003) and the interface sends nothing any
more, autorefresh or not. So a frame drawn in the dark switches the repeating on until the pipes have taken it. `dark_scan=1`: as before.

Not done: the panel's own sleep (DCS 28, 10), which needs somebody to look at the glass, and the cores' power collapse. Android's idle states here are
`rail-pc` (PSCI 0x40000004, worth it from 7 to 8 ms), `l3-off` (0x41000044) and `llcc-off` (0x4100c344, from 10 ms); XNU here takes the retention state
alone (0x4), as the others lose a core's registers. The watts at the plug do not show any of this: charging hides it, and the chip rests at some 49 C on the cable
either way. What was compared is the processors' time.

## Stability (2026-12-28), beside the Xiaomi 17 Pro Max

- `vbat=1` (the kernel's default here): board/vbat_sm8650.c, the battery's voltage from the PMK8550's converter and whether the cable is in; the level is an
  estimate (one point of Android's, 4246 mV at 92 %). No charger register is touched. First reading: 4184 mV, cable in.
- `park_small=1 cpu_cap=3200`: with the one small core kept for when the six others are full, Calendar scrolls at 82 to 96 frames a second (52 to 64
  with applications on it).
- Five starts of the day looked through: no kernel panic, no GPU recovery. Every start: faceunlockd crashes once (Face ID's helper, no camera here),
  StocksWidget is ended by runningboardd.
- The icon store has one icon in it however many are drawn: iconservicesagent does not get to save them.
- pacstrip turns PACGA into EOR, and iOS 27's libobjc hashes class names with PACGA: with Facebook's 60000 classes a look-up by name read
  1282 names instead of 1.5 (12-30). `darwin/tools/objchash.py` puts CRC32C in that one function, 48 bytes, after pacstrip and fips26.
- The focus sweep: a frame shows the lens where it was one step before (12-30; drivers/board/lens_sweep.h, workbench/lens_sweep_test.c).
  Every FocusNow has to be reported as over in the frames' metadata, or iOS drops the taps that follow it (camera_device.c frame_metadata()).
- WebKit's GPU process draws with metal2vulkan: maps in WebGL 2 are black on NativeMetal (12-30).
- True Tone (12-30): iOS's colour matrix goes to the PCC of DSPP 0 and 1 (0x0ae01000 + 0x54000 and 0x56000, + 0x1700; board/backlight.c
  `colour_places[]`), taken with CTL 0's flush, which the page flips share: neither may write the other's request away. The light's colour is
  the sensor hub's own from some 25 lux on; below, where it always says 5300 K, front_light.h makes it of the counts. Under 6 lux it is not
  told, and iOS keeps the last one. `light_test=S`: a lamp and daylight by turns, for a test with the phone on its face.
- The lock screen's clock had cracks in its digits until 12-30: its distance field is a ten-bit picture (`l10r`) that MiniIOSurface.cpp called `BGRA`
  (`tenBitsStay()`; `surface_l10r=0`: as before).
- Open: a flicker the user sees at
  29 December and 29 January in Calendar, rough wallpaper animation.
- Not here yet on that day: modem, cameras, microphone, motion and light sensors, flashlight.

## Sound and the battery level (2026-12-28)

Heard for the first time on 2026-12-28, 20:41. The I2S port takes 24-bit samples only and sends zeroes for anything else without an error; the
mixer before it is told to give 24 (`play_up()`), which on Android the amplifier maker's module does.

`adsp=1 spk=1` (this phone's defaults) start the audio DSP and the path from iOS to the two speakers: `drivers/board/sm8850_dsp.c`
(`adsp_phone=3`), `drivers/board/sia9177.c`. What it needs from your own phone, never published:

- the DSP's firmware, `/vendor/firmware_mnt/image/adsp.*` and `adsp_dtb.*`, in the directory `FW_AUDIO` names when
  `darwin/userland/root26-darwin.sh` runs (it goes on the start-up disk);
- the speakers' graph, `drivers/board/own_adsp_graph.h`, made of `/odm/etc/acdbdata/acdb_cal.acdb`:
  `HAKIOS_TAGS="C0000004=2" tools/ios-hyper/audio/acdbopen.py TREE drivers/board/own_adsp_graph.h 0x4761`.

The amplifier maker's speaker protection (module 0x1700e900, `libsixth_rx_v3.so`) does not run yet: the level is held 18 dB under the loudest
(`spk_below=144`). Do not raise it before the protection runs. The battery's percentage is the phone's own gauge's, by way of the DSP.

## The vibration motor (2026-12-28)

`haptic=5` (the kernel's default here): board/haptic_pm8550b.c, the PM8550B's own haptics part (SPMI slave 7, 0xf000) given samples of
8 bits at 24 kHz, as Android gives them. The waveform is made in board/haptic_wave.h: the motor's pitch (170 Hz), as strong as iOS's own
waveform is at that moment, pushed until the motor should swing so far and then stopped actively. The voltages are OnePlus's: 7.7 V
for the start of a tap (20 ms at most), 1.26 V for a vibration that goes on. Against the clicks in OnePlus's own system on a model of the
motor, the strongest tap comes out about a third stronger than its strong key click and is over as soon (workbench/haptic_wave_test.c).
`haptic_tap_mv=` and `haptic_hold_mv=` lower them; `haptic=4 haptic_effect=3` plays four tests.

## The infrared transmitter (`ir=4`, the default here since 2026-12-30)

An LED on GPIO 13, fed by the regulator `ldob9` ("pm_humu_l9"). Android sends through the SPI engine SE11, whose FIFO interface the firmware has
switched off (it does DMA alone), so board/ir_blaster.c switches the pin itself: lit for about a quarter of each carrier cycle, with interrupts off
for that long, and on time by the clock (board/ir_pattern.h; workbench/ir_pattern_test.c). Of a fan's 3560 cycles some 20 to 50 are left out.

THE SUPPLY IS 2.96 V AND NOTHING ELSE. The device tree asks for 3.2 V, which Android's regulators refuse: the rail may have 2.96 to 3.16, Android
runs it at 2.96, on for each sending (some 0.25 s) and off again, and so does this. An earlier try elsewhere took the phone down as it came on.

A program writes `struct hakios_ir_send` (sys/board/ir.h) to `/dev/hakios-ir`: the carrier, and how long lit, dark, lit ... in microseconds.
Codes known to work (a stand fan listed as "Lianchuang" in Android's remote; 39130 Hz, 24 bits, highest first, three times, 23 ms apart; a one is
1901 lit and 637 dark, a nought 634 and 1877): on and speed 333a3a, mode 335858, timer 336262, swing 33c5c5.

The app IR Remote (components/remote) sends them; its codes are in ir_codes.h, checked by workbench/ir_codes_test.c. The small image carries it
and `installerd own` puts it on the Home Screen once.

## Bluetooth (2026-12-28)

`bt=2` (the kernel's default here): board/bt_uart.c, the WCN7850's Bluetooth half ("Hamilton" 2.0) on SE6 of QUP wrapper 2; BT_EN is a pin of
the SoC (GPIO 17), the supplies are the Wi-Fi half's and on already. The line goes to 3,200,000 baud with the vendor command 0xfc48 before
anything is sent (this chip's ROM answers it with status 1, at the new speed), as the phone's Android does. From your own phone, never
published, into `firmware/giuliac/fw/`:

- `hmtbtfw20.tlv` from `/vendor/bt_firmware/image`;
- `hmtnv20.nvm`, made of `hmtnv20.bin` there: `python3 -I tools/giuliac/bt-nvm.py hmtnv20.bin ADDRESS_FILE firmware/giuliac/fw/hmtnv20.nvm`.
  The address in it is the phone's with one bit turned over, so that a headset paired with Android and with iOS keeps both pairings.

## Frames stretched by the GPU (`gpu_scale=1`, the default here since 2026-12-29)

iOS draws at its own size and the panel has another. The processors stretched every frame; now the GPU's 2D engine does
(`gen7_gpu_scale()` in `adreno_gen7.c`, `HakiosGPUScale()` in `BoardGPU.cpp`), straight into the panel's next buffer. The stretch is queued
behind the frame's own drawing, and one wait does for both. The same page swipes on one kernel, one run each (0 measured three times, 116 each):

| | processors | GPU, waiting twice | GPU, one wait |
| --- | --- | --- | --- |
| frames a second while a page moves | 116 | 110 | 115 |
| frames late | 3 % | 4 % | 3 % |
| the kernel's own work in 10 s | 2.8 to 3.1 s | 0.8 to 0.9 s | 0.87 s |
| hottest | 72.8 C | 69.2 C | 70.9 C |

A frame of several layers, a surface around a program's own memory, or one the GPU has not drawn is still the processors'.

## Motion sensors (`frpc=1 ssc=3`, the default here since 2026-12-29)

The audio DSP's sensor hub, as on the Xiaomi: 20 sensors told of, among them icm456xx (accelerometer, gyroscope), mmc56x3x (compass) and
tcs3720 (proximity). Seen: "face up", 1 g, on a table; iOS opens the services; Safari turning to landscape and back when the kernel said so (`ssc_turn=45`, a test
with nobody at the phone). Not seen: a hand turning it, the compass's heading.

- The audio domain is FastRPC client 1 (`audiopd_sm8650.h`), so the sensors' file service is client 2, and its calls name domain 2.
- The hub reads its settings through us: `components/sensors/mkpack.py` packs the phone's own `/odm/etc/sensor`, `/vendor/etc/sensors`,
  `/mnt/vendor/persist/sensors` and `/sys/devices/soc0` (`SENSORS_PACK=` for the small image; the phone's calibration: never published).
- No ambient light sensor under the names the hub was asked for: OnePlus's has another.
- No HID service for the orientation: BackBoard is handed it directly, and CoreMotion in SpringBoard crashed on the service when it came after
  SpringBoard had begun (2 starts of 12). `orientation_service=1` makes it all the same.
