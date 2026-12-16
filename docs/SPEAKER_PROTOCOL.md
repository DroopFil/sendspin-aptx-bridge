# Speaker control channel

Many speakers have a control channel next to their audio link, which the
vendor's phone app uses to read and change EQ, volume, auto power-off and
similar settings. `components/speaker_ctl` reads such settings, and
changes those a driver has a write row for, for the speakers the firmware
has a driver for. It is part of the product; its raw-frame and
service-record diagnostics are in development images only (see "Build
option and diagnostics").

Part 1 describes the generic structure. Part 2 has one section per driver
with what is known about that speaker's protocol.

# Part 1: the generic structure

## The sending rule

A request is transmitted only if it is a row of the selected driver's own
request table; a write only with a value that passed the row's bounds,
turned into the payload by the row's own encoder. No path can send
arbitrary octets. The code enforces it in these places:

- **Request table.** Every request a driver knows is a row of its table
  (`spk_request_t`) with a direction. A read row carries the capabilities
  its reply fills. A write row carries the setting it changes
  (`spk_setting_t`: the capability, its kind and bounds), an encoder that
  turns a value into the payload, and the code of the read row whose reply
  shows the value (`confirm_op`). The direction value zero means write, so
  a row whose direction was left out is a write and needs an encoder.
- **One sender.** `spk_link_send()` in `spk_link.c` is the only function of
  the component that calls a driver's frame builder, a row's encoder or the
  transport's send. It sends a request only when the link has a driver and
  the request is the address of an element of that driver's own table (a
  copy of a row is refused). A read row goes out without a value. A write
  row goes out only when it is complete (a setting for exactly the
  capability it names, and an encoder), the value fits the setting
  (`spk_setting_check()`: count, range, step, or one of the choices) and
  the encoder, which checks the value against its own description again,
  produces a payload of at most `SPK_PAYLOAD_MAX` octets. Refusals are
  counted.
- **Build option.** Without `CONFIG_SPEAKER_CTL_WRITE` the drivers' write
  rows are not compiled and the gate refuses every write: a read-only build.
- **Console.** The console sets values only through `speaker_ctl_set()`.
  `spk raw` and `spk listen` only receive and print; no command takes
  octets to send.
- **Tests.** `speaker_ctl.gate_table_rows` runs the gate over every row of
  every registered driver with a recording transport: a read row with a
  value and a write row without one are refused, every other row sends
  exactly one frame, and descriptors from anywhere else are refused.
  `gate_forged_rows` covers copies of write rows, a write row of another
  driver, rows without encoder, setting or direction, and encoders that
  misbehave; `gate_out_of_range` values outside the bounds, also with an
  encoder that checks nothing; `driver_without_writes` a driver without
  write rows. The same tests run in the read-only build
  (`speaker_ctl.readonly.*`). `speaker_ctl.source_rules` checks that the
  transport's send, the builders and the encoders are called in
  `spk_link.c` only, and that the stack's write call appears in the
  transport only.

## Layers and files

| Layer | Files | Built for |
|-------|-------|-----------|
| 1 common interface: capabilities, the uniform state, settings | `include/spk_cap.h`, `include/speaker_ctl.h` | host and target |
| 2 registry: which driver serves the connected speaker | `spk_registry.c/.h`, `drivers/spk_driver_list.c` | host and target |
| 3 drivers: request table, match rules, decoding, encoders | `spk_driver.h`, `drivers/spk_drv_*.c` | host and target |
| sending layer: the gate, request planning, setting checks | `spk_link.c/.h` | host and target |
| 4 framing codecs | `spk_frame.h`, `spk_frame_mcl.c/.h` | host and target |
| 5 transports | `spk_transport.h`, `spk_tr_rfcomm.c` | target |
| service: lock, session, idle timer, identity, public API | `speaker_ctl.c`, `speaker_ctl_priv.h` | target |
| console and frame capture | `spk_console.c` | target |
| service record listing and identity collection | `spk_sdp.c/.h` | target |
| text helpers | `spk_util.c/.h` | host and target |

The files built for the host include no ESP-IDF header; the host tests
(`test/host/speaker_ctl`) build them as they are. Drivers are constant data
in flash and hold no RAM state.

## Capabilities and the uniform state

Every driver turns replies into the same `spk_state_t`: three bit masks
(`supported`, `settable`, `valid`) and one value per capability.

| Capability | Kind | Unit and range |
|------------|------|----------------|
| `model` | text | from the match rule that recognised the speaker; no request |
| `firmware` | text | as the speaker reports it |
| `firmware2` | text | a second firmware version, for a device of two parts that reports two (earbuds); absent when it equals the first |
| `serial` | text | as the speaker reports it |
| `battery` | cells | one entry per battery: `battery` (a device with one), `left`, `right`, `case`; each with percent 0..100 and charging yes, no or unknown |
| `volume` | integer | the speaker's own steps, with their minimum and maximum |
| `eq_preset` | integer | the speaker's preset id; `speaker_ctl_value_name()` names it |
| `eq_curve` | list | gain per band in tenths of a dB; `speaker_ctl_describe()` gives the band frequencies |
| `hq_codec` | integer | the speaker's own codec mode (which codecs it offers on its audio link): the id of a choice the driver names, for example off and LDAC |
| `noise_mode` | integer | noise control: the id of a choice the driver names, for example cancelling, transparency, normal |

A value outside the range the driver knows leaves that capability not
valid (for a battery cell: that cell left out) rather than reporting a
guess. The console prints the cells on one line (`spk: battery=left 60%,
right 100% charging, case 20%`), and the page JSON gives the battery as a
list: `{"v":[{"cell":"left","pct":60,"charging":true},...],"age":N}`, with
`charging` only when it is known.

### Optional reads

A read row may be marked `optional`: the driver is not sure the device has
the capability, typically because the code is known from another model of
the family. Such a row is handled per link:

- Until it has answered, its capabilities are not supported, and a write
  row whose confirming read it is (`confirm_op`) is not settable: neither
  the console nor the page offers it.
- The first query of the link that includes it sends it once. A reply
  that the driver decodes (`decode()` returns true, which for a short
  reply means the exact expected length) makes the capability appear, with
  its write row if it has one.
- No reply within the reply time, an error frame, or a reply the driver
  does not decode marks it unanswered for the rest of the link: it is not
  sent again, and queries that would include it report it as not
  supported. The next link tries once more. This holds only when an
  ordinary read of the same query was answered: when nothing answered
  (a channel that carries no replies yet), the optional read is sent
  again by the next query.
- Only reads can be optional. A write is never sent to find something out;
  it depends on its confirming read having answered.

