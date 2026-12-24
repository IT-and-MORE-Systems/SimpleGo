# The SimpleGo core as a component

The protocol core (`components/simplego_core`) is an ESP-IDF component an
App repository can build against without copying files and without a
checkout of this repository: the ESP-IDF component manager fetches it from
git, pinned to a commit or a tag.

Core version: **0.6.0-beta** (`SIMPLEGO_CORE_VERSION` in
`include/simplego_core.h`, `version` in `idf_component.yml`).

## How an App repository pulls it

The core needs four components of this repository next to it: `wolfssl`
(TLS 1.3; wolfSSL itself is a git submodule, which the component manager
fetches with it), `zstd`, `sntrup761` and `sg_mem`. Pull all five from the
same commit, in the App's `main/idf_component.yml`:

```yaml
dependencies:
  simplego_core:
    git: https://github.com/IT-and-MORE-Systems/simplego-phone.git
    path: components/simplego_core
    version: <commit or tag>
  wolfssl:
    git: https://github.com/IT-and-MORE-Systems/simplego-phone.git
    path: components/wolfssl
    version: <the same commit or tag>
  zstd:
    git: https://github.com/IT-and-MORE-Systems/simplego-phone.git
    path: components/zstd
    version: <the same commit or tag>
  sntrup761:
    git: https://github.com/IT-and-MORE-Systems/simplego-phone.git
    path: components/sntrup761
    version: <the same commit or tag>
  sg_mem:
    git: https://github.com/IT-and-MORE-Systems/simplego-phone.git
    path: components/sg_mem
    version: <the same commit or tag>
```

- Keep the dependency names as written (no namespace): the core finds its
  neighbours by these names (`REQUIRES wolfssl zstd sntrup761 sg_mem`).
- Use one commit (or tag) for all five. A different commit per component
  is not supported.
- `idf.py reconfigure` writes the resolved commits into the App's
  `dependencies.lock`; commit that file. The core's own dependencies
  (`espressif/libsodium` 1.0.22 or newer, and `espressif/cjson` on
  ESP-IDF 6) come from the registry by its manifest.
- A local clone works the same way with a `file://` URL (that is how the
  build below was checked).

## ESP-IDF versions and targets

| | |
|---|---|
| ESP-IDF | 5.5 (5.5.6 tested) and 6.x (6.1.1 tested) |
| Targets | ESP32-S3 (used by SimpleGo Track) and ESP32-P4 (JC4880 board); other targets are not built or tested |
| PSRAM | required: the core keeps its larger state in PSRAM (`MALLOC_CAP_SPIRAM`) |

## What the App provides

- **Platform** (`include/sg_platform.h`): an `sg_platform_t` handed to
  `simplego_core_set_platform()` before `simplego_core_init()`: SD card
  mount and lock, `network_up()`, and, for a Tor device,
  `transport_mode_changed()`. A NULL member keeps the documented default.
- **Storage**: the default NVS partition, initialised (plain or encrypted)
  before `simplego_core_load()`; the core keeps its state in the namespace
  `simplego` and the profiles' sealed records in `sg_rec`. With an SD card
  (mounted at `/sdcard` through the platform) the chat history lives under
  `/sdcard/simplego/`.
- **Entropy** (`include/sg_entropy.h`): the core owns the pool and its
  health tests; the App does not install another source. On an ESP32-S3
  the App calls `smp_entropy_rf_starting()` and `smp_entropy_rf_started()`
  around its Wi-Fi start (the ESP32-P4's radio is on another chip and does
  not).
- **Network**: the App brings the network up and reports it through
  `network_up()`; the core opens every relay connection itself through its
  transport (`include/sg_transport.h`). With a Tor transport, a relay
  whose onion host is known (from its address, or from the preset list by
  its key hash) is reached by that host only.
- **Start order**: `simplego_core_init()`, NVS, `sg_profile_boot()` (and
  the unlock), `simplego_core_load()`, the event handler,
  `simplego_core_mount_storage()`, `simplego_core_run()` on a task with an
  internal RAM stack (see the START section of `simplego_core.h`).
- **Configuration**: the core's Kconfig menu "SimpleGo core". Test options
  (`SIMPLEGO_TEST_*`) stay off in an App's release build.

## What the App must not do

- Use anything from `private_include/` or call into the core's tasks: the
  public headers in `include/` are the API.
- Install its own libsodium random source, wolfSSL RNG or a second copy of
  SMP, the ratchet or TLS: there is one core per firmware.
- Write the core's NVS namespaces (`simplego`, `sg_rec`) or its files under
  `/sdcard/simplego/`.
- Log what the core hands it: message texts, App payloads, keys, links,
  addresses. The core itself logs none of them.
- Send or expect payloads larger than the limits below: they are refused,
  never cut.

## The home relay and the connection checks (0.6.0-beta)

A unit uses its own relay (a fleet relay) through
`simplego_core_set_home_relay("smp://KEYHASH@host[:port]")` after
`simplego_core_load()`: before `simplego_core_run()` on a unit without
contacts its queues are created there; later the result says whether it
applies from the next start or moves the contacts' queues by rotation.
Every refusal has its own `sg_home_relay_result_t`. The core's test relay
option (`CONFIG_SIMPLEGO_TEST_RELAY`) is not needed for it.

`simplego_core_set_keepalive()` sets when the core checks an idle
connection: the SMP PING (a 16 KB block each way) only after `ping_idle_s`
without traffic on the home relay connection, and the TCP keep-alive of
every direct connection (idle, interval, count; about 40 bytes a probe).
Defaults (Kconfig): PING 30 s, TCP 30/15/4. A unit that parks sets a long
PING (its heartbeat) and a TCP idle time just below its carrier's NAT
timeout; a dead path is found `tcp_idle_s + tcp_cnt * tcp_intvl_s` after
the last received segment. Values out of range are refused, never
clamped; they live in RAM, so the App sets them after every start.

## Limits an App can rely on (0.5.0-beta)

| | bytes | |
|---|---|---|
| `SG_CHAT_BODY_MAX` | 13380 | one chat message body; fits the post-quantum ratchet's message (13573) |
| `SG_TEXT_MAX` | 12000 | one text message, counted as sent (UTF-8 after JSON escaping, `simplego_core_text_cost()`) |
| `SG_APP_PAYLOAD_MAX` | 9885 | one App payload (`sg_app_payload.h`), sent |
| `SG_APP_PAYLOAD_RX_MAX` | 12288 | one App payload, received |

App payloads (`include/sg_app_payload.h`): an App registers a route for
its catalog ID (on the Phone through the App host's payload hook), sends
with `sg_app_payload_send()` and receives through its route only. On the
wire a payload is a chat message of content type `simplego.app` with the
App ID and the bytes in base64; a simplex-chat bot reads them from
`chatItem.content.msgContent` (`app`, `data`).

## The check of this build

`D:\SimpleGo\build\27-ext\coretest` (outside the repository, not committed)
is a minimal ESP-IDF project with only the manifest above (a `file://` URL
of this repository and one commit) and a `main.c` that calls the public
API. It was built for `esp32s3` (ESP-IDF 5.5.6) and `esp32p4` (ESP-IDF
6.1.1); see the Phone 27 report for the commit and the results.
