# config

Settings, serial console and Wi-Fi station for the bridge. The contracts
are in the headers:

- `include/cfg_settings.h`: settings in NVS (namespace `bridge_cfg`),
  cached in RAM, change listeners, text interface for the console.
- `include/cfg_values.h`: parsing and formatting of values (Bluetooth
  address, codec and transport names, on/off, ranges, names); no ESP-IDF
  dependency.
- `include/cfg_console.h`: the serial console, extension points for other
  components (commands, status fields), the OK/ERR answer convention.
- `include/cfg_wifi.h`: station bring-up, reconnect, power save, link state;
  in images built with `CONFIG_BRIDGE_SETUP_AP` (the default of the
  application and of the recovery image) also an access
  point next to the station, open or WPA2 (`wifi_start_ap`, `wifi_stop_ap`,
  `wifi_get_ap_info`).
- `include/cfg_wifi_pin.h`: the channel pin (setting `wifi_ch`, console
  `wifi_ch [0..13]`): with a channel set the station joins only access
  points of its network on that channel, the strongest of a scan of that
  channel; after a few scans without one it joins on any channel and logs
  it, so a wrong channel cannot keep a module off the network. `status`
  shows it as `wifi_ch=` next to `ch=`, with `(any)` while it gave way.
- `include/cfg_console_plan.h`: which consoles start (settings `serial`
  and `netcon`: `on`, `off` or `default`, read at start). A console that
  does not start is not created: no task, stack, line buffers or
  listening socket; the log output does not depend on either. Only an
  image with the network console can switch the serial console off (its
  default there: `CONFIG_CFG_SERIAL_CONSOLE_DEFAULT_ON`); images without
  the network console, and the recovery image, always start it, so a
  stored `serial off` never leaves a module without a console. The
  network console is on wherever it is built in. On a module reached over
  the network, `set serial off` gives the serial console's internal RAM to
  the stream. `netcon off` takes effect only while the serial console is
  on, and turning it back on then needs the serial console or a new image.
- `include/cfg_ap.h`: the set-up access point `<host name>-setup`, the same
  in the application and in recovery: when it starts, stops and returns
  (settings `ap` and `ap_key`), and its rule as a pure function that the
  host tests run over simulated time.
- `include/cfg_nvs_keys.h`: NVS namespace and key names of the settings,
  shared by the application and the recovery image (both build this
  component), including the key `ota_key` that the recovery image reads.

The application and the recovery image (`recovery/`) build the same
sources; the console prompt is the argument of `cfg_console_start()`.

## The settings table

Every key of the text interface (`get`, `set`) is one row of
`cfg_table.def`: its text name, its stored name (`cfg_nvs_keys.h`), its
type, default and bounds, the rule and words of its values, the listener
key a change reports and the answer to a refused value. `cfg_settings.c`
derives the defaults, the loading at start, the text of `get`, the parsing
of `set`, the key list, the scalar setters and the page's checks
(`cfg_web_key`, `cfg_canon_by_key`, `cfg_choice_by_key`) from the rows. The
typed getters read the RAM copy directly and never consult the table.

A row is one of:

- a number (`U32`), a word from a fixed set (`ENUM`) or a pair of words
  (`BOOL`): stored as u32, set through one generic setter;
- a string (`STR`): stored as a string, erased when empty;
- a secret (`SECRET`): the row reaches only whether one is stored, so the
  generic paths print `<set>` or `<none>` and never the value;
- custom (`CUSTOM`): settings whose stored form couples two keys or that are
  derived (`wifi_ssid`, `speaker_addr`, `bt_role`, `hostname`) keep their
  own load, text and set functions.

Flags: `READONLY` (derived, not settable, not listed), `WEB` (the page may
change it: `name`, `wifi_ch`, `codec`, `ldac_q`, `rate_max`; never on a
secret), `ERASE_OFF` (stored as 1 when on, erased when off: `ap`).

Adding a setting takes one row in `cfg_table.def`, one field in `cache_t`
(`cfg_table.h`), a stored name in `cfg_nvs_keys.h` and the typed getter
and setter pair in `cfg_settings.h` / `cfg_settings.c` (the setter calls
`set_scalar()` for a scalar row). Stored names are the on-flash format of
modules in use: the host test `config.stored_golden` pins every name and
encoding, and a change to it breaks the settings of existing modules.

## Known speakers

