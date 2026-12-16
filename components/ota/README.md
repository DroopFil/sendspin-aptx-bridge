# ota

Update support of the application (`components/ota`) and the recovery
image (`recovery/`) it works with. The pure logic (image checks, the
confirmation and restart rules, the access key, the update port's parser
and gate, the streaming update) is in `core/` and tested on the host
(`test/host/ota`). The release files, `tools/ota.sh` and the flashing
script are described in `tools/README.md`.

## Flash layout

`partitions.csv` is the update layout ("layout B"): `nvs` and `phy_init`,
the application slot `app` (subtype `ota_0`) at `0x10000` with 3 MB, the
recovery slot `rcv` (subtype `ota_1`) at `0x310000` with 896 KB, and
`otadata` at `0x3F0000`. The application slot is the region of the
`factory` partition of the single-application layout, so an application
image written at `0x10000` is valid in both. `sdkconfig.defaults` enables
application rollback with confirmation by the application
(`CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_BY_APP`).

## How an update runs

Both directions use ESP-IDF's update calls (`esp_ota_begin`, `_write`,
`_end`, `esp_ota_set_boot_partition`) and the bootloader's rollback; there
is no factory partition and no own selection logic:

- **Application to recovery.** `ota recovery` on the console, or
  `POST :3232/api/recovery` with the access key, selects the recovery slot
  and restarts.
- **Application update.** Recovery receives the image on its page or by
  `tools/ota.sh upload`. It checks the head (project, chip revision range
  equal to its own, update support) before it erases anything, writes as
  the data arrives, then lets `esp_ota_end` check the whole image and
  compares the file's SHA-256 before it selects the application slot and
  restarts. The application starts on probation (`NEW`, then
  `PENDING_VERIFY`) and confirms itself by its health signals; if it does
  not, the next start is a rollback to recovery.
- **Recovery update.** `tools/ota.sh recovery` sends the image to the
  running application's update port; the application writes the recovery
  slot the same way, without selecting it, and keeps running.
- **Recovery.** Confirms itself first at every start, so its own entry is
  always the rollback target. It serves when the application asked for it,
  when the application did not confirm itself (and then tries that
  application once more after ten minutes without a client, at most three
  times between two power-ons), and when the application slot holds no
  valid image. Recovery that was asked for starts a valid application
  again after five minutes without a client (a page view, a status poll
  or an API request each count; an upload in progress holds it), so a
  request whose upload never comes cannot leave the device out of service;
  such a return does not count as a failed start. `POST /api/boot-app`, the page's button or `ota boot-app`
  starts the installed application again (on probation). Its boot line
  reads `recovery: app <valid|invalid> state <otadata state> -> serve (<reason>)`.

Serving means:

- **Network.** Station with the Wi-Fi credentials of the bridge settings,
  and the set-up access point `<host name>-setup` on the same rule, name
  and key as the application's (see "First set-up without a serial
  port"; `http://192.168.4.1/`).
- **Access key.** The write requests need the setting `ota_key` (set on the
  application's page or with `ota key <key>` on its console) in the header
  `X-OTA-Key`. Neither console prints the key, only whether one is set: a
  forgotten key is replaced from the application, not read back.
  On the access point it is not asked while the access point has a key of
  its own (`ap_key`), nor while no access key is stored (a new module:
  nothing to protect yet). Recovery does not make up a key.
- **Page and status.** `GET /` shows why recovery runs, the recovery and
  application versions, the network mode and address and the last update
  result, with the upload form; `GET /api/status` gives the same as JSON
  together with the update phase and the free and lowest internal heap:

  ```sh
  curl http://192.168.4.1/api/status
  {"recovery":"...","app":"...","app_valid":true,"reason":"app_aborted","mode":"access-point",
   "ip":"","ap_ip":"192.168.4.1","ap_clients":1,"last":"","phase":"idle","done":0,"total":0,
   "heap":...,"heap_min":...,"uptime":...}
  ```

  `reason` is one of `no_app`, `app_aborted`, `requested`; `mode` one of
  `station`, `access-point`, `both`, `none`. The server has one task:
  while an upload is received, other requests wait, so the status shows
  the phase only before and after an upload.
- **Writes.** `POST /api/update` (raw image, `Content-Length`, optional
  `X-SHA256`), `POST /api/boot-app`, `POST /api/wifi` need the access key
  as above; after a wrong key every key is
  refused with 429 for a window of 1 s, doubling with each wrong key up to
  32 s. The server itself never waits, so the page and the status stay
  reachable.
- **Console.** The bridge's console with the prompt `recovery>`: `status`
  (with `recovery=... reason=... app=...` and the `wifi=` fields, `ap=on`
  while the access point runs), `wifi`, `get`/`set`, `reboot`, and
  `ota status|key|boot-app`. Settings changed here are the bridge's settings.
- NVS is never erased by recovery. If it cannot be used, recovery runs
  with defaults: no stored network, so the access point.

The recovery image is configured for size (`recovery/sdkconfig.defaults.project`):
`-Os`, silent assertions, warning log level for ESP-IDF (its own lines stay
at info), no error-name table, and only the Wi-Fi and mbedTLS features a
WPA2/WPA3 station with a WPA2 access point needs. WPA3-SAE and IPv6 stay on
by default; the overlays `recovery-no-wpa3` and `recovery-no-ipv6` remove
them for a smaller image:

```sh
(cd recovery && idf.py -B build-wrover build)                                                   # default
(cd recovery && idf.py -B build-small-wrover -DOVERLAY=recovery-no-ipv6,recovery-no-wpa3 build)  # smallest
```
