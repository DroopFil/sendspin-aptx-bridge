# Coexistence policy

The ESP32 has one radio for Wi-Fi and Bluetooth. The coexistence library
divides its time between them by a scheme table; its own streaming table
gives each side a fixed share of every beacon interval, which carries the
lighter codecs beside the Sendspin stream but not every level of LDAC. The
policy decides per audio stream whether the library's table carries it,
installs an own table (one Wi-Fi window per several beacon intervals) for
the streams that need one, and lowers the LDAC level where neither is
enough. This file describes the model the product build runs; the source
files say how each part is built.

## The product configuration

`CONFIG_BRIDGE_COEX_POLICY` with `_TABLE`, `_LEAD`, `_TCPIP_PRIO` and
`_TICKTOCK` on; no test switches, no trace. The setting `coex`
(`auto` or `stock`) is the only thing a user changes.

## Life of a stream

States (`st=` in the `CX` line):

- `idle`: no audio stream; the library's table.
- `settle`: a stream started, resumed after a suspend, or a console hold
  ended. The library's table, at the best level the library's table
  carries (reason `settle`), for at least `CXP_SETTLE_S` seconds and until
  the server's catch-up after the start is over, at most
  `CXP_SETTLE_MAX_S`; never within `CXP_ASSOC_WAIT_S` of a new address.
  At its end the decision below is taken (rule `settle`) and kept for the
  whole stream.
- `stock` or `window`: the decision is in force, on the library's table or
  on an own table.
- `suspend`: a second Bluetooth link, or the library on another table
  (paging, inquiry) for more than `CXP_OTHER_TABLE_S`: the library's table
  at the level it carries (reason `busy`); `settle` again afterwards (rules
  `suspend`, `resume`).
- `hold`: after a failed behaviour check: the library's table for
  `CXP_HOLD_S`, then, in the first second without failing or stressed
  Wi-Fi, the decision again (rule `hold-end`), never above a level the
  drop guard holds.
- `off`: the setting `coex stock` (reason `off`) or a failed guard
  (reason `guard`).

The end of the stream, a link that goes down, a lost Wi-Fi association
and the setting `stock` remove an own table at once.

## The decision at 44.1 and 48 kHz

The levels are walked from the best the user's setting and the link allow
(`mtu` when the link's ceiling is below the setting) down to the worst;
the first that fits is taken:

1. the library's table, when this stream has already run the level on it
   cleanly for `CXP_STOCK_HELD_S`, or when the arithmetic says it fits:
   Bluetooth's need (packets per second over the link's capacity) plus
   its reserve lies within the library's Bluetooth share, and one beacon
   interval's frames fit the library's Wi-Fi phase;
2. otherwise an own table: every period of 1 to 4 beacon intervals is a
   candidate unless one period's audio does not fit the TCP receive window
   (`wnd`), the access point's burst (`backlog`), the longest Bluetooth
   pause (`gap`), the air left beside Bluetooth (`budget`), or the share of
   DTIM beacons the station must see (`cover`); among the candidates the
   one with the most room above its Wi-Fi need wins, then the better DTIM
   cover, then the shorter period. Its window starts at the largest share
   Bluetooth's reserve leaves;
