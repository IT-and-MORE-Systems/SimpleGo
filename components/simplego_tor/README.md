# SimpleGo Native Tor: SG-TOR-002 foundation

Baseline: `c7fcc579123d780fe0f25b75feaafa90f5ba9a1b` (`feat/transport-api-v1`).
Status: development scaffold only; no Tor protocol or networking implemented.

This component supplies an immutable `sg_transport_t` table for compile and
integration checks. Every valid open returns `SG_STREAM_NOT_READY`; status
always reports `OFF`. No stream is allocated, and no socket, DNS, entropy,
clock, storage, or crypto call is made. Do not register the stub in a production
image or display it as an active Tor connection. No core or device source is
changed. The dependency is limited to the public core declarations.

## Host checks

From the repository root:

```sh
sh components/simplego_tor/tests/run_host.sh
```

The optional argument sets the path to the API v1 header directory. The script
was tested on Ubuntu with GCC, G++ and GNU nm. It rejects undefined symbols
other than `memcpy` and `memset` in the host stub object. The C11 test checks
failure results, cleared stream pointers, zero-length I/O and OFF status. The
C++17 test links a consumer against the C object.

The [engineering status report](../../docs/native-tor-status.md) records the
ESP32-P4 component build and the host network syscall trace for this revision.

## Outstanding work

- Firmware integration, device execution and memory measurements.
- Evaluate existing maintained Tor implementations and their dependencies,
  licensing, platform support, and security review history.
- Coordinate actual lifecycle and backend integration only after evaluation and
  the core-side API implementation are available.
- Production readiness is not established by this scaffold.