An unknown read is harmless by the protocol's design as far as both public
references show: a contribution to OpenSCQ30 records a model that simply
does not answer the family's usual state read, and neither reference
describes an error reply, a disconnect or a changed setting after an
unknown read. A speaker
of the family that does not use the codes it was sent was seen to answer
nothing at all, keep its links, and send nothing unasked afterwards. The
probe and the optional reads rely on that; a write is never used this
way.

`spk_link_caps_avail()`, `spk_link_write_row_avail()` and
`spk_opt_step()`/`spk_opt_record()` (in `spk_link.c`, host-tested) hold
the rules; the service keeps one record of tried and answered rows per
link.

## Settings

A driver describes what may be set; the console and the status page
render it from the description alone, without knowing the model.

`speaker_ctl_setting(cap)` returns the driver's `spk_setting_t` for a
capability, or NULL when it is not settable. Kinds:

| Kind | Value (`spk_setval_t`) | Description fields |
|------|------------------------|--------------------|
| integer | one value | `min`, `max`, `step`, `unit` |
| choice | one id | `choices` (id and name each), for example EQ presets |
| bands | one gain per band, tenths of a dB | `n_bands`, `band_hz`, `min`, `max`, `step` |

A value fits when its count is right and every entry is in `min..max` and
`min` plus a multiple of `step` (integer, bands), or one of the ids
(choice).

A description may carry flags (`flags`):

| Flag | Meaning | What follows from it |
|------|---------|----------------------|
| `SPK_SET_F_RESTARTS` | the speaker restarts or drops its links to apply the setting | a write whose channel closes or falls silent after it was sent ends as `restarting`, the channel is dropped, and the first query after the speaker reconnects reads the value; the page warns next to the control |
| `SPK_SET_F_CODECS` | the setting changes the codecs the speaker offers | the speaker's codec record in bt_source is cleared just before the write is sent (see below) |
| `SPK_SET_F_ACK_RESTARTS` | with `SPK_SET_F_RESTARTS`: the speaker acknowledges the write, then restarts | the acknowledgement ends the write as `restarting` with no read-back, so nothing is sent into the restart; without an acknowledgement the read-back decides as usual |

A write row may also carry:

- `blocked()`: given the value and the state's driver notes, the reason
  the speaker's current state forbids that value, or none. It is asked
  after the read before the write; a reason ends the write as `blocked`
  with nothing sent, and the console and the page show the reason.
- `guard_op`: a read row sent just before `blocked()` is asked, when the
  state the reason depends on comes from another reply than the
  confirming read.
- driver notes (`spk_state_t.note`, a few octets cleared with the state):
  what a driver keeps from a reply that a write needs but no capability
  shows, for example the other fields of a record the write must send
  whole. Encoders receive them; an encoder that needs a note that is not
  there builds nothing, so nothing is sent.

A codec-mode switch (`hq_codec`) is described as a choice with both flags
and as many choices as the speaker has; nothing in the interface is
shaped around one model.

### The bridge's codec record after a codec-mode change

bt_source keeps one record per speaker of the vendor codecs it has seen
on the speaker's endpoints (present or absent, `bt caps`), and chooses
the next link's endpoints and the codec it asks for from it. Without the
clearing, a speaker that changed its codec list would leave it wrong:

- a codec the speaker no longer offers is still asked for. On a link the
  bridge opens, the speaker's endpoint report corrects the record at
  once; on a link the speaker opens itself, the reconfiguration to that
  codec is refused and the bridge reconnects once, and its own link then
  corrects the record. It converges, at the cost of one extra reconnect.
- a codec the speaker now offers but did not before stays "known absent":
  its endpoint is left out of every later link, so the bridge never sees
  it again until the record is cleared (`bt caps clear`, or a new search).

The service therefore clears the record (`bt_source_clear_peer_caps()`)
right before sending a write of a setting with `SPK_SET_F_CODECS`, while
the old link still stands, so the endpoints registered at its disconnect
are chosen as for an unknown speaker and the next links learn the codecs
again (one reconnect per codec whose presence is unknown, as with a new
speaker). The stored format of the record does not change.

`speaker_ctl_set(cap, value)` blocks for up to some seconds and runs in the
caller's task, serialised with queries, one request in flight:

1. Checks the value against the description; out of range sends nothing.
2. Identifies the speaker and opens the channel if needed (the same open
   and idle handling as a query).
3. Reads the state with the write row's confirming read. When that read
   gets no reply, or its reply does not hold the capability in the layout
   the driver knows, nothing is sent.
4. For a setting with `SPK_SET_F_CODECS`, clears the bridge's codec
   record of the speaker.
5. Asks the row's `blocked()` (after its `guard_op` read, if any); a
   reason ends the write as `blocked`, nothing sent.
6. Sends the write and waits 300 ms for an echo (a frame the driver's
   `is_reply` takes as the write's reply); its absence is not an error.
   With `SPK_SET_F_ACK_RESTARTS`, an echo ends the write as `restarting`.
7. Reads the state back; if it shows another value, once more after
   500 ms; then compares. For a setting with `SPK_SET_F_RESTARTS`, a
   channel that closed after the write, or a read-back without a reply,
   gives `restarting` and the channel is closed.

Steps 3 to 7 are `spk_set_sequence()` in `spk_set.c`, which reaches the
channel through the service's request function; the host tests run it
with a fake channel that closes or falls silent at any step. A link that
drops in the middle ends the waiting through the channel's closed event,
which also frees the session; no step waits longer than its own time
limit, and the lock is released on every path.

Results (`spk_set_result_t`):

| Result | Meaning |
|--------|---------|
| `confirmed` | sent, and the state read back shows the value |
| `unconfirmed` | sent; the read-back answered but holds no value to compare |
| `not-supported` | no driver, no write row for the capability, or a read-only build |
| `out-of-range` | the value does not fit the description; nothing sent |
| `no-link` | no audio link, or the control channel could not be opened |
| `no-state` | the state before the write did not read in the known layout; nothing sent |
| `timeout` | no reply to the read before the write (nothing sent) or to the read-back, or the channel closed after the write of a setting without `SPK_SET_F_RESTARTS` |
| `refused` | sent, but the state read back shows another value |
| `failed` | could not be sent: transport error or no memory |
| `restarting` | sent; a setting with `SPK_SET_F_RESTARTS` whose channel closed or fell silent before the read-back, or that the speaker acknowledged (`SPK_SET_F_ACK_RESTARTS`). The value is read by the first query after the speaker reconnects |
| `blocked` | the speaker's current state forbids the value (the driver's reason is shown); nothing sent |

