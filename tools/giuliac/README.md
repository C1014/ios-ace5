# OnePlus Ace 5 (giuliac): its scripts

[The guide](../../Documentation/giuliac-guide.md) says what to do with them, in which order, and what to be careful of.

| | |
|---|---|
| `pull-phone.sh OUT` | your phone's own files, read only; not the modem's partitions |
| `place-files.sh OUT` | puts them where the build looks; calls the next one |
| `phone-tables.py OUT` | the cameras' register lists and the sound's graphs, as `drivers/board/own_*.h` (ignored by git) |
| `build-all.sh` | everything, in steps; the builds and links to the scripts below go into the folder this checkout lies in |
| `start-ios.sh NAME SECONDS` | iOS from the phone's storage, the kernel from the computer |
| `run-ios.sh NAME SECONDS` | iOS wholly from the phone's memory |
| `restart-direct.sh` | ends iOS cleanly, then into the bootloader |
| `make-recovery.sh`, `write-recovery.sh IMAGE` | the image that starts without a computer; into the phone, with a copy of what was there |

They find everything from the folder they are linked into: use the links `build-all.sh` makes there, not the files here.
