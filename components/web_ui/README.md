# web_ui

The status and configuration page of the application, served on the port
of the Sendspin server. The JSON document and the parsing of a setting
change are in `core/` and tested on the host (`test/host/web_ui`); the
page itself is `web_page.html`.

## The page and its interface

With `CONFIG_BRIDGE_WEB_UI` (on by default; `components/web_ui`) the
application answers page requests on the port of the Sendspin server
(8928, the audio WebSocket's server; no second server, no task of its own):

- `GET /` a page for a phone or a PC that shows the figures below every
  2 s and lets you choose the codec preference, the LDAC quality and the
  highest sampling rate (the same values as the console's `codec`, `ldac`
  and `set rate_max`).
- `GET /api/state` the figures as JSON: name, firmware version, uptime,
  Wi-Fi signal and channel, speaker state and name, stream state, the codec
  in use with rate, bits and LDAC level, underruns and the silence they
  inserted, sender drops (`qfull`), late packets, resyncs, free processor
  time per core since the previous request, free and lowest internal heap,
  and the stored preferences with the values each accepts. No secrets.
- `POST /api/settings` with `Content-Type: application/json` and one
  member, `{"codec":"ldac"}`, `{"ldac_q":"hq"}`, `{"rate_max":"96000"}`,
  `{"wifi_ch":"6"}` (0 = any channel) or `{"name":"Kitchen"}`: the
  settings whose row carries the `WEB` flag (see the settings table in
  `components/config/README.md`), checked and spelled by the same row;
  answers
  `{"ok":true|false,"msg":"..."}`. The change goes through the console's
  set function (same checks, same reconnect of the speaker for a codec
  change; a value equal to the stored one changes nothing). Other bodies
  and content types are refused, so a form on another site cannot post
  one.

  ```sh
  curl -u :<key> http://<device>:8928/api/state
  curl -u :<key> -X POST -H 'Content-Type: application/json' -d '{"codec":"aptxhd"}' http://<device>:8928/api/settings
  ```

The page's **Configuration** part, for the first set-up and for moving the
bridge to another network:

- `GET /api/config`: the stored network's name (never its password), the
  link (address, channel, signal level, last disconnect reason), the
  channel pin `wifi_ch`, the outcome of the last network trial, whether an
  access key and an access point key are set (never the keys), the access
  point's name and state, the player name and host name, and whether this
  request came through the access point.
- `POST /api/wifi` with `{"ssid":"..","password":".."}` moves the bridge to
  another network as a trial, not a blind write: the station tries the new
  network with the credentials held in RAM only, and stores them only once
  that network gives an address within 30 s. A password refused twice, a
  network not found three times, or no address within the 30 s ends the
  trial; the station goes back to the stored network (or to none on a new
  module, whose access point stays up) and the page shows why. Nothing is
  stored before the address, so a power cut during the trial starts the
  bridge on the previous network. The answer (202) is sent before the
  station drops; the page says beforehand that it will lose its connection
  and where to find the bridge afterwards: at
  `http://<host name>.local:8928/` on whichever network it ended up on, or
  on its access point if it reaches neither (the rule below opens it after
  60 s without an address, which the trial's 30 s stays well inside). The
  outcome stays on the page until the next restart.
- `POST /api/key` with `{"key":"..","confirm":".."}` (both the same, 8..63
  printable ASCII characters) stores the access key, the same setting as
  `ota key` on the console. `POST /api/ap_key` likewise stores the access
  point's key (`ap_key`); both empty open the access point. The fields are
  write-only: no answer, log line or error text contains a key or a
  password, and the request buffers are wiped after use.

**Access.** The page is protected as a whole, the page itself and every
read included; no function has a protection of its own. Once an access key
is stored (the setting `ota_key` of the update port, no second secret),
every request needs it as the password of HTTP Basic authentication: the
browser asks once with its own prompt (any user name, the key as password)
and then sends it with the page's requests. A wrong key starts the update
port's growing wait, during which every request is answered 429. While no
key is stored the page is open, for the first set-up, and its
Configuration part says so and offers to set one. Through the bridge's own
access point the update port's rule applies: a request that comes through
an access point with a key is let in without the access key (knowing the
access point's key is the credential). **The page uses plain HTTP: the key
and everything the page shows or sends travel unencrypted, so they are only
as private as the network.** The audio WebSocket on the same port is not
affected by this check. `{"force":true}` of the search is a confirmation
that playback may be disturbed, not an access right.

With `CONFIG_BRIDGE_WEB_UI_SEARCH` (on by default) the page also shows the
pairing and the speaker's codecs, and offers a Bluetooth search:

- `GET /api/speaker` the target speaker as the console's `speaker` shows it
  (address and name), whether the stack holds a pairing for it, the
  connection state, how the last link ended (normal or link loss), the role
  on the link and the `bt_role` setting, an open pairing window, and the
  music server session (paired, guest, none) without any key. Then what the
  bridge has learned of the speaker's codecs (the record behind `bt caps`):
  per codec whether the speaker offers it at the learned rate, its rates and
  channel modes where the record keeps them (LDAC, AAC), which one is in use
  and why another is not (not in this image, not offered, not known yet,
  left out by the preference, ranked below the one in use, no link). Our
  side: the codecs of the image, the preference's ranking and the rates of
  the LDAC endpoint. The page reads it when it loads and when the speaker's
  state changes, not every 2 s; it is built from what the components keep
  in RAM.
- `POST /api/search` with `{}` starts a device search; `GET /api/search`
  gives its state (`searching`, `finished`, `refused` with the reason) and
  up to 16 devices: name, address, signal level, class of device, whether
  it looks like an audio sink, whether it is the target or paired. The
  search only lists: it changes no target, stored address, pairing or codec
  record (unlike the console's `bt scan`, which searches for the target's
  name and connects to the first match). It ends by itself after about ten
  seconds, or early when a speaker connects or a stream starts; connection
  attempts wait meanwhile. While audio streams it is refused (409) unless
  the body is `{"force":true}`: the inquiry takes air time from the speaker
  link, and the page asks before it sends that.
- `POST /api/speaker` with `{"addr":"aa:bb:cc:dd:ee:ff"}`, a device of the
  last search, makes it the target speaker through the setter of the
  console's `speaker` command (address and the name it reported); the
  current speaker is replaced, and the page asks first. Choosing the device
  that already is the target changes nothing. There is no unpairing or
  factory reset on the page.

  ```sh
  curl -u :<key> http://<device>:8928/api/speaker
  curl -u :<key> -X POST -H 'Content-Type: application/json' -d '{}' http://<device>:8928/api/search
  curl -u :<key> http://<device>:8928/api/search
  ```

Each answer closes its connection, so the page holds none of the server's
few session slots between polls.

## Setting up a new module from the page

The set-up access point (`components/config/README.md`) serves this page.

A module is set up from the status page on the access point:

1. Join `<host name>-setup` (open on a new module).
2. Open `http://192.168.4.1/` (it points to `http://192.168.4.1:8928/`,
   the page itself; the server is started while the access point is up,
   not only once the station has an address). No access key is asked:
   none is stored yet.
3. In Configuration, set the access key (entered twice); the browser then
   asks for it. Optionally set the access point's key the same way.
4. Under "Move to another network", enter the network's name and password
   and press "Try this network". The page shows the trial; on success the
   network is stored and its address is shown, and the access point closes
   2 min later (at once when no client is on it).
5. Join the home network again and open `http://<host name>.local:8928/`
   (or the address the router gave the bridge, port 8928) with the access
   key. If the password was wrong, the page on the access point says so
   and the form can be used again.
6. Choose the speaker in "Bluetooth search".

The port 80 pointer is a listening connection of the network stack bound
to the access point's address only (no server, no task): it answers every
request with a redirect to port 8928 and closes.