Nothing of this runs on the audio path. The write uses the channel and the
session buffers of a query; the value and the frame are built on the
caller's stack (a few dozen octets).

## How a speaker is recognised

Not at connection: the first query after the audio link comes up runs one
full service listing (SDP), which needs no serial-port profile and opens
no channel. From it and the configured speaker name the service builds the
identity (`spk_identity_t`): the name, the Device ID values (vendor source,
vendor, product) and up to six 128-bit service classes. The registry then
tries the drivers in list order and each driver's rules in table order;
the first rule that matches wins, so more specific drivers and rules come
first. A rule matches when every criterion it sets holds:

- name prefix: the name is not empty and starts with it (case-sensitive);
- Device ID: a Device ID record was seen and source, vendor and product are
  all equal;
- service UUID: one of the speaker's 128-bit service classes.

- with a UUID mask (`uuid_mask_be`), the service UUID is compared only
  in the mask's bits, so one rule covers a family of services that differ
  in a model number.

A rule with no criterion never matches.

A rule marked `probe` is not a match on its own: it only names its driver
as a candidate, and only when no other rule of any driver matched. This
is for a service that several models share or that a family numbers per
model, where the service alone cannot tell whether the driver's layout
fits. The candidates (at most `SPK_PROBE_MAX`, two; each driver once, in
list order) are probed in turn: the channel to the service that matched
is opened, the driver's identification read (`probe_op`, a read row of
its own table, never a write) is sent once with the wait of any read
(three seconds), and the driver's `recognise()` decides whether the reply
is in its layout. A reply with a wrong checksum is not recognised. The
first candidate that recognises its reply becomes the driver, its decoded
reply is kept, and the channel stays open for it; otherwise the channel is
closed before the next candidate. Each candidate's outcome is logged at
info level: the driver's name, whether the channel opened, no reply within
the wait or the reply's length, and whether it was recognised (no
address, serial or frame content).

An attempt ends in one of three ways (`spk_ident.h`):

- a driver: a direct rule matched, or a candidate recognised its reply;
- "no control": no rule matched, or every candidate that was asked
  answered in a layout its driver does not recognise;
- "not identified yet": the listing failed, or no candidate recognised its
  reply and at least one decided nothing because its channel did not open
  or its read got no reply in time. Such a failure is a matter of the
  moment (the channel opened while the link's own set-up was still
  running, a reply that came late), not a verdict on the speaker.

A driver or "no control" settles the link: the result is kept until the
audio link goes down. "Not identified yet" is tried again by the next
query, at most `SPK_IDENT_TRIES` (five) attempts per link; when they run
out the result is "no control" for the rest of the link. A request a
person makes (`spk id`, `spk info`, `spk set`, a write from the page)
tries once more each time even then. A failed listing leaves the identity
with the name only; the registry still runs, a driver it finds by name
serves meanwhile, and the next query repeats the listing. A result that
an attempt finds after its audio link went down is dropped, so it cannot
settle the next link.

The status page's automatic queries (`main/app/app_spk.c`) follow
`spk_next_query_s()`: after a query that left the speaker not identified
yet, or that got no reply before any value was read on the link (an exact
rule whose first read timed out, for instance), the next one comes after
3, 6, 12 and 24 seconds, then at the normal refresh interval. With the
first query about 20 seconds after the link comes up, the attempts of a
speaker that never answers end a little over a minute after link-up.

"No control" means: no profile is started, no channel opened, nothing
sent, and the console says so.

## Transports

`spk_tr_rfcomm.c` is the serial-port (RFCOMM) transport:

- It runs over the existing ACL link and bond of the audio connection,
  with authentication only, so it reuses the link key and never starts a
  pairing. The bridge is the client.
- The server channel is looked up through SDP at every open, never cached:
  a speaker may move its service between channels from one opening to the
  next, and an attempt on a stale channel is refused. The 128-bit UUID is
  tried in network order first, then reversed.
- When the service is not found, the transport lists the speaker's Serial
  Port records with their channels; `ch N` then tries one directly.
- The stack's SPP and SDP parts are started at the first open, never at
  start-up.
- The channel is closed after `CONFIG_SPEAKER_CTL_IDLE_S` seconds (default
  30) without a query or write, so that it does not stay open on the audio
  link.

Time limits: service lookup 10 s, open 10 s, reply 3 s, stack start 3 s.

The transport table has no context pointer: one control channel exists at
a time. Further transports (for example GATT or L2CAP) are added next to
`SPK_TR_RFCOMM` and in `transport_for()` in `speaker_ctl.c`.

## Framing codecs

`spk_frame_mcl.c` implements the "marker, command, length" layout. All
multi-octet numbers are little-endian.

| Offset | Size | Field |
|--------|------|-------|
| 0 | 5 | start marker: one towards the speaker, another from the speaker |
| 5 | 2 | command code |
| 7 | 2 | length of the whole frame in octets, header included |
| 9 | n | payload |

Two checksum variants exist: none (the length is 9 + n), or one more octet
at the end holding the 8-bit sum of all octets before it, counted in the
length. The markers and the variant are parameters the driver supplies;
the codec holds no constants of any speaker. The parser also reports when
the last octet happens to equal that sum, so a speaker that uses the other
variant shows up in the capture.

The transport may split frames or join them at any octet. The receiver
collects the stream (`spk_rx_t`) and cuts frames out by start marker and
length; octets that cannot start a frame are dropped and counted.

## Console

One `OK`/`ERR` line at the end of each command. All of them need the audio
link to be up. `spk id`, `spk info` without arguments, `spk set`, `spk eq`
and `spk close` are in every image; `spk listen`, `spk sdp`, `spk raw` and
the `drv`, `ch` and `uuid` arguments of `spk info` only in development
images (`CONFIG_BRIDGE_DEV_COMMANDS`, the `dev` overlay), where `spk info`
also prints each reply frame.

- `spk id` runs the identification if it was not settled for this link
  (also after the automatic attempts ran out) and prints the name, the
  Device ID values, the 128-bit service classes and the chosen driver and
  model, "not identified yet" with the reason, or "no control". It opens
  nothing, except when only a probe rule matched: then the probe runs
  (one identification read per candidate) and the line ends with
  "confirmed by its reply" for the driver that recognised it.
- `spk info [drv NAME] [ch N | uuid U]` opens the channel if needed, sends
  every read row of the driver (the diagnostic ones without a capability
  too), and prints each reply frame, the driver's note on fields no
  capability covers, one line per valid capability, and the `OK` line with
  driver, channel, requests answered and skipped octets. Without a driver
  it opens and sends nothing.
