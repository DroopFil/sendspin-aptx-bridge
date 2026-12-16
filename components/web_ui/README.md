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
  last search or a known speaker, makes it the target speaker through the
  setter of the console's `speaker` command (address and the name it
  reported or was last seen with); the current speaker is replaced, and the
  page asks first. Choosing the device that already is the target changes
  nothing. Nothing remembers the previous target: if the new one does not
  answer, the bridge keeps trying it, and the page says so and points at
  the list to go back. There is no unpairing or factory reset on the page.
- `GET /api/speaker/known` lists the speakers the bridge has had a link
  with, most recent first (`components/config/cfg_known.h`): address, name,
  last codec, whether a speaker-control driver matched (`"yes"`, `"no"`,
  `null` not looked at), the order of the last connection, and whether it
  is the target and has the link now. The page's **Known speakers** part
  fetches it when the page loads, when the link state changes and after a
  change, not with the polled state; its **Connect** button posts the
  address to `POST /api/speaker`, the same path as choosing a searched
  device, then watches the list for about half a minute and says plainly
  when the speaker did not answer.

  ```sh
  curl -u :<key> http://<device>:8928/api/speaker
  curl -u :<key> http://<device>:8928/api/speaker/known
  curl -u :<key> -X POST -H 'Content-Type: application/json' -d '{}' http://<device>:8928/api/search
  curl -u :<key> http://<device>:8928/api/search
  ```

The **Speaker** part shows the speaker's own settings, read over its
control channel (`components/speaker_ctl`), with
`CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL`. That option follows the speaker
control channel (`CONFIG_SPEAKER_CTL`, on in the product configuration);
without it both endpoints exist and answer at once that the image
has no speaker control, and the page hides the part.

- `GET /api/speaker/ctl` answers `{"compiled":false}` in an image without
  speaker control. Otherwise:

  ```json
  {"compiled":true,"writes":true,"link":true,"driver":"name",
   "query":{"result":"ok","running":false,"age":42},"refresh_s":600,
   "caps":{"model":{"v":"..","age":42},"firmware":{"v":"..","age":42},
           "battery":{"v":[{"cell":"battery","pct":80}],"age":42},"volume":{"v":9,"min":0,"max":16,"age":42},
           "eq_preset":{"v":255,"name":"custom","age":3},
           "eq_curve":{"v":[-40,-30,0,0,0,0,0,10,20],"age":42},
           "hq_codec":{"v":1,"name":"..","age":42}},
   "set":{"volume":{"kind":"int","min":0,"max":16,"step":1,"unit":"step"},
          "eq_preset":{"kind":"choice","choices":[{"id":0,"name":".."},{"id":255,"name":"custom"}]},
          "eq_curve":{"kind":"bands","hz":[80,150,300],"min":-60,"max":60,"step":10,"unit":"dB/10"},
          "hq_codec":{"kind":"choice","choices":[{"id":0,"name":".."},{"id":1,"name":".."}],"restarts":true}},
   "last":{"cap":"eq_preset","result":"confirmed","age":3}}
  ```

  `caps` holds what the speaker returned (only the capabilities with a
  value), each with the seconds since the read that returned it (`null`
  unknown); `set` holds the driver's description of each setting, which
  the page renders without knowing the model: an integer range, named
  choices, or bands with their centre frequencies, gains in tenths of a dB.
  `battery` is a list of cells: `battery` for a device with one, or
  `left`, `right` and `case` for earbuds, each with its percentage and
  `charging` (true or false) when the device reports it. `firmware2`, when
  present, is a second firmware version (earbuds that report one per
  earbud). `noise_mode` is noise control, a choice whose names come from the driver.
  `hq_codec` is the speaker's own codec mode (which codecs it offers on its
  audio link), a choice whose names come from the driver. `"restarts":true`
  marks a setting whose write restarts the speaker or drops its links; the
  page shows a warning next to its Apply button. The value of a choice
  carries the choice's name. `query.result` is the last query's outcome on this link: `none` (not yet),
  `ok`, `no-driver` (no driver matched the speaker: no control),
  `identifying` (the speaker is not identified yet: its control channel
  did not open or did not answer in time; asked again soon),
  `no-service`, `timeout`, `no-link` or `failed`. `last` is the page's last
  write on this link: `pending` until the worker has run it, then the
  speaker component's result (`confirmed`, `unconfirmed`, `refused`,
  `timeout`, `no-link`, `no-state`, `not-supported`, `out-of-range`,
  `failed`, `restarting`, `blocked`; see `docs/SPEAKER_PROTOCOL.md`); a
  `blocked` write carries the driver's `reason` (the speaker's state
  forbids the value, nothing was sent). `restarting`
  (sent; the speaker restarts or drops the link before the read-back) is
  kept across the link going down and up again until the next write; the
  first query of the new link reads the value, so a capability whose `age`
  is below that of `last` was read after the restart. No identifier beyond the model
  and the firmware version is shown.
- `POST /api/speaker/ctl` with `{"cap":"eq_preset","value":255}`,
  `{"cap":"volume","value":9}`, `{"cap":"hq_codec","value":1}` or `{"cap":"eq_curve","value":[..]}` (one
  gain per band, tenths of a dB): checked against the driver's current
  description, then queued for the worker; answered at once with 202
  (accepted), 409 (an earlier write is still queued or running), 400 (the
  value does not fit the description) or 404 (no such setting, no speaker
  identified, or no speaker control in this image). The result is read by
  the next GET.

  ```sh
  curl -u :<key> http://<device>:8928/api/speaker/ctl
  curl -u :<key> -X POST -H 'Content-Type: application/json' -d '{"cap":"eq_preset","value":1}' http://<device>:8928/api/speaker/ctl
  ```

Neither handler waits for the radio. A short-lived worker task of the
application (`main/app/app_spk.c`, stack in external RAM) runs the queries
and the writes: one query about 20 s after the speaker link comes up (it
also identifies the speaker), then one every 10 minutes, none while no
speaker is connected or when no driver matched; a write reads the state
back itself, which is the refresh after it. After a query that left the
speaker not identified yet, or that got no reply before any value was read
on the link, the next one follows after 3, 6, 12 and 24 s, four times per
link at most (`spk_next_query_s()` in the speaker component), then the
normal interval; the speaker component ends an identification that keeps
failing as "no control". The control channel's own idle close is
unchanged. The page fetches this endpoint on load, when the speaker's
connection changes, every 2 s while a write of its own is pending, every
3 s while the speaker is being identified, every 5 s after a failed read
while no value is known, every 10 s until the first query has run, and
otherwise at the refresh interval; the 2-second state reply carries none
of it. The curve is
sent only with its Apply button, not per slider movement.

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
