# speaker_ctl

Reads settings and state out of the connected speaker over its own control
channel, and changes the settings a driver has a write row for, for the
speakers the firmware has a driver for. Part of the product:
`CONFIG_SPEAKER_CTL=y` in `sdkconfig.defaults`, which also turns on the
stack's Serial Port Profile and SDP client; `CONFIG_SPEAKER_CTL_WRITE` (on
by default) compiles the write rows, without it the build is read-only. The
console diagnostics that print raw frames or list service records (`spk
raw`, `spk listen`, `spk sdp`, the `drv`, `ch` and `uuid` overrides of `spk
info`) and the frame capture behind them come only with
`CONFIG_BRIDGE_DEV_COMMANDS` (the `dev` overlay).

The structure, the sending rule and how the code enforces it, settings and
their results, the console command and the drivers are described in
[`docs/SPEAKER_PROTOCOL.md`](../../docs/SPEAKER_PROTOCOL.md).

| File | Role |
|------|------|
| `include/speaker_ctl.h` | public interface: query, last state, description, value names, settings |
| `include/spk_cap.h` | capabilities, the uniform state, setting descriptions, values and results |
| `spk_driver.h`, `drivers/` | driver interface, the drivers and their list |
| `spk_registry.c` | chooses the driver from the speaker's identity |
| `include/spk_ident.h`, `spk_ident.c` | when an identification that decided nothing is tried again, and the schedule of the automatic queries |
| `spk_link.c` | the only sender: rows of the driver's own table, writes only within their bounds |
| `spk_set.c` | the sequence of one write (read before, write, read-back, result), with the service's channel behind an interface |
| `spk_frame.h`, `spk_frame_mcl.c` | frame types and the "marker, command, length" codec |
| `spk_transport.h`, `spk_tr_rfcomm.c` | transport interface and the serial-port transport |
| `speaker_ctl.c`, `speaker_ctl_priv.h` | the service: lock, session, idle timer, identity |
| `spk_console.c` | the `spk` command and, in development images, the frame capture |
| `spk_sdp.c` | service record listing and identity collection |
| `spk_util.c` | hex output, UUID input |

The files without ESP-IDF headers are built and tested on the host:
`test/host/speaker_ctl`.

A setting may carry flags in its description: `SPK_SET_F_RESTARTS` (the
speaker restarts or drops its links to apply it; a write whose channel then
closes or falls silent ends as `restarting`, not as a failure) and
`SPK_SET_F_CODECS` (it changes the codecs the speaker offers; the service
clears bt_source's codec record of the speaker just before sending it, so
the next link learns them again). The codec-mode capability `hq_codec` is
a choice the driver names; no driver sets it yet (see the protocol
document for what is missing for the first driver).

The status page's Speaker part (`CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL`, on
whenever this component is; `components/web_ui/README.md`) uses only the
public interface: `speaker_ctl_get_state()`, `speaker_ctl_describe()`,
`speaker_ctl_value_name()` and `speaker_ctl_setting()` from the page's
handlers, `speaker_ctl_query()` and `speaker_ctl_set()` from the
application's short-lived worker task (`main/app/app_spk.c`), which also
decides when to query.
