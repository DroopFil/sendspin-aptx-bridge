Firmware for an ESP32 with PSRAM (WROVER class). Boards without PSRAM are
not supported. Three variants, each a complete set of files:

- no suffix: chip revision 3 or later
- `-rev1`: chip revision 1
- `-lilygo`: the LilyGO T-A7670 board (keeps its 4G modem switched off)

**New module:** write `aptx-bridge-@VERSION@-full.bin` (or its `-rev1` or
`-lilygo` counterpart) at offset `0x0` (esptool or a web flasher):

    esptool --chip esp32 write-flash 0x0 aptx-bridge-@VERSION@-full.bin

It holds the application, the recovery image and a blank settings area:
Wi-Fi credentials, the speaker bond and the Music Assistant pairing are
erased. The module then opens its set-up access point
(`aptx-bridge-xxxx-setup`, page at `http://192.168.4.1/`).

**Update:** upload `aptx-bridge-@VERSION@-app.bin` of the module's variant
on its page or with `tools/ota.sh upload`; over serial, write it alone at
`0x10000`. Settings and pairings are kept:

    esptool --chip esp32 write-flash 0x10000 aptx-bridge-@VERSION@-app.bin

`-recovery.bin` is the recovery image alone (`tools/ota.sh recovery`).
The `.elf` files hold the symbols for decoding a crash backtrace.
`SHA256SUMS` lists the checksums.
