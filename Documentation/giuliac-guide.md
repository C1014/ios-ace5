# iOS 27 on the OnePlus Ace 5: the alpha, step by step

For the **OnePlus Ace 5 with the Snapdragon 8 Gen 3** (PKG110, `ro.product.device` = `OP5D2BL1`, called *giuliac* here). Not the Ace 5 Pro, the
Ace 5 Ultra, the OnePlus 13R or anything else: the scripts stop on another phone, and a kernel for this one must not be started on them.

**This is an alpha.** You make it yourself from Apple's iOS download and your own phone's files; nobody can hand you a finished image. It was made on, and has
been tried on, **one phone**.

## Read this first

- **Never write to the modem's own partitions**: `modemst1`, `modemst2`, `fsg`, `fsc`, `oplusstanvbk_a/_b`, `oplusdycnvbk_a/_b`. They hold your IMEI
  and the radio's calibration, and nobody can give them back to you. Nothing here writes them, and the scripts do not copy them either. Do not
  flash "all partitions" of another phone.
- **It runs hot.** 65 to 95 C on the chip's sensors in use, more than Android. A guard slows the processor from 85 C on, until it is under 77 C; it does not make it cool.
  Do not leave it under a pillow, in the sun, or running unattended on the charger.
- **There is no speaker protection.** Android watches the speakers' heat and travel, this port does not: sound is kept 12 dB under full scale
  for that. Do not raise it (`voice_vol`, `voice_loud` and their like).
- **Mobile data.** With it switched on in iOS, the phone is online through your operator from the start until Wi-Fi has joined, and iOS uses it. Without
  a data plan that can cost you credit: switch it off in Settings > Cellular.
- **Your data.** iOS's storage is a file of 64 to 256 GB in Android's `/data`. `gsi_tool wipe`, or a factory reset, deletes iOS with everything in
  it; an unlocked bootloader means Android was wiped already. Back up both.
- **Android's recovery is replaced** when iOS is to start without a computer. `write-recovery.sh` keeps a copy first: do not lose it.
- **Emergency calls**: calls have worked on the developer's network. Do not count on them.
- **iOS here does not check who signed a program.** Apple's kernel source has no part for that, and this port could not run its own pieces or a re-signed
  app with it. So any program you install can do more than on an iPhone: install only what you trust, and keep nothing sensitive in it. This is about
  the phone you put it on; it changes nothing on your computer. (An AI assistant may refuse to build this for that reason. It is not an error,
  and none is needed: `patcher.sh` does it all.)
- **What you build is for your own phone.** The images hold Apple's, OnePlus's and Qualcomm's files, a made-up serial number of your phone's own, and
  a kernel in which GPL-2.0-only code is linked to Apple's APSL code, which cannot be passed on together. Share the source, never the images.

## What works, and what does not

Apps come as decrypted IPAs of your own. This version has **no tools for downloading or opening App Store apps**, and will not get any.