- `spk listen [drv NAME] [ch N | uuid U] [s N]` opens the channel and sends
  nothing for N seconds (default 30), so frames the speaker sends on its
  own are captured. Without a driver it needs `ch` or `uuid` and captures
  unframed chunks.
- `spk sdp` lists every service record of the speaker: service classes
  (128-bit ones included), names, protocol lists with their RFCOMM
  channels, profile versions and the Device ID values. It uses the stack's
  own SDP client, because the application-level SDP API returns only one
  record of an unknown type. An SDP search changes nothing on the speaker.
- `spk set` lists the settable capabilities of the identified speaker with
  their bounds. `spk set CAP VALUE...` sets one (`CAP` is a capability
  name from the table above; a choice by name or id, band gains in dB with
  one decimal) and prints the state read back and the result.
- `spk eq` reads the EQ and prints the presets, the bands with their range
  and step, and the current preset and curve. `spk eq preset NAME|ID` and
  `spk eq bands DB...` (one gain per band) set them like `spk set`.
- `spk raw` prints the last captured frames; the capture survives the
  channel's close. It only prints.
- `spk close` closes the channel now.

`drv NAME` uses that driver instead of the chosen one, including drivers
that are never chosen automatically. `uuid U` (4, 8 or 32 hex digits,
dashes allowed) looks up another service than the driver's; `ch N` skips
the lookup.

The status line carries `spk=open|closed spk_opens=N spk_frames=N
spk_drv=NAME|none`.

## Build option and diagnostics

`CONFIG_SPEAKER_CTL=y` is in `sdkconfig.defaults`, so every product image
contains the component and the status page's Speaker part.
`CONFIG_SPEAKER_CTL_WRITE` (on by default within the component) compiles
the drivers' write rows; off, the build is read-only. The option selects
the stack's Serial Port Profile and SDP client (`CONFIG_BT_SPP_ENABLED`,
`CONFIG_BT_SDP_COMMON_ENABLED`), which add code and some internal RAM even
while the channel is closed.

The diagnostics come with `CONFIG_BRIDGE_DEV_COMMANDS` (`spk_diag.h`):
the console's `spk listen`, `spk sdp`, `spk raw` and the overrides of
`spk info`, the frame capture, the line with each frame sent, and the
lines on each step of the channel lookup (service names, channel numbers).
A product image logs the channel's open, close and failures only.

```sh
idf.py -B build-wrover build                                  # product
idf.py -B build-dev-wrover -DOVERLAY=rev1,netcon,dev build    # with the diagnostics
```

Memory: the session (receive buffer, frame buffer, pending request) exists
only while a channel is open, in external RAM with internal RAM as the
fallback. The identity, the state and the console's frame capture are in
external RAM; the capture is allocated at the first open and is off when
external RAM is not available.

## Adding a model

1. With the speaker connected to a development image, `spk id` and `spk sdp` show its name,
   Device ID values and service classes. If an existing driver speaks its
   protocol, add a match rule to that driver (most specific first).