3. otherwise the next lower level (reason `link` when the link's capacity
   is the limit, `wifi` when the Wi-Fi stream's need is).

A link on which the bridge is not master is limited to SQ on the
library's table (reason `role`). Without a Wi-Fi association the
library's table, no limit.

Nothing changes the decision during the stream, with one exception: once
per stream, when the measured burst shape of the access point (frames per
second in a burst, delay to the first frame) makes the period in force
fail its candidate check, the decision is taken again from the level in
force (rule `next-period` or `level-down`, reason `wifi`); it never goes
to a better level.

What a stream shows still feeds later decisions: seconds on the
library's table with Bluetooth not short and Wi-Fi neither stressed nor
failing make the level count as carried by it (point 1 above); Bluetooth
short on it for `CXP_AT_LIMIT_S` in a row withdraws that; the link's
capacity is measured from seconds in which the sender's queue stays full;
and the speaker's record keeps the capacity, the level held and how often
the top level failed, for the next stream's decision.

## Above 48 kHz with LDAC: the proven table

For a link whose sample rate is above 48 kHz, with an own table allowed,
the arithmetic does not decide: the library's table does not carry such
a stream under the Wi-Fi traffic it brings, and the candidates sized from
assumed bounds miss the table that carries both sides. Only the stream's
own evidence keeps the library's table; otherwise one candidate is
offered, period `CXP_PROVEN_N` with a Wi-Fi window of `CXP_PROVEN_PCT`
percent (the other periods show `proven` as the reason they are not
candidates). A level is admitted when its Bluetooth need fits the rest of
the air; otherwise the next lower level is tried on the same table.

While this table is in force (and not under a console hold), five more
mechanisms act:

- **The valve** (`coex_policy_valve.h`) follows the audio the device
  holds ahead of playback, which the Sendspin player reports once a
  second. Its states (`vlv=` in the `CX` line):
  - `heavy`: the link streams but no audio is due yet (a pause, or the
    start lead of a start or a track change): Wi-Fi `CXP_VALVE_HEAVY_PCT`
    percent of the period at the link's lowest level, so that the server's
    send-ahead arrives while Bluetooth carries only silence (rule
    `valve-heavy`);
  - `start` and `fall`: a stream (re)started, or the held audio fell below
    its low mark or dropped fast: the wide window `CXP_VALVE_PCT` at SQ
    (rule `valve-wide`, reason `settle`), until the held audio has
    reached the level the server keeps and stopped growing;
  - `steady`: caught up: the proven window and the decision's level
    (rule `valve-narrow`);
  - `idle`: no stream.
  The valve acts only when the player reports what it holds, which needs
  the modified time-sync task of the Sendspin player
  (`CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE`, on in the product); without it
  the decision stays as it is. `coex valve` shows its state.
- **The tight state** (`coex_policy_tight.h`) watches the stack's send
  queue: at the top level the Bluetooth part of the period is nearly all
  used, so a short rise in the link's retransmissions fills the queue.
  While the valve is steady, the first refusal of the queue in a second
  narrows the Wi-Fi window to `CXP_TIGHT_PCT` percent on the same period
  within that second, the level unchanged (rule `tight-in`). It returns
  to the proven share after a few seconds without a refusal, at once when
  the valve leaves its steady state (the receive side comes first), and
  after a bounded time in a row, followed by a rest of the same length at
  the proven share (rule `tight-out`). `tgt=` in the `CX` line, `coex
  tight`.
- **The drop guard** (`coex_policy_dropg.h`) watches the sending side:
  while the valve is steady at the top level, outside the first seconds
  of a stream, drops of the Bluetooth sender in several consecutive
  seconds lower the level by one (rule `drop-fall`, reason `drops`); it
  returns after its hold and a quiet time (rule `drop-return`). A fall
  soon after a return doubles the next hold. A guard fall does not count
  as a failure of the level for the stream or the speaker's record.
  `dg=` in the `CX` line, `coex dropg`.
- **Tick-tock** (`coex_policy_tt.h`, `CONFIG_BRIDGE_COEX_POLICY_TICKTOCK`):
  the encoder sends packets it prepared before each Wi-Fi window and
  prepares none inside it, the decoder's hand-off waits until the window
  has closed, and the network task runs on core 1 meanwhile, so that the
  processor serves the reception while the window is open. `coex
  ticktock`, `TT` line.
- **The start lead**: the player asks the server for a longer start lead
  (`sendspin startlead`), so that a start or a track change has audio in
  hand before the narrow window has to carry it. Lowered once a stream
  runs on another decision; kept between streams of the same link.

While any own table is in force, the Wi-Fi library's phase-end lead is
shortened (`CONFIG_BRIDGE_COEX_POLICY_LEAD`, after checking its layout)
and lwIP's network task runs at priority 22 while it is on core 0
(`CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO`, `tcpip=` in the `CX` line), so
that a period's burst is acknowledged before the window closes.

## Guards

The radio part (`coex_policy_radio.c`) is the only file that touches the
closed libraries, and it is compiled only when their archives are the ones
`tools/ci/idf-libs.sha256` records. At run time a start-up self-check, a
read-back of every installation, a behaviour check after it (the scheme
restarts at the period written, and Bluetooth gets what the table should
give it) and a once-a-second watch of the table pointer each end on the
library's table when they fail, for the stream or for the boot (reason
`guard`).

### Moving the ESP-IDF pin

