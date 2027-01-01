# What changed

On the OnePlus Ace 5, newest first. What was there before this phone:
[the original project's history](Documentation/changelog-ios-hyper.md).

## 2027-01-01

- `./patcher.sh`: the short way. It asks for Apple's iOS file and patches it for the phone with ready-made graphics and video parts: no Rust, less to build
- A zip for the phone's root app puts iOS's start image back into Recovery after an Android update (`out/ios-recovery-flashable.zip`; for one's own phone only)

## 2026-12-31

- One command does it all: `./install.sh` checks the computer, gets the tools and Apple's file, builds, and puts iOS on the phone,
  asking before each thing it writes
- The screen turns off by itself again. An option from the first days, when nothing could wake it, had kept it on for good, however it
  was woken, and the phone warm with it
- Less heat in use: the interface's work runs on the processor's economical cores, at a moderate speed for short bursts, and the one hot core only
  for programs that need it. The same swipes on the Home Screen take about half of the processor's power, as smooth as before
- The screen goes dark at the ear during a call, and stays lit on the loudspeaker. iOS had never been told that a call is on the earpiece
- The panel is sent no more pictures while the screen is dark (`dark_scan=1`: as before)
- A doze: with the screen dark and nothing playing, the phone does some 40 % less. The drivers look for news 25 times a second, all at once, not
  hundreds of times each, and the processors stay slower. It ends at the first touch, button or sound (`doze=0`: off)
- With the screen on, the sensors cost less of the processor
- Sound no longer goes away until the next start of the phone: a command the speaker amplifiers do not answer is repeated, and a start of theirs that fails is tried again
- YouTube Music's video mode plays: frames a player asks to have decoded but not shown come back marked so, and a picture's colours are found when they are asked for all at once
- Modified apps without rights of their own (Messenger) start and find their login: each gets an identifier, a keychain group, and the groups of its own maker it names; what is installed is put right at the next start
- Signing in to an app through a web page works again
- An app being updated is kept until the new one is in place, and an install is finished only once it is in the storage: no more icons with nothing behind them
- Settings > General > Legal & Regulatory opens its page on radio waves (the system part has to be written again: `update-system.py`)
- An app that ends itself, or cannot be started, says why in the log
- Battery statistics' service (PerfPowerServices) is let run: it was refused, and tried again every 20 seconds
- To try, off by default: ten bits a colour on the display (`fb_ten=1`), the first step to HDR
- Videos (H.264 and HEVC, up to 4K and ten bits) are decoded by the phone's own video chip, no longer by the processor, which has about half the work
  with them (`vidc=0`: as before)
- The flashlight works, from the lock screen and Control Center (add its button there), at the brightness chosen there; it goes off by itself after 30 seconds
- Photographs of the main camera are made of 12 megapixels of the sensor's own, not of the preview's 3 made larger; sharper, and exposed for a shorter time where
  the light allows it. In the dark, and with the 0.5x and front cameras, as before
- The Camera opened by the lock screen's button stays at 1x
- The light sensor is not listened to while the flashlight is on. This does not keep the screen from turning up with it, as was hoped: open
- A scan for networks while the Wi-Fi chip restarts no longer stops the kernel
- The port is left to others: [where it stands, and what is next](Documentation/giuliac-handover.md)

## 2026-12-30

- The lock screen's clock is clear glass: no more lines and cracks in its digits
- iOS 27's own wallpapers have smooth edges (four samples a pixel)
- The main camera focuses in about half a second (was 4 to 5), on screens and plain things too, and every tap counts: only the first one after the camera was opened did
- Windy and other pages with WebGL 2 maps draw again (the browser's graphics on metal2vulkan)
- Modified apps (Telegram, YouTube Music with add-ons) are signed as they are installed and start: `external/procursus/build.sh` is needed in the build
- Large apps need far less of the processor: iOS's table of class names was hashed so badly here that each look-up read a thousand names (`darwin/tools/objchash.py`; the system part has to be written again: `update-system.py`)
- IR Remote, an app for the infrared transmitter: a stand fan, and LG, Samsung and Sony TVs; put on the Home Screen once, and gone for good when deleted
- The infrared transmitter works: `/dev/hakios-ir` takes a remote's codes; its supply is on only while one is sent, at the voltage Android uses
- Less heat in use: the window server needs a fifth less of the processor (NativeMetal cleaned the caches of memory the kernel cleans at each submission anyway, and looked up its callers' names several times a frame)
- Facebook no longer ends when it asks for Metal Performance Shaders' neural network kernels: a system image for the storage has every shader library (`FOR_STORAGE=1`; the system part has to be written again: `update-system.py`)
- Facebook Plus: its add-on's 10000 exceptions a second are answered without one: about half the processor time while scrolling, and steadier frames
- Weather and the App Store no longer end while they ask for a signature (an object freed too early)
- True Tone and Night Shift work: the display's own colour stage, and the colour of the light from the sensor under the screen
- iOS uses less processor time: Apple's checks for its own developers are left out of the kernel
- Graphics driver (NativeMetal) brought up to 2ff51c4
- An app that ends at its start says every place it looked for a missing file (in the log)
- Building the system image no longer empties the build folder when WORK= is set

## 2026-12-29

- The graphics chip draws everything (Adreno 750), apps and games included
- Calls, texts and mobile data
- Speakers, microphones, vibration, battery level, Bluetooth, Wi-Fi and the sensors
- Three cameras in Apple's Camera app: 1x with autofocus, 0.5x and the front
- Screen recording and video playback
- iOS starts from the phone's Recovery, without a computer

## 2026-12-28

- iOS 27.0 comes up to its Home Screen, with touch