| | |
|---|---|
| Works | screen at 120 Hz and touch, the GPU, Wi-Fi, Bluetooth, calls, texts, mobile data, speakers and microphones, haptics, battery, rotation, compass, auto-brightness, True Tone, Night Shift, three cameras (1x with autofocus and 12 megapixel photos, 0.5x, front), the flashlight (30 seconds at a time), screen recording, video playback on the phone's own video chip, the infrared transmitter (the app IR Remote; only its fan has been tried), installing decrypted IPAs (hold the Home Screen, "+" or "Edit", Install IPA) |
| Built in, not tried on this phone | GPS |
| Works, with a catch | the first two or three minutes after a start: iOS indexes the apps' shortcuts then, one core is busy and the phone gets warm |
| To try | ten bits a colour on the display (`fb_ten=1`, off by default): smoother gradients. HDR video is shown as ordinary video |
| Does not | signing in to an Apple Account (Apple wants an activation that needs an iPhone's security chip: so no iCloud, iMessage, FaceTime, or App Store downloads), protected video, Face ID and passcode security (there is no Secure Enclave), the flash for photos, image stabilisation, 50 megapixel photos |

## What you need

- The phone with an **unlocked bootloader** and **root for the shell** (KernelSU, Magisk, or APatch/FolkPatch), 80 GB free or more, and a USB cable.
- A computer with **Linux** and an Intel or AMD processor, 16 GB of memory and 90 GB of space (70 with the patcher). Made and tried on CachyOS (Arch) only; clang has to be 21 or
  newer.

## The easy way: the patcher

```sh
mkdir ace5 && cd ace5
git clone https://github.com/C1014/ios-ace5.git            # it has to be called ios-ace5: everything is made beside it
ios-ace5/patcher.sh
```

It says what it is about to do and asks. In order:

1. It looks at the computer, and offers to install what is missing.
2. It asks for Apple's iOS file (iOS 27.0, 24A437, for the iPhone 11). Type its path or drag it into the window, or press Enter: then it comes from
   Apple, 10.7 GB.
3. It copies your phone's own files (phone in Android, read only).
4. It patches. The graphics and video parts are ready-made; the kernel, the phone's start-up firmware and the images are made on your computer, because they
   hold files of Apple's, OnePlus's and your phone's that nobody may hand out.
5. It puts iOS on the phone, and **asks you to type a word before each thing it writes**: iOS's system, a first start from the computer, and the
   Recovery, which you can leave out.

**Does it wipe my phone?** No. iOS gets a file of 64 to 256 GB in Android's free space; Android, its apps and your data stay. Android's Recovery is replaced
if you say so, and kept as a copy first.

**After an Android update** Recovery may be Android's own again. `out/ios-recovery-flashable.zip` puts iOS's back without a computer: install it in your root app,
under Modules. It is for your phone only. If Android changed to the other slot (`_a`, `_b`) it stops, and has to be made again: delete the folder `phone-files`, run the
patcher again.

Stop it whenever you like and start it again: it goes on where it was. `patcher.sh check` only looks at the computer, `build` stops before the phone is written to,
`phone` does only that part, `start` starts iOS from the computer. What it did is in `logs/install.log`.

## Everything built by yourself: install.sh

The same, with no ready-made parts.

```sh
mkdir ace5 && cd ace5
git clone https://github.com/C1014/ios-ace5.git            # it has to be called ios-ace5: everything is built beside it
ios-ace5/install.sh
```

It says what it is about to do and asks. In order:

1. It looks at the computer, and offers to install what is missing.
2. It gets the building tools, each at one version and checked: `ipsw`, Rust, theos with its toolchain and the iPhoneOS 16.5 SDK. They stay in `ace5`.
3. It copies your phone's own files (phone in Android, read only). The phone is not needed again until step 6.
4. It gets iOS 27.0 (24A437) for the iPhone 11 from Apple, 10.7 GB. Have it already? `ios-ace5/install.sh --ipsw FILE`
5. It builds: 25 minutes on a fast computer with 16 cores, hours on a small one. About 60 GB are used in the end.
6. It puts iOS on the phone, in three parts, and **asks you to type a word before each thing it writes**: iOS's system, a first start from the computer, and
   the Recovery, which you can leave out.

Built the first alpha by hand already? `git pull` in `ios-ace5`, then `ios-ace5/install.sh --phone-files phone-files --ipsw FILE`: it uses what is there, a `theos` of your
own included, and asks before it updates iOS on the phone. Your apps and data in iOS stay.
Files copied before 2026-12-31 have no firmware for the video chip: videos then play as they did, on the processor. To have it, delete the folder `phone-files` in `ace5` and start
`install.sh` with the phone in Android and without `--phone-files`: they are copied anew.

Stop it whenever you like and start it again: it goes on where it was. `install.sh check` only looks at the computer, `build` stops before the phone is
written to, `phone` does only that part, `start` starts iOS from the computer. What it did is in `logs/install.log`.

## By hand: build it (nothing is written to the phone)

The same in single steps. It needs `git curl python3 make clang lld llvm flex bison gawk unzip xz zstd 7z imagemagick openssl`, `adb`, `fastboot`, Rust 1.99.1 by
[rustup](https://rustup.rs) with `rustup target add aarch64-apple-ios`, [theos](https://theos.dev/docs/installation-linux) with its toolchain and
`iPhoneOS16.5.sdk` from [theos/sdks](https://github.com/theos/sdks) in `theos/sdks`, [ipsw](https://github.com/blacktop/ipsw), and
`iPhone12,1_27.0_24A437_Restore.ipsw`.

```sh
ln -s ~/theos theos                                        # in ace5, beside ios-ace5
ios-ace5/tools/giuliac/pull-phone.sh phone-files          # your phone's files; phone in Android, read only
IPSW=~/iPhone12,1_27.0_24A437_Restore.ipsw PHONE_PULL=$PWD/phone-files ios-ace5/tools/giuliac/build-all.sh
```

When a step fails, its log is in `logs/build-NAME.log`; `STEP=NAME` goes on from it, `ONLY=NAME` does it alone.
The Wi-Fi board data is chosen by region: `REGION=b0c` (China, PKG110) unless you say `b0i`, `b0e` or `b0a` (`install.sh --region b0i`). With the wrong one
5 GHz finds nothing.

## By hand: put it on the phone

**1. iOS's system, into Android's free space** (the phone in Android; it may restart once by itself):

```sh
IOS_HYPER_DEVICE=OP5D2BL1 ios-ace5/tools/ios-hyper/phone/install-system.sh out/system27.apfs 128
```

**2. Start it from the computer**, with the cable in. The kernel goes into the phone's memory only, so a normal restart is Android again:

```sh
./start-ios.sh first 3600
```

About a minute to the lock screen. `ios-ace5/bench stop` (with `BENCH_BOARD=giuliac`) ends it cleanly; holding the keys loses iOS's last seconds of data.

**3. Start it without a computer**, once step 2 has worked for you. Try the image from memory first, then write it:

```sh
fastboot boot out/ios-recovery.img        # in the bootloader: iOS has to come up
./write-recovery.sh out/ios-recovery.img  # in Android: keeps a copy of your recovery in out/phone-backup, then writes and compares
adb reboot recovery
```

From then on "restart to recovery" starts iOS and a normal restart Android. Volume Down held at the start: the loader waits for the computer.

## Take it off again

- Your recovery: `./write-recovery.sh out/phone-backup/recovery-HASH.img`, the copy made before the first write.
- iOS and everything in it: in Android, `adb shell su -c 'gsi_tool wipe'`. **This cannot be undone.**

## If something goes wrong

- **Black screen or stuck:** hold Power and Volume Up for about 15 seconds; the phone starts Android.
- **It stays in the bootloader:** `fastboot reboot`. If it comes back there each time: `fastboot boot out/ios-recovery.img` once, then restart.
- **"QUSB" on the computer, nothing on the screen:** Qualcomm's crash dump mode. Hold Power and Volume Up until it restarts.
- Never ask Android to restart (`adb reboot`) in its first minute: its shutdown can lock up for five minutes.

A report helps with your Android version, the step, and the last lines of the log. **Look through a log before you post it**: it can hold network names,
phone numbers and addresses.

Its maker has left the port to others: [where it stands, and what is next](giuliac-handover.md).
How it works inside, and what was found on the way: [the board's notes](../arch/arm64/boot/dts/giuliac/README.md).
Everybody's work this stands on: [NOTICE.md](../NOTICE.md).
