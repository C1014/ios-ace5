# Taking this port over

The person who made this port, on one OnePlus Ace 5, is leaving it to others (2026-12-31). No further work from them is planned. Take it, change it, keep a
copy of your own: the licences in [NOTICE.md](../NOTICE.md) and `LICENSES/` say how. This page is for whoever goes on: where things stand, what is unproved,
and what to do next.

Using it is in [the guide](giuliac-guide.md), warnings included; how each part works is in
[the board's notes](../arch/arm64/boot/dts/giuliac/README.md).

## Where it stands

iOS 27.0 (24A437) starts from the phone's Recovery and is used as a phone: calls, texts, data, Wi-Fi, Bluetooth, sound, three cameras, video, sensors. It
has only ever run on **one phone** (PKG110). Whether it does on a second one, nobody knows: that is the most useful thing you can find out.

## Built, but hardly tried

These are in the source. They pass the tests on the computer; on the phone they have been seen this much:

| What | Seen on the phone | Not seen |
|---|---|---|
| Video on the chip's own decoder (`vidc=4`) | every test picture the same as FFmpeg's, 20 rounds of rest and wake | long use with many apps; how warm it gets |
| 12 megapixel photos | a few of real rooms, most of them dim | a picture in good light since the photographs were made sharper |
| 50 megapixel frames | the sensor's colour bars, whole, 6 of 6; one photograph made of such a frame | a real scene. The Camera does not ask for them, and the file saved is 12 megapixels either way |
| The Camera opening at 1x from the lock screen | two openings | more |
| The flashlight's levels | iOS fades it up and down | each step of the slider by eye |
| The screen staying as it is while the flashlight is on | **it still turns up** (tried 2027-01-01) | the real reason. It is not the light sensor: it saw 2.6 lux at most, and iOS raised the level from 579 to 774. Not looked into: a request for HDR headroom as the flashlight opens in the Dynamic Island (`bl_trace=1`) |

## What is missing, the nearest first

1. **The flash for photographs.** The Camera's choice is taken and not acted on (`FlashMode` in `components/camera/src/camera_device.c`: "set (not used)").
   The light itself works (`drivers/board/torch.c`).
2. **The flashlight goes off after 30 seconds**: a limit from its first day (`torch_max_s`, 120 at most). Before it is raised: does the light get hot?
3. **Image stabilisation.** The main camera's stabiliser, at 0x0e on the camera's wires, is not driven; photographs in dim rooms (1/30 s and longer) are soft for
   it. The phone's own `com.qti.sensormodule.sunny_imx906.bin` has a part for it ("OISDriver"), not decoded yet, and hints that the sensor hub feeds it. Android's
   kernel source has drivers for the chips it may be (BU24721, DW9786, SEM1217S, LC898x); which one it is has not been found out. Do not write to its flash.
4. **50 megapixel files.** iOS takes this phone for an iPhone 11, whose camera description has no such format; one would have to be written.
5. **Wi-Fi goes silent now and then** after it has joined again late: joined, but nothing arrives for minutes. Cause not found.
6. **YouTube's HDR choice.** The chip decodes ten bits a colour, and the display can show them (`fb_ten=1`); telling the apps so is not done.
7. **Deeper sleep.** The doze saves some 40 %, but the processor cores only idle; none is powered down with the screen dark.
8. **Heat.** Much better than it was, still warmer than Android.
9. **GPS** is built in and has not been tried.

An Apple Account, protected video and Face ID need an iPhone's own security chip. That is not something to be fixed here.

## Before you touch the hardware

What cost the most time, or could have cost the phone:

- **Never write to the modem's partitions**; the guide names them. They hold the IMEI.
- **Only Android's own voltages and currents.** The device tree has them. The flashlight, the infrared transmitter and the speakers are kept under
  Android's limits on purpose.
- A block touched **without its power or clock** stops the whole phone: black screen, `05c6:900e` on the computer's USB. Power and Volume Up, held, bring it back.
- **The live log is one to three seconds behind** when that happens. Its last line is not the last thing that was done.
- Touch, Wi-Fi, cameras, sound and the video chip **share one memory bank** (bank 70). An address given to two of them breaks something far away.
- The 50 megapixel mode works only with the sensor's own line length and link speed. With others it leaves out pieces, and every checksum is right.
- The first start image has to stay **under about 39 MB**, and the Recovery image has 1 MB left.
- Many restarts make the phone hot. Let it lie still, and do not measure with the first three minutes after a start.

## How to work on it

- `./install.sh` gets and builds everything; `ONLY=NAME tools/giuliac/build-all.sh` builds one part again.
- `start-ios.sh NAME SECONDS "ARGUMENTS"` starts a build from the computer, in memory only. Write the Recovery only when that works.
- `JOBS=8 workbench/run.sh` runs the tests on the computer, in about four minutes on 16 cores. `workbench/outdated.txt` names the ones left out, and why.
- Test programs for the phone: `darwin/userland/rc.jobs.*` (`full` and `photo` for the camera, `torch`, `video`), built in with `RC_JOBS=`.
- Every boot argument: [boot-args.md](boot-args.md). A driver can be switched off with one, which is the quickest way to find a culprit.

**What must not be shared**: images you build, `firmware/`, `phone-files`, `own_*.h`, backups and unread logs. They hold Apple's, OnePlus's and Qualcomm's files, and
your phone's identity.