What the radio part relies on holds for the recorded archives only, so
`tools/ci/idf-libs.sha256` changes together with `tools/ci/idf-version`,
and only after these steps passed on the new commit:

1. Read every symbol, offset and function listed in `coex_policy_libs.h`
   again in the new archives (nm, objdump). A changed layout is a change
   of `coex_policy_radio.c` and of the self-check's expected values,
   reviewed like code.
2. Regenerate the table list of `coex_policy_tables.h` from the new
   `libcoexist.a`.
3. Build the product and check that every wrapped symbol is reached
   only through its wrapper: `tools/wrap_check.py --objdump
   xtensa-esp32-elf-objdump <elf> <symbol>...` with the symbols of the
   `--wrap` list in `CMakeLists.txt` (`tools/ci/build-firmware.sh` only
   checks that each wrapper is linked). The callers listed at the top of
   `coex_policy_radio.c` must still be the only ones in the new tree: a
   call from inside the defining object file would pass the wrapper by.
4. The network options the product configuration sets still exist with
   the same meaning and ranges.
5. The Bluetooth and Sendspin log lines the counters match are still
   printed (`tools/ci/check-logtap-strings.sh`).
6. On a board, with the `coextest` overlay: the self-check passes, each
   forced guard failure (`coex force`) ends on the library's table, and
   `coex hold` installs, reads back and restores a table.
7. On a board, the product image: a stream at the top LDAC level holds
   the level it held on the previous pin.

Then record the new hashes and the coexistence library's version string
in the hash file, in the same change as the pin.

## What the status shows

- `lim=<level>/<reason>`: `mtu` (the link's ceiling), `role`, `link`,
  `wifi`, `settle` (a stream start, or the valve's wide or heavy state),
  `hold`, `busy` (suspend), `guard`, `off`, `drops` (the drop guard).
- `rule=`: the last rule: `settle`, `hold-end`, `suspend`, `resume`,
  `next-period` and `level-down` of the once-per-stream check,
  `valve-wide`, `valve-narrow`, `valve-heavy`, `tight-in`, `tight-out`,
  `drop-fall`, `drop-return`;
  `stock-bad*` counts a second of failing or stressed Wi-Fi on the
  library's table and changes nothing (the `*` marks a rule counted only).

## Not part of the product

- **Test switches** (`CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS`, overlay
  `coextest`): a forced guard failure, a new self-check, a forced level
  with `coex hold`.
- **The trace** (`CONFIG_BRIDGE_COEX_POLICY_TRACE`): the `CXT` and `CXE`
  lines that `tools/coex_replay.py` replays on the host.
- **Development switches** (`CONFIG_BRIDGE_DEV_COMMANDS`, overlay `dev`):
  `coex valve`, `coex dropg` and `coex tight` with arguments, `coex
  ticktock on|off|auto`.

## Files

- `coex_policy_logic.h` and the files listed in `coex_policy_logic.cmake`,
  `coex_policy_valve.c/.h`, `coex_policy_dropg.h`, `coex_policy_tight.h`,
  `coex_policy_ttl.c`:
  pure logic, tested on the host (`test/host/coex_policy`). The logic's
  files: `coex_policy_logic.c` (the once-per-second tick, the settling,
  the check of the burst shape, the end of a hold, the valve, the tight
  state and the drop guard), `coex_policy_names.c` (names),
  `coex_policy_decide.c` (budget and decision), `coex_policy_est.c`
  (capacity and rate estimates), `coex_policy_check.c` (table image and
  checks), `coex_policy_tap.c` (receive tap and TCP tracker, called for
  every received frame), `coex_policy_class.c` (classification),
  `coex_policy_sm.c` (record and state machine); what they share is in
  `coex_policy_logic_int.h`;
- `coex_policy_params.h`: every parameter with what it bounds;
- `coex_policy_core.c/.h`: the glue between events, logic and radio, also
  tested on the host;
- `coex_policy_radio.c` / `coex_policy_radio_none.c`: the radio part and
  its stand-in for archives that are not the verified ones;
- `coex_policy_tt.c/.h`: tick-tock;
- `coex_policy_text.c`, `coex_policy_show.c`, `coex_policy_trace.c`: the
  lines the readers print;
- `coex_policy.c`: the task, the events, the setting, the console command
  `coex` and the status field; `include/coex_policy.h`: the application's
  interface.
