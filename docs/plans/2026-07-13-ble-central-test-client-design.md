# BLE Central Test Client Design

## Goal

Add an interactive BLE central/client sample for `arcs_evb` that supports
TC-BLE-nRF-001 through TC-BLE-nRF-005: scanning and RSSI reporting,
connection timing and parameter reporting, generic GATT discovery, attribute
reads, notification subscription, and a five-minute stability monitor.

TC-BLE-nRF-006 is intentionally excluded because it requires the board to act
as a BLE provisioning peripheral rather than a central. It remains a separate
sample concern.

## Scope

The sample will live at:

`samples/bluetooth/ble/central/client/`

The implementation may extend `components/lisa_bluetooth` with reusable BLE
client APIs. The first version supports only the local Bluetooth stack role.
IPC caller builds expose explicit unsupported stubs instead of silently
accepting operations.

## Architecture

Add a public local-stack BLE client API under `components/lisa_bluetooth` for:

- scan reports and connection parameter events;
- GATT client registration;
- complete service discovery;
- attribute reads and writes;
- notification event registration and confirmation.

The protocol stack exports the required generic GATT symbols but omits the
client callback declarations from the checked-in public headers. A private
adapter in `lisa_bluetooth` will use the callback ABI verified from the stack
library's debug information and translate it into stable LISA-owned types.
The sample itself will not include private stack headers.

Only one GATT procedure may be active at a time. A second request returns a
busy error so asynchronous completions cannot be associated with the wrong
command. Disconnecting clears all procedure and subscription state.

BLE stack callbacks copy bounded event data into a FreeRTOS queue. Parsing,
cache updates, comparisons, and serial output run in an application task so
the Bluetooth task is never blocked by shell or logging work.

## Shell Interface

The sample exports a `ble` shell command with these operations:

- `ble scan [seconds]`: clear the cache and actively scan for 10 seconds by
  default, then stop automatically.
- `ble list`: show index, name, address, address type, latest RSSI, and
  advertised service UUIDs. Advertising and scan-response data from the same
  address are merged.
- `ble connect <index|address>`: find the peer in the scan cache by index or
  display-form MAC address, preserve its public/random address type, then
  connect over LE 1M with a 30-50 ms requested interval,
  zero latency, and a 5-second supervision timeout. Report elapsed connection
  time.
- `ble services`: discover primary and secondary services, characteristics,
  and descriptors. Print UUIDs, handles, and characteristic properties. Also
  report the presence of services `0x180F` and `0x180A` and compare discovered
  services with those advertised by the peer.
- `ble read <handle>`: print status, length, hexadecimal bytes, and printable
  ASCII.
- `ble notify <value_handle> <cccd_handle> on|off`: register or unregister the
  event range and write the notification value to the CCCD. Print received
  notifications and a cumulative count.
- `ble status`: show connection state, elapsed connection time, negotiated
  interval, latency, supervision timeout, connected duration, notification
  count, and last disconnect reason.
- `ble monitor [seconds]`: monitor the connection for 300 seconds by default.
  Report failure immediately on disconnect and success only if the connection
  remains active for the complete interval.
- `ble disconnect`: disconnect and clear GATT state.

Commands validate arguments and the application state. The main state flow is
`READY -> SCANNING -> CONNECTING -> CONNECTED -> GATT_BUSY`. Fixed bounds are
used for devices, services, attributes, and queued payloads. Truncation is
reported explicitly.

## Data Handling

The advertising parser accepts legacy and extended report payloads, validates
each AD structure length, prefers Complete Local Name over Shortened Local
Name, and extracts 16-bit and 128-bit service UUID lists. Malformed fields are
ignored without discarding valid preceding fields.

Device records are keyed by address and address type. Repeated reports update
RSSI and merge names and UUIDs. GATT discovery stores enough service and
attribute metadata to print the database and compare service declarations.

Read and notification payloads are printed as bounded hexadecimal data with an
ASCII rendering where useful. No callback-owned pointer is retained after the
callback returns.

## Error Handling

Every public operation returns a specific status for invalid arguments,
unsupported role, invalid state, busy client, capacity exhaustion, stack
failure, or timeout. Asynchronous failures include the operation, status, and
relevant connection or handle in the serial log.

A failed scan start leaves the application ready. A failed connection returns
to ready with the cached device list intact. A GATT procedure failure returns
to connected state. Disconnect always wins over an in-flight GATT completion
and invalidates that completion.

## Testing

Development follows red-green-refactor. Host-side tests cover:

- valid and malformed advertising TLVs;
- complete-name precedence and device deduplication;
- 16-bit and 128-bit service UUID extraction and comparison;
- command and connection state transitions;
- GATT busy and disconnect cleanup behavior;
- request parameter forwarding and asynchronous callback translation;
- CCCD values for notification enable and disable.

Stack-facing tests use fake operations so error paths and callback sequencing
do not require RF hardware. The complete sample is then built with:

```sh
./build.sh -C -S samples/bluetooth/ble/central/client -DBOARD=arcs_evb
```

The sample is marked `build_only: true` because meaningful scan, RSSI, service,
read, notification, and stability results require an external BLE peripheral.

Real-board validation requires an `arcs_evb`, a serial capture, and a target
BLE device. Validation runs scan/list, connect, services, read, notify, and a
300-second monitor, and records commands plus key logs. RSSI limits and the
presence of `0x180F`/`0x180A` are properties of the target device and test
environment; the sample reports them but does not manufacture a pass result.
If hardware validation is unavailable, the result is reported as unverified
and the BLE test cases are not claimed as passed.

## Documentation

Add a sample README describing prerequisites, build and flash steps, shell
commands, expected logs, and the mapping from TC-BLE-nRF-001 through
TC-BLE-nRF-005. Register it in `samples/bluetooth/ble/index_zh.rst` under a new
central section.