2. Otherwise write `drivers/spk_drv_<name>.c`: request table with the
   direction of every row, match rules, `build`/`next` (usually an
   existing codec with the model's parameters), `is_reply`, `decode` into
   the uniform state, and optionally `value_name` and `explain`. Write
   rows, inside `#if SPK_WRITE`, get a setting description, an encoder that
   checks the value against it, and the confirming read row's code; list a
   write only when its code, payload layout and range are established. Add it to
   `drivers/spk_driver_list.c` and to the source lists of the component's
   and the host tests' CMake files.
3. Add synthetic frames to `test/host/speaker_ctl/fixtures.h` and a driver
   test in the style of `test_spk_drv_soundcore.c`, with the write frames
   byte-exact. `gate_table_rows`, `real_list` and `real_probe_rules` pick
   up the new driver from the list by themselves.
   A driver that should be recognised from a family rule gets a `probe`
   rule, a `probe_op` naming its identification read row and a
   `recognise()` that accepts only replies in its exact layout; the
   model's own exact rule comes before the family rule.
4. Add a driver section to Part 2 of this document. Brand, model and
   vendor-service names belong only in the driver's files, the driver list,
   the CMake source lists, the driver's test and its section here;
   `speaker_ctl.source_rules` checks the component, `main`, the page and
   settings components, `sdkconfig.defaults` and the general documents.

## Before settings reach the product

- Each write row tried on the speaker with the owner present: the frame,
  any echo, the read-back and the audible effect recorded in the driver's
  section, with the firmware version of the speaker.
- A way to keep a setting from being sent while the speaker is in a state
  where it might do something unexpected (firmware update mode, low
  battery).
- The checksummed driver variant is reachable only through the `drv`
  override, so only in development images.

# Part 2: drivers

## Driver soundcore

`drivers/spk_drv_soundcore.c`, objects `spk_drv_soundcore` and
`spk_drv_soundcore_sum`.

### Source

The Soundcore Motion+ (model A3116). Source of the format: the Soundcore
support in Gadgetbridge (Codeberg, Freeyourgadget/Gadgetbridge: the
Motion+ coordinator and protocol classes and the shared Soundcore protocol
classes), a separate project under its own licence. The driver was written
separately and contains no code from it. OpenSCQ30 (GitHub,
oppzippy/OpenSCQ30, the `a3116` device module) describes the same state
read, volume (0..16), preset and custom-curve codes for this model, and
no LDAC setting.

### Recognition and transport

- Transport: RFCOMM. The control service's record is a Serial Port-style
  record with an RFCOMM protocol descriptor. Its service class is the
  vendor's 128-bit UUID `0cf12d31-fac3-4553-bd80-d6832e7b3116`; the last
  field is the model number (A3116) with bit 16 set, so other models of the
  family use other UUIDs. Its service name can be that of the chip
  vendor's control service rather than a brand name.
- Match rule: that UUID among the speaker's service classes gives the model
  `Motion+`. No name or Device ID rule exists yet, because neither value is
  recorded for this model; add them when they are known.
- The speaker answers right away after the channel opens; it needs no
  session-start frame, and none is sent. (Gadgetbridge sends a
  session-start command to some other models of the family but not to the
  Motion+; that command uses a code from the setting range.)

### Framing

The "marker, command, length" codec with these markers:

| Direction | Start marker |
|-----------|--------------|
| host to speaker | `08 EE 00 00 00` |
| speaker to host | `09 FF 00 00 01` (the last octet is the direction) |

The Motion+ uses no checksum (`spk_drv_soundcore`), for reads and writes
alike. Other models of the family append the 8-bit sum
(`spk_drv_soundcore_sum`, never chosen automatically; reach it with `drv
soundcore-sum`). The variant has the two read rows only: the other models
use other codes and layouts for the same settings (on some of them
`0x8302` is a different EQ command), so the Motion+ write rows must not
reach them.

### Request table

| Command | Direction | Capabilities | Payload | Request frame |
|---------|-----------|--------------|---------|---------------|
| `0x0101` device information | read | firmware, serial, battery, volume, eq_preset, eq_curve | none | `08 EE 00 00 00 01 01 09 00` |
| `0x0105` extended information | read | none (diagnostic) | none | `08 EE 00 00 00 05 01 09 00` |
| `0x7F01` LDAC state, optional | read | hq_codec, once it has answered | none | `08 EE 00 00 00 01 7F 09 00` |
| `0x8101` set volume | write | volume | 1 octet, the step 0..16 | volume 9: `08 EE 00 00 00 01 81 0A 00 09` |
| `0x8102` select EQ preset | write | eq_preset | 1 octet, the preset id: 0..4, or `0xFF` custom | preset 1: `08 EE 00 00 00 02 81 0A 00 01` |
| `0x8302` set custom EQ curve | write | eq_curve | 9 octets, one per band from 80 Hz up, gain in dB plus 6 (0..12) | -6, -3, 0, +1 ... +6 dB: `08 EE 00 00 00 02 83 12 00 00 03 06 07 08 09 0A 0B 0C` |
| `0xFF01` LDAC switch | write | hq_codec, only once `0x7F01` has answered | 1 octet: `0` off, `1` LDAC | on: `08 EE 00 00 00 01 FF 0A 00 01` |

The first two read requests are the ones Gadgetbridge sends to the
Motion+ when it connects. Every other write row is confirmed by reading
the device information back (`confirm_op` `0x0101`); the preset, the
stored custom curve and the volume are all in that reply. The LDAC rows
are described in "Codec mode (LDAC switch)".

Settings as the driver describes them:

| Capability | Kind | Bounds |
|------------|------|--------|
| volume | integer | 0..16, step 1 |
| eq_preset | choice | `0` bass-off, `1` voice, `2` heavy, `3` classic, `4` original, `255` custom |
| eq_curve | bands | 9 bands at 80, 150, 300, 500, 700, 1000, 5000, 8000, 12000 Hz; -6..+6 dB in 1 dB steps |

### What is established about the writes

| Request | Code, payload, range | Source | On a device |
|---------|----------------------|--------|-------------|
| `0x8101` set volume | 1 octet, 0..16 | Gadgetbridge (Motion+ protocol class: the code, a one-octet payload; volume maximum 16 in the coordinator); matches the volume octet of the device information | not verified |
| `0x8102` select EQ preset | 1 octet: ids 0..4 with the names above, `0xFF` custom | Gadgetbridge (Motion+ protocol class and coordinator: the code, the one-octet payload, the preset list, custom sent as `0xFF`); matches the preset octet of the device information | not verified |
| `0x8302` set custom EQ curve | 9 octets, dB + 6, 0..12 | Gadgetbridge (Motion+ protocol class: nine bands, -6..+6 dB, sent as gain + 6); matches the curve octets of the device information | not verified |
| no checksum on writes | | Gadgetbridge (the Motion+ class builds every frame without one) | not verified |
| echo or acknowledgement of a write | | not established: Gadgetbridge decodes none for these codes on the Motion+; other models of the family answer some setting codes with a frame under the same code and an empty payload | not verified; the driver takes a frame under the write's code as its echo but does not need one |
| whether `0x8302` also selects the custom preset | | not established: Gadgetbridge sends the curve alone when a band changes | not verified; select `custom` with `0x8102` to hear the curve |
| `0x0102` from the speaker after a preset change | 1 octet, the preset | Gadgetbridge decodes it as the speaker's report of the preset | not verified; not decoded, the read-back decides |

Not implemented, because the payload is not established for the Motion+:
auto power-off (`0x8601`), voice prompts (`0x9001`). Power-off (`0x8901`),
session start (`0x8105`), pairing, connection and reset codes are left out
on purpose.

### Codec mode (LDAC switch)

The vendor's app may offer a switch that enables or disables the
speaker's LDAC codec; changing it restarts the device or drops its links,
after which it offers another codec list. For the Motion+ the switch is
known only by analogy with the earbuds of the family, so the driver
carries it as an optional read and a write that depends on it: it
appears only if the speaker answers the read.

| Fact | Evidence |
|------|----------|
| The Motion+ has such a setting at all | not established. Gadgetbridge's Motion+ coordinator lists no LDAC capability and its protocol class has no LDAC code; OpenSCQ30's `a3116` module has no LDAC setting. Not checked on a device |
| State read `0x7F01`, reply one octet, `0` off, `1` on | by analogy with the earbuds of the family (verified on a device there, see "Driver soundcore-earbuds") and with the Motion 300 (Gadgetbridge); appears only if the device answers the read |
| Switch `0xFF01`, one octet, `1` on, `0` off | by analogy with the earbuds of the family (on verified on a device there) and the shared protocol class Gadgetbridge uses for the Motion 300; offered only once the read has answered |
| No checksum on either frame | follows this driver's framing; the earbuds' frames carry one |
| What the speaker does after the write | by analogy: an acknowledgement, then a restart (`SPK_SET_F_RESTARTS`, `SPK_SET_F_CODECS`, `SPK_SET_F_ACK_RESTARTS`); without an acknowledgement the read-back after the restart decides |

The read is sent once per link during the first query. No reply, or a
reply other than one octet of `0` or `1`, leaves `hq_codec` unsupported
for that link and the read is not sent again; the write is then not
offered (see "Optional reads"). The checksummed variant has neither row.

### Device information reply (`0x0101`)

Payload layout, 36 octets:

| Offset | Size | Meaning | Capability |
|--------|------|---------|------------|
| 0 | 1 | unknown; possibly a charging or power flag | shown by `explain` |
| 1 | 1 | battery level in steps of 20 % (0..5) | battery = step x 20 %, not valid above 5 |
| 2 | 1 | volume step (0..16), per Gadgetbridge | volume, 0..16 |
| 3 | 1 | unknown; possibly a playing flag | shown by `explain` |
| 4 | 1 | unknown | shown by `explain` |
| 5 | 5 | firmware version, ASCII (`NN.NN`) | firmware |
| 10 | 16 | serial number, ASCII | serial |
| 26 | 1 | EQ preset: 0..4 built-in (bass off, voice, heavy, classic, original), `0xFF` custom | eq_preset, named by `value_name` |
| 27 | 9 | custom EQ curve: one octet per band, 0..12 meaning -6..+6 dB (6 = flat); bands at 80, 150, 300, 500, 700, 1000, 5000, 8000 and 12000 Hz | eq_curve in tenths of a dB, not valid if a band is above 12 |

The custom curve is reported even when a built-in preset is active (it is
the stored custom setting). A NUL octet ends a text field; other
non-printable octets show as `?`. Octets after offset 35 are not
documented; the driver's `explain` line shows them, so a different
hardware revision or a firmware that adds fields is visible.

### Extended information reply (`0x0105`)

Gadgetbridge sends this request but does not decode the reply for the
Motion+. Its meaning is not known, so the driver decodes nothing from it
and the console prints it raw. Auto power-off, voice prompts and BassUp
are not at any known position in either reply; they may be among the
unknown octets of the two replies.

### Unrequested frames

The speaker may send frames on its own, for example a battery change
(`0x0301`, one octet), an EQ change (`0x0102`, one octet: the preset) or a
`0x0201` frame with one octet whose meaning is not known. The driver does
not decode them; the capture keeps them for `spk raw`.

### Commands that change the speaker

Listed so they are recognisable in a capture. The first three are write
rows of the driver (see above); the others are not listed in the code at
all:

| Command | Effect |
|---------|--------|
| `0x8101` | set volume (one octet, 0..16) |
| `0x8102` | select EQ preset (one octet; `0xFF` = custom) |
| `0x8302` | set custom EQ curve (nine octets, 0..12 per band) |
| `0x8601` | set auto power-off |
| `0x9001` | voice prompts on/off |
| `0x8901` | power off |
| `0x8105` | session start (sent to other models of the family, not to the Motion+) |
| `0x8xxx` / `0x9xxx` in general | settings; pairing, connection and reset commands are in the same range |

The high octet does not reliably tell reads from writes across the family
(some models read with codes in that range). Only the two read codes above
are known to be reads on the Motion+; `0x7F01` is a read on other models
of the family and is sent to the Motion+ as an optional read.

## Driver soundcore-earbuds

`drivers/spk_drv_soundcore_earbuds.c`, object `spk_drv_soundcore_earbuds`.

### Sources

The Soundcore Liberty 4 NC earbuds (model A3947). Two public references,
both separate projects under their own licences; the driver was written
separately and contains no code from either:

- **Gadgetbridge** (Codeberg, Freeyourgadget/Gadgetbridge): the Liberty
  4 NC coordinator and protocol classes, the shared Liberty and version-1
  protocol classes and the packet class. It documents the service, the
  framing, a short reading of the state reply and the unrequested
  battery and charging reports, and lists no LDAC or equaliser for this
  model.
- **OpenSCQ30** (GitHub, Oppzippy/OpenSCQ30): the `a3947` device module
  (state reply, equaliser, sound modes) and the shared Soundcore packet
  and structure modules. It documents the full state reply of this model
  field by field, the LDAC state read and switch, and the sound-mode
  write.

The LDAC read and switch and the opening fields of the state reply were
also observed on a device.

### Facts and their evidence

"Device" means verified on a device; "GB" and "OpenSCQ30" name the
reference; "not verified" means not checked on a device.

| Fact | Evidence |
|------|----------|
| Transport RFCOMM, control service class `0cf12d31-fac3-4553-bd80-d6832e7b3947` (the vendor's base with the model number A3947 plus `0x10000` in the last field, the same rule that gives the Motion+'s `...7b3116`) | device; GB |
| Frames: the same "marker, command, length" shape as the Motion+, with the 8-bit sum of every preceding octet as the last octet, counted in the length | device; GB, OpenSCQ30 |
| The name the references match | not used: a unit's name can be changed by its owner |
| No session-start frame is needed; the state request `0x0101` (no payload) is answered at once | device; GB |
| State reply `0x0101`: 159 payload octets (169 with header and sum) | device; OpenSCQ30 (the same length) |
| Octets 0..1: two status octets of the two earbuds (which earbud is the host, whether both are connected) | OpenSCQ30; not decoded |
| Octets 2, 3: left and right earbud battery in steps of 20 % (0..5) | device (two such octets at that place); GB, OpenSCQ30 |
| Octets 4, 5: left and right earbud charging, `1` charging | OpenSCQ30; not verified. GB does not decode them |
| Octets 6..10 and 11..15: firmware versions of the two earbuds, `NN.NN` in ASCII | device (versions from octet 6); OpenSCQ30. GB also accepts them from octet 4, which this model does not use |
| Octets 16..31: serial number, 16 ASCII characters (the model number and the device address) | device; OpenSCQ30 |
| Octets 32..36: five ASCII characters of an unknown version | OpenSCQ30; not decoded |
| Octets 37..38: equaliser preset, 16 bits little-endian; `0xFEFE` the custom curve, `0`..`21` built-in presets | OpenSCQ30; not verified. Reported as `eq_preset`, the custom curve as 255 named `custom`; built-in presets by number |
| Octets 39..48 and 49..58: the equaliser curve of the two sides, ten octets each, `120` = 0 dB, one step 0.1 dB (range -12.0..+13.4 dB); the first eight are the bands at 100, 200, 400, 800, 1600, 3200, 6400 and 12800 Hz, the last two are not bands; a side whose first octet is `0xFF` is absent | OpenSCQ30; not verified. The first side is reported as `eq_curve` |
| Octets 60..107: the personal ("HearID") curve record, enabled flag first; while enabled it is the curve in effect | OpenSCQ30; shown by `explain` only |
| Octets 109..124: tap-button assignments (eight, two octets each); octet 125: the cycle of the noise-control button | OpenSCQ30; not decoded |
| Octets 126..132: sound modes: mode (`0` noise cancelling, `1` transparency, `2` normal), cancelling strengths (manual in the high nibble, adaptive in the low), transparency mode, cancelling mode (manual, adaptive, transportation), wind-noise reduction, environment detection, transportation mode | OpenSCQ30; not verified. The mode is reported as `noise_mode` |
| Octet 139: case battery, steps of 20 % | OpenSCQ30; not verified |
| Octets 141 (sound-leak compensation), 143 (gaming mode), 144 (touch tone), 148 (surround), 149..151 (volume limit), 152 (auto play/pause), 153 (wearing tone), 154..155 (auto power-off), 156 (touch lock), 157 (low-battery prompt) | OpenSCQ30; not decoded |
| Octet 147: dual connections on (`1`) or off (`0`) | OpenSCQ30; not verified. Kept as a driver note for the LDAC switch |
| LDAC and dual connections exclude each other on this model | OpenSCQ30 (it reads the connected devices only when dual connections are on, and treats the two as alternatives); not verified |
| LDAC state read `0x7F01` (code octets `01 7F`), no payload: `08 EE 00 00 00 01 7F 0A 00 80`. Reply one octet, `0` off, `1` on: `09 FF 00 00 01 01 7F 0B 00 00 94` (off), `... 01 95` (on); answered within about 65 ms | device; OpenSCQ30 |
| LDAC switch `0xFF01` (code octets `01 FF`), one octet: on `08 EE 00 00 00 01 FF 0B 00 01 02` | device |
| LDAC switch off: `08 EE 00 00 00 01 FF 0B 00 00 01` | by construction from the on frame; not yet sent to a device |
| After the switch the earbuds acknowledge with an empty frame `09 FF 00 00 01 01 FF 0A 00 13` within about 150 ms, drop every link about half a second later and restart; they reconnect after about five seconds and then list the LDAC endpoint | device (switching on) |
| Sound-mode write `0x8106` (code octets `06 81`): the seven sound-mode octets in the order of the state reply | OpenSCQ30; not verified. GB describes a five-octet form with a two-octet trailer instead; the driver follows OpenSCQ30, whose order matches the state reply |
| Equaliser write `0x8703` (code octets `03 87`): preset, the personal-curve record, both sides of the curve and a compensation block derived from the curve by a coefficient table | OpenSCQ30; not implemented: the reference marks one value of its derived block as uncertain, and the write carries the personal-curve record along |
| Unrequested `0x0301` (left, right and, with a third octet, the case, steps of 20 %) and `0x0401` (charging of each earbud) | GB; not verified |
| Unrequested `0x0106` (audio mode), `0x010B` (paired devices), `0x020B` (connection state), `0x0910` (device state) | GB; not decoded |

### Recognition and transport

- Rule 1: the model's own service class gives the model `Liberty 4 NC`,
  directly.
- Rule 2, a probe rule: any service class of the vendor's base with a
  different model number (the last five hex digits masked) makes the
  driver a candidate; it is chosen only when its reply to `0x0101` holds
  two firmware versions at one of the accepted places (`recognise()`).
  The model then reads `earbuds (family)`. The channel is opened on the
  service class that matched, not the driver's own.
- The Motion+ keeps its own exact rule, which comes first in the list, so
  a speaker offering its service never reaches the probe.
- No Device ID value is recorded for this model, so no Device ID rule
  exists.

### Request table

| Code | Direction | Payload | Reply | Capabilities |
|------|-----------|---------|-------|--------------|
| `0x0101` | read | none | the state | firmware, firmware2, serial, battery (left, right, case, charging), eq_preset, eq_curve, noise_mode |
| `0x7F01` | read | none | one octet | hq_codec |
| `0xFF01` | write | one octet: `0` off, `1` LDAC | empty acknowledgement, then a restart | hq_codec |
| `0x8106` | write | the seven sound-mode octets with the mode replaced | not established; confirmed by the read-back of `0x0101` | noise_mode |

### The LDAC switch

`hq_codec`, choices `off` (0) and `LDAC` (1), flags
`SPK_SET_F_RESTARTS | SPK_SET_F_CODECS | SPK_SET_F_ACK_RESTARTS`,
confirming read `0x7F01`, guard read `0x0101`:

1. The read before the write (`0x7F01`) must answer in the known layout.
2. For LDAC on, the state reply is read (`guard_op`) and the switch is
   refused (`blocked`) while dual connections are on, or when that state
   could not be read; switching LDAC off is never refused. Dual
   connections themselves are not written.
3. The bridge's codec record of the earbuds is cleared, the switch sent;
   the earbuds' acknowledgement ends the write as `restarting`, and the
   channel is closed before the earbuds restart.
4. After the earbuds reconnect, the bridge learns their codecs again and
   the first query reads `0x7F01`, which confirms the value.

### Noise control

`noise_mode`, choices `cancelling` (0), `transparency` (1) and `normal`
(2), confirmed by the read-back of `0x0101`. The other six sound-mode
octets are kept from the last state reply as driver notes and sent
unchanged; without a state reply in the full layout nothing is sent.
Strengths, transparency mode, wind noise and the other sound-mode fields
are not settable.

### Decoding

- Battery: cells `left`, `right` and `case` with charging for the earbuds
  from the full state reply. A shorter reply (versions from octet 4, or
  fewer than 158 octets) gives the earbuds' levels only and keeps the
  case and the charging state from their last report; `0x0301` and
  `0x0401` update them. A step above 5 leaves that cell out.
- Firmware: the first version is `firmware`; the second, the five
  octets right after it, is `firmware2` when it differs from the first
  and absent when both are equal (as on the device so far).
- The full reply carries one octet after the 158 of the known layout
  (159 in all, on the device and in OpenSCQ30); it is tolerated and not
  reported anywhere but in `explain`.
- `explain` names the layout, prints the unknown opening octets, the
  dual-connection octet, whether the personal curve is on, the seven
  sound-mode octets, and any octets after the known layout.

### Settings established in the references, not implemented

| Command | Source | Payload |
|---------|--------|---------|
| `0x8301` touch tone | GB | one octet, on/off |
| `0x8101` wearing detection / auto play-pause | GB, OpenSCQ30 | one octet, on/off |
| `0x8C01` wearing tone | GB, OpenSCQ30 | one octet, on/off |
| `0x8510` gaming mode | OpenSCQ30 | one octet |
| `0x8610` sound-leak compensation | OpenSCQ30 | one octet |
| `0x8602` surround | OpenSCQ30 | one octet |
| `0x8604` touch lock | OpenSCQ30 | one octet |
| `0x8210` low-battery prompt | OpenSCQ30 | one octet |
| `0x8104` tap action, `0x8206` button cycle | GB, OpenSCQ30 | see the references |
| `0x8703` equaliser | OpenSCQ30 | see the facts table |

Note that `0x8101` is wearing detection here, while on the Motion+ the
same code sets the volume: codes do not carry over within the family.

### Commands that change the device and must not be sent

`0x8901` (power off), `0x850B` (pairing mode), `0x810B`..`0x840B`
(multipoint connections, including the dual-connection switch),
`0x8910` (find device, plays a loud tone), `0x0109` (ear-tip fit test).

## Driver soundcore-boom

`drivers/spk_drv_soundcore_boom.c`, object `spk_drv_soundcore_boom`.

### Sources and models

The larger speakers of the family were looked up in both public
references; the driver was written separately and contains no code from
either:

| Model | Gadgetbridge | OpenSCQ30 | In this driver |
|-------|--------------|-----------|----------------|
| Motion Boom (A3118) | nothing | a contribution (pull request, not merged), from captures of the vendor's app and checked by its author on one unit: service, framing, state reply, volume, equaliser presets and custom curve, and the settings listed below | model table, exact rule |
| Motion Boom Plus (A3129) | nothing | a request for support with no state reply in it (the device did not answer the state read the project sent) | exact rule; the state reply and its fields checked on the device |
| Boom 2 (A3138), Boom V2, Boom 3i, Boom Go 3i | nothing | requests and unmerged contributions; one request carries a raw state reply to `0x0101` without a layout; lights, bass boost | not supported: no established layout |

What is observed on a Motion Boom Plus (on the device): its service
records hold two vendor services, `0cf12d31-fac3-4553-bd80-d6832e7b3129`
(RFCOMM, a serial-port record) and `...7c3129` (RFCOMM); no Device ID
record. Its audio endpoints are SBC sinks only, so it has no LDAC. On the
first service, with the 8-bit sum, it answers the state read `0x0601` at
once with a 39-octet payload: the 38-octet layout below and one more
octet. Every field of the layout decodes: firmware, battery step and
charging, bass boost, the equaliser preset (the custom curve `0xFE`
included), the nine curve octets, the volume (out of 31), voice prompts,
the auto power-off choice and the 16-character serial. It answers
nothing to `0x0101`, the extended read `0x0105` or the LDAC state read
`0x7F01`, with or without the sum; the second service answers nothing at
all; nothing arrives unasked.

No model of the table has an LDAC switch: none is described in either
reference, and the vendor's own pages describe LDAC only for other lines
of the family.

### Facts and their evidence

"PR" is the OpenSCQ30 contribution for the Motion Boom; "not verified"
means not checked on a device.

| Fact | Evidence |
|------|----------|
| Control service `0cf12d31-fac3-4553-bd80-d6832e7b3118` (the vendor's base, model number plus `0x10000`); a second `...7c3118` exists that the vendor's app does not use | PR; not verified |
| Frames: "marker, command, length" with the 8-bit sum as the last octet, the earbuds' framing | PR (its captured volume report checks out with this sum); not verified |
| State read `0x0601` (code octets `01 06`), no payload; the model does not answer `0x0101` | PR; not verified |
| State reply, 38 octets: battery step (0..5, 20 % each), charging (0/1), bass boost (0/1), equaliser preset, nine curve octets, one unknown octet, volume (0..31), voice prompts (0/1), auto power-off choice (0..3: 5, 10, 30, 60 minutes), firmware `NN.NN` (5 ASCII), serial (16 ASCII) | PR; not verified |
| Equaliser presets `0` signature, `1` voice, `2` treble boost, `3` balanced; `0xFE` the custom curve | PR; not verified |
| Curve: nine bands at 80, 150, 300, 600, 1200, 2500, 5000, 9000 and 13000 Hz; octet = gain in tenths of a dB plus 80, range -8.0..+8.0 dB in 0.1 dB steps; `0xFF` first = absent | PR; not verified |
| The curve in the state reply is the custom one, also while a preset is selected; the speaker keeps it | PR; not verified |
| Equaliser write `0x8201` (code octets `01 82`): preset id and nine curve octets; a built-in preset is sent with nine zero octets, the custom preset with its curve | PR (the vendor app's frames); not verified |
| Volume write `0x8801` (code octets `01 88`), one octet 0..31 | PR; not verified |
| The speaker answers each write with a frame under the write's code | PR (it waits for one); content not described |
| Unrequested `0x0901`: one octet, the volume after a button press | PR; not verified |
| A Motion Boom Plus answers `0x0601` in the same layout, with one more octet after it | on the device (state read only; the writes by analogy with the Motion Boom, not verified) |

### Recognition and transport

- Rule 1: the Motion Boom's own service gives `Motion Boom`, directly.
- Rule 2: the Motion Boom Plus's own service (`...7b3129`) gives
  `Motion Boom Plus`, directly; the channel is looked up by that service,
  not by the second one.
- Rule 3, a probe rule: any other service of the vendor's base makes the
  driver a candidate; it is chosen, as `Boom (family)`, only when the
  reply to `0x0601` is in the layout above (`recognise()`: at least 38
  octets, a version `NN.NN` at octet 17 and printable text at 22..37).
- The driver comes before the earbuds driver in the list, so its family
  probe is tried first; the earbuds' family probe (`0x0101`) is the
  second candidate. Each probe is one read; a device that answers neither
  is left without control.

### Request table

| Code | Direction | Payload | Capabilities | Frame |
|------|-----------|---------|--------------|-------|
| `0x0601` | read | none | firmware, serial, battery (one cell with charging), volume, eq_preset, eq_curve | `08 EE 00 00 00 01 06 0A 00 07` |
| `0x8801` | write | one octet, 0..31 | volume | volume 13: `08 EE 00 00 00 01 88 0B 00 0D 97` |
| `0x8201` | write | preset id and nine zero octets, or `0xFE` and the custom curve as last read | eq_preset | preset 1: `08 EE 00 00 00 01 82 14 00 01 00 00 00 00 00 00 00 00 00 8E` |
| `0x8201` | write | `0xFE` and nine curve octets | eq_curve | see the driver test |

Every write is confirmed by reading `0x0601` back. Selecting `custom`
sends the curve the last state reply held (a driver note); without one,
nothing is sent. Setting a curve also selects the custom preset.

### Decoding

A reply that does not hold the version and serial where the layout has
them decodes nothing. Within a reply in the layout, an out-of-range
battery step, volume, preset or curve octet leaves that capability out;
an unknown charging octet leaves the charging state unknown. `explain`
prints bass boost, voice prompts, the auto power-off choice, the unknown
octet and any octets after the layout. A reply longer than the layout
(the Motion Boom Plus sends one octet more) decodes the same; the octets
after it are not reported anywhere else.

### Settings established in the references, not implemented

| Command | Source | Payload |
|---------|--------|---------|
| `0x8A01` bass boost | PR | one octet, on/off; the speaker also reports changes from its button |
| `0x8301` voice prompts | PR | one octet, on/off |
| `0x8401` auto power-off | PR | one octet, the choice 0..3 |
| lights (Boom 2 family) | OpenSCQ30 requests only | not established |

### Commands that change the device and must not be sent

`0x8901` (power off), and pairing, connection and reset codes of any
model.