`cfg_known.h` keeps the speakers the bridge has had an established audio
link with, most recent first: address, name as last seen, the order of the
last connection (a counter, not wall time), the codec last used and whether
a speaker-control driver matched. A device seen by a search does not enter
it. The bound is the stack's bonded-device limit (`CONFIG_BT_SMP_MAX_BONDS`,
15); a new speaker in a full list pushes out the least recently connected
one. The list is one blob under `spk_known`, written only when an entry is
added or the order changes; codec, control flag and a new name of the most
recent entry ride along with the next such write. The single-target
settings `speaker_addr` and `speaker_name` are separate and unchanged; on
the first start with nothing stored, the current target becomes the first
entry if the stack holds a bond for it. The layout is described in the
header and pinned by `config.stored_golden`; there is no removal yet, and
one would be a new function on the same layout. A factory reset erases the
list with every other setting.

The application keeps the list in external RAM (`main/app/app_known.c`) and
stores it from its own task; the scratch of a read or write is taken from
internal RAM only for that call.

C symbols use the `cfg_` prefix (settings, console) and `wifi_` (station);
the plain `config_` prefix is avoided because the Bluetooth controller
library exports many `config_*` symbols.

## The set-up access point

A module with no Wi-Fi credentials stored (a new one written with
`tools/factory_image.py`, or one after `factory-reset confirm`) opens the
set-up access point `<host name>-setup`; the host name is the player name,
`aptx-bridge-xxxx` from the station MAC by default. Recovery opens the same
access point with the same key, so one device never shows two networks.

- **Key.** The setting `ap_key`: empty (the state of a new module) leaves
  the access point open; 8..63 printable characters make it WPA2. Set on
  the page, or on a console with `set ap_key <key>` (`set ap_key ""` opens it),
  applied at once; it is never printed, only `ap_key=<set>` or `<none>`.
- **When it is up** (setting `ap auto`, the default):
  - while no Wi-Fi credentials are stored;
  - when the stored network has given no address for 60 s (wrong
    password, router moved); the station keeps retrying every 2 min while
    no client is on the access point;
  - `set ap on` keeps it up at all times, also next to a playing stream.
- **When it goes:** once the station has an address and no client is on
  the access point, or 2 min after the station got its address with a
  client still on it. The client that just entered the credentials thus
  sees the station's new address in the console's `status` before the
  access point closes, and nobody keeps it up for long. It also goes as
  soon as a stream plays, since the access point shares the radio with the
  stream and Bluetooth.
- **Cost:** nothing while it is down. While it is up, the soft-AP interface,
  its DHCP server and the beacons take internal RAM and air time.

How a module is set up from the page on the access point is in
`components/web_ui/README.md`.

Development images with the overlay `netcon` can be set up over the
network console on the access point instead:

```sh
# join "<host name>-setup" (open on a new module), then:
nc 192.168.4.1 2323
wifi "<network>" "<password>"     # the station joins; status shows its address
speaker <name or aa:bb:cc:dd:ee:ff>   # the speaker to play to
set ap_key "<8..63 characters>"   # optional: protect the access point
ota key "<8..63 characters>"      # the key for updates (port 3232, recovery page)
quit
```

Then reach the bridge on its new address in the network.

An image built without the set-up access point (`CONFIG_BRIDGE_SETUP_AP`
off) restarts into recovery when no credentials are stored; recovery opens
the same access point and serves its page at `http://192.168.4.1/` with a
Wi-Fi form (no access key is asked there as long as none is stored, or
while the access point has a key). After the network is entered, the
page's "start the application" button starts the bridge, which then joins
it.

## Start-up order

```c
nvs_flash_init();                 /* main; erase and retry on NO_FREE_PAGES / NEW_VERSION_FOUND */
esp_event_loop_create_default();  /* main */
cfg_init();                       /* load settings */
/* other components: cfg_on_change(), cfg_console_register(), cfg_status_register(),
   wifi_register_state_cb() may be called from here on */
wifi_start_sta();                 /* esp_netif_init, STA netif, esp_wifi_init/start */
cfg_ap_start();                   /* the set-up access point check (images with soft-AP support) */
cfg_console_start("bridge>");     /* REPL on the stdio console (UART0) */
```

Bluetooth may be brought up before or after `wifi_start_sta()`.

## Console example

```
bridge> wifi "My Network" "pass phrase 123"
OK wifi_ssid="My Network" wifi_password=<set> (connecting)
bridge> speaker My Speaker
OK speaker_addr=<none> speaker_name="My Speaker"
bridge> get delay
OK delay=200
bridge> set ring 5
ERR ring must be an integer 50..2000 (ms)
bridge> set ap_key "set-up pass 1"
OK ap_key=<set>
```

## Host tests

`test/host/config` builds `cfg_values.c` and `cfg_settings.c` with an
in-memory replacement for `cfg_port_esp.c`, and `cfg_ap_rule.c` alone
(`config.ap_*`: when the access point starts, stops and returns).
`config.known_*` covers the list of known speakers: adding, the order,
eviction, the first-start migration of the target, and the stored form with
its load and store.
