# Dual-SIM 5G SA + Voice/IMS

Tested on Xiaomi 17 Pro Max (`popsicle`, iOS 27.0 / `24A437`).

## 1. Dual-SIM 5G SA, Dynamic Data Switching & Dual-SIM Voice / SIM2 IMS

- **Per-SIM 5G SA policy** (`include/board/nas.h`, `drivers/board/nas.c`, `ios-hyper-build.sh`):
  - Added `hakios_nas_client_set_5g()` sending QMI NAS `0x0033` (`TLV 0x1c = CS+PS`, `TLV 0x2e = nr_disable_mode`) without overwriting NV `mode_pref`.
  - Enabled `modem_dsds=1 modem_dual_5g_sa=1` in boot cmdline.
- **Dynamic DDS switching** (`drivers/board/mpss.c`):
  - Added `kern.hakios.cellular_dds` / `cellular_dds_applied`, `QMI_DSD` (`0x2a`) client, dynamic `WDS_BIND_SUBSCRIPTION (0x00af)` for slot 1/2, and active-SIM MCC/MNC APN selection.
- **Dual-SIM Voice & SIM2 IMS** (`drivers/board/mpss.c`, `components/calls/inject_calls.m`, `components/sms/inject_sms.m`):
  - Added concurrent `voice2_probe` (`QMI_VOICE` sub 1, call IDs offset by `+64` on `/dev/hakios-voice`), `imsa2_probe` (`cellular2_ims_reg`), and `imss2_client` while dynamically sharing a single `IMS_MUX=2` PDN via `kern.hakios.cellular_voice_sim` (avoiding extra concurrent IPA muxes).
  - Updated `hakios_adsp_voice` activation to logical OR across both SIMs so idle status on one slot does not mute an active call on the other.
- **UI & Status Bar** (`components/cellular/cellular.m`, `components/statusbar/sb_cellular.c`):
  - Fixed UTF-8 Mojibake in Control Center operator names (`[NSString stringWithUTF8String:]`).
  - Added **"蜂窝数据卡"** & **"默认语音号码"** rows in `PSUICellularController`, Control Center long-press dual-SIM Data+Voice picker, and `DataSlot`/`VoiceSlot` persistence.
  - Updated `sb_cellular.c` to show `5G`/`LTE` icon on whichever SIM is the active DDS.

## 2. Board, Thermal, Face ID & Tooling Stability Fixes

- `drivers/board/{PeachStation.c,PeachWmi.c,camera_sm8850.c,pk.c,thermal.c}`
- `fs/ramfs/ramfs.c`, `tools/apfs/mkapfs.py`
- `components/faceid/{faceid.m,faceunlockd.m}`, `components/statusbar/inject_statusbar.c`
- `components/installer/seed-ipas.sh`, `darwin/userland/inj26.sh`
