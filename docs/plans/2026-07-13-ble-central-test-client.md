# BLE Central Test Client Implementation Plan

> **For Claude:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Add a reusable local-stack BLE client API and an interactive `arcs_evb` central sample that exercises TC-BLE-nRF-001 through TC-BLE-nRF-005.

**Architecture:** `lisa_bluetooth` owns a stable asynchronous BLE client API and a private adapter to the exported stack GATT ABI. The sample receives stack events through a bounded FreeRTOS queue, keeps fixed-size scan/GATT state, and exposes a single `ble` shell command. Pure state, advertising parsing, and request sequencing are separated from hardware code so they can be developed with host-side TDD.

**Tech Stack:** C11, ARCS CMake/Kconfig, LISA Bluetooth, FreeRTOS, Letter Shell, host `cc` tests, `arcs_evb` cross-build and board/serial verification.

---

### Task 1: Define and test the LISA BLE client state contract

**Files:**
- Create: `components/lisa_bluetooth/lisa_ble_client.h`
- Create: `components/lisa_bluetooth/lisa_ble_client_internal.h`
- Create: `components/lisa_bluetooth/lisa_ble_client.c`
- Create: `components/lisa_bluetooth/tests/test_lisa_ble_client.c`

**Step 1: Write the failing API/state tests**

Create a host test that supplies a fake stack operations table and verifies:

```c
static void test_rejects_second_gatt_procedure_while_busy(void)
{
    fake_register_status = 0;
    assert(lisa_ble_client_init(&callbacks, NULL) == 0);
    assert(lisa_ble_client_discover_all(0) == 0);
    assert(lisa_ble_client_read(0, 0x0025) == -EBUSY);
}

static void test_disconnect_clears_pending_procedure(void)
{
    assert(lisa_ble_client_discover_all(0) == 0);
    lisa_ble_client_stack_disconnected(0);
    assert(lisa_ble_client_read(0, 0x0025) == 0);
}

static void test_subscribe_writes_little_endian_cccd(void)
{
    assert(lisa_ble_client_subscribe(0, 0x0025, 0x0026, true) == 0);
    assert(fake_write_handle == 0x0026);
    assert(fake_write_len == 2);
    assert(fake_write_data[0] == 0x01 && fake_write_data[1] == 0x00);
}
```

Also cover invalid handles, invalid connection indices, registration failure,
discover/read/write immediate stack failure, disable subscription (`00 00`),
and callback forwarding.

**Step 2: Run the test and verify RED**

Run:

```sh
cc -std=c11 -Wall -Wextra -Werror \
  -Icomponents/lisa_bluetooth \
  components/lisa_bluetooth/tests/test_lisa_ble_client.c \
  components/lisa_bluetooth/lisa_ble_client.c \
  -o /tmp/test_lisa_ble_client
```

Expected: compilation fails because the new header and implementation do not
exist.

**Step 3: Add the smallest public contract and state implementation**

The public header must use only standard integer/bool types and define:

```c
typedef enum {
    LISA_BLE_UUID_16 = 2,
    LISA_BLE_UUID_32 = 4,
    LISA_BLE_UUID_128 = 16,
} lisa_ble_uuid_type_t;

typedef struct {
    uint8_t type;
    uint8_t value[16];
} lisa_ble_uuid_t;

typedef struct {
    lisa_ble_addr_t addr;
    int8_t rssi;
    uint8_t flags;
    uint8_t length;
    const uint8_t *data;
} lisa_ble_scan_report_t;

typedef struct {
    uint8_t conidx;
    uint16_t interval;
    uint16_t latency;
    uint16_t supervision_timeout;
} lisa_ble_conn_params_t;

typedef struct {
    uint16_t handle;
    uint16_t value_handle;
    uint8_t properties;
    uint8_t kind;
    lisa_ble_uuid_t uuid;
} lisa_ble_gatt_attribute_t;

typedef struct {
    uint16_t start_handle;
    uint16_t end_handle;
    uint8_t primary;
    lisa_ble_uuid_t uuid;
    uint8_t attribute_count;
    const lisa_ble_gatt_attribute_t *attributes;
} lisa_ble_gatt_service_t;
```

Define callbacks for scan report, connection parameters, discovered service,
procedure completion, read result, write completion, and notification. Define
these operations:

```c
int lisa_ble_client_init(const lisa_ble_client_callbacks_t *callbacks,
                         void *user_data);
int lisa_ble_client_deinit(void);
int lisa_ble_client_discover_all(uint8_t conidx);
int lisa_ble_client_read(uint8_t conidx, uint16_t handle);
int lisa_ble_client_write(uint8_t conidx, uint16_t handle,
                          const uint8_t *data, uint16_t length);
int lisa_ble_client_subscribe(uint8_t conidx, uint16_t value_handle,
                              uint16_t cccd_handle, bool enable);
```

The private header defines an operations table for register/unregister,
discover, read, write, event register/unregister, and event confirmation. Keep
one pending operation and a bounded copied write buffer. Return negative errno
values from the LISA layer and preserve the raw stack status in callbacks.

**Step 4: Run the host test and verify GREEN**

Run the compile command from Step 2, then:

```sh
/tmp/test_lisa_ble_client
```

Expected: exit 0 and a summary showing all client state tests passed.

**Step 5: Commit**

```sh
git add components/lisa_bluetooth/lisa_ble_client.h \
  components/lisa_bluetooth/lisa_ble_client_internal.h \
  components/lisa_bluetooth/lisa_ble_client.c \
  components/lisa_bluetooth/tests/test_lisa_ble_client.c
git commit -m "feat(bluetooth): add BLE client state API"
```

### Task 2: Forward GAP scan and connection parameter events

**Files:**
- Modify: `components/lisa_bluetooth/bt_ble_user.c`
- Modify: `components/lisa_bluetooth/lisa_ble_client.c`
- Modify: `components/lisa_bluetooth/tests/test_lisa_ble_client.c`

**Step 1: Add failing callback tests**

Verify that `lisa_ble_client_stack_scan_report()` forwards address type, RSSI,
flags, length, and bytes only while initialized. Verify that
`lisa_ble_client_stack_conn_params()` forwards interval, latency, and timeout.
Verify that disconnect cancels pending state before the application receives
later completions.

**Step 2: Run and verify RED**

Run the Task 1 host test command.

Expected: linker or assertion failure for the new stack event entry points.

**Step 3: Implement minimal forwarding**

Change `bt_stack_ble_adv_report_ind()` to translate `gap_bdaddr_t` into
`lisa_ble_addr_t` and call the internal scan report entry point. Change
`bt_stack_ble_para_update_ind()` to retain the existing log and forward the
negotiated parameters. Call the disconnect cleanup entry point from
`bt_stack_ble_disc_ind()` before notifying the sample callback.

Callbacks must not retain stack-owned payload pointers after returning.

**Step 4: Run and verify GREEN**

Run `/tmp/test_lisa_ble_client` after rebuilding it.

Expected: all callback and state tests pass.

**Step 5: Commit**

```sh
git add components/lisa_bluetooth/bt_ble_user.c \
  components/lisa_bluetooth/lisa_ble_client.c \
  components/lisa_bluetooth/tests/test_lisa_ble_client.c
git commit -m "feat(bluetooth): expose BLE scan and parameter events"
```

### Task 3: Add the local GATT stack adapter and IPC stubs

**Files:**
- Create: `components/lisa_bluetooth/lisa_ble_client_stack_local.c`
- Create: `components/lisa_bluetooth/lisa_ble_client_stack_abi.h`
- Create: `components/lisa_bluetooth/lisa_ble_client_stack_ipc.c`
- Modify: `components/lisa_bluetooth/CMakeLists.txt`
- Modify: `components/lisa_bluetooth/tests/test_lisa_ble_client.c`

**Step 1: Record and verify the stack ABI before coding**

Use the toolchain `ar`, `readelf`, and existing profile client sources to
confirm the 12-pointer `gatt_cli_cb_t` layout, each function signature,
`gatt_svc_att_t`, UUID byte order, and buffer access functions. Cross-check at
least `basc.c` and `disc.c`; do not infer a signature from symbol names alone.

Store only the required private declarations in
`lisa_ble_client_stack_abi.h`, with static assertions for known structure size
and member offsets on RV32.

**Step 2: Add failing adapter translation tests**

Extend the host test with synthetic raw service, characteristic, descriptor,
read, write, and notify callbacks. Verify conversion to LISA-owned types,
operation completion ordering, indication confirmation, write buffer lifetime,
and truncation handling.

**Step 3: Run and verify RED**

Run the Task 1 host test command with the adapter test source included.

Expected: compilation or assertion failure because adapter translation is not
implemented.

**Step 4: Implement the local adapter**

Register once with exported `gatt_user_cli_register`. Wire callbacks for
discover complete, read complete, write complete, write data request, service,
included service, characteristic, descriptor, attribute value, notification/
indication, and service changed. Use exported `ble_gatt_cli_*` calls for
procedures. Confirm every indication with `ble_gatt_cli_att_event_cfm()`.

The IPC source implements every stack operation as `-ENOTSUP`. Select local or
IPC source in `components/lisa_bluetooth/CMakeLists.txt` using the existing
`CONFIG_LISA_BLUETOOTH_BUILD_LOCAL_STACK` and
`CONFIG_LISA_BLUETOOTH_BUILD_IPC_CLIENT` branches.

**Step 5: Run and verify GREEN**

Run all host tests. Then compile a minimal local role sample to catch stack ABI
and link errors:

```sh
./build.sh -C -S samples/bluetooth/ble/peripheral/broadcaster -DBOARD=arcs_evb
```

Expected: tests exit 0 and the existing broadcaster links successfully.

**Step 6: Commit**

```sh
git add components/lisa_bluetooth
git commit -m "feat(bluetooth): add local generic GATT client adapter"
```

### Task 4: Develop the sample's pure parser and state model with TDD

**Files:**
- Create: `samples/bluetooth/ble/central/client/src/ble_test_client_core.h`
- Create: `samples/bluetooth/ble/central/client/src/ble_test_client_core.c`
- Create: `samples/bluetooth/ble/central/client/tests/test_ble_test_client_core.c`

**Step 1: Write failing parser and state tests**

Cover:

- complete and shortened local names, with complete name taking precedence;
- malformed zero-length and overrun AD structures;
- complete/incomplete 16-bit and 128-bit service UUID lists;
- duplicate reports keyed by address plus address type;
- scan response merge and latest RSSI update;
- fixed-capacity truncation flags;
- advertised/discovered UUID match, missing, and extra results;
- READY/SCANNING/CONNECTING/CONNECTED/GATT_BUSY command transitions;
- monitor success only after the full requested duration and immediate failure
  on disconnect.

Use concrete advertisement byte arrays in each test rather than mocking the
parser.

**Step 2: Run and verify RED**

```sh
cc -std=c11 -Wall -Wextra -Werror \
  -Icomponents/lisa_bluetooth \
  -Isamples/bluetooth/ble/central/client/src \
  samples/bluetooth/ble/central/client/tests/test_ble_test_client_core.c \
  samples/bluetooth/ble/central/client/src/ble_test_client_core.c \
  -o /tmp/test_ble_test_client_core
```

Expected: compilation fails because the core files do not exist.

**Step 3: Implement the minimal pure core**

Use fixed arrays and explicit capacities. Parse AD structures as
`length/type/value`, stop safely on an overrun, preserve valid earlier fields,
and copy all retained values. Provide formatting-neutral query functions so
the shell layer owns all logging.

**Step 4: Run and verify GREEN**

Run `/tmp/test_ble_test_client_core`.

Expected: exit 0 with all parser/state tests passed.

**Step 5: Commit**

```sh
git add samples/bluetooth/ble/central/client/src/ble_test_client_core.* \
  samples/bluetooth/ble/central/client/tests/test_ble_test_client_core.c
git commit -m "test(bluetooth): add BLE central sample core"
```

### Task 5: Implement the asynchronous sample and shell commands

**Files:**
- Create: `samples/bluetooth/ble/central/client/src/main.c`
- Create: `samples/bluetooth/ble/central/client/src/ble_test_client.h`
- Create: `samples/bluetooth/ble/central/client/src/ble_test_client.c`
- Create: `samples/bluetooth/ble/central/client/src/ble_test_client_shell.c`
- Modify: `samples/bluetooth/ble/central/client/tests/test_ble_test_client_core.c`

**Step 1: Add failing command transition tests**

Test command argument parsing and dispatch for every approved command. Verify
decimal and `0x` handles, default scan/monitor durations, range errors,
connection by valid cache index, state rejection, and disconnect cleanup.

**Step 2: Run and verify RED**

Run the sample core host test.

Expected: failures for missing command parsing/dispatch behavior.

**Step 3: Implement the event task**

Initialize NVS/RF consistently with the existing broadcaster sample. Register
connection and disconnection callbacks, initialize Bluetooth, then initialize
the client from the BLE enable-complete callback. Create a bounded queue and
worker task before enabling callbacks.

Copy scan reports, service metadata, read values, and notifications into queue
items. Log and drop an event on queue overflow. Use `xTaskGetTickCount()` for
connection elapsed time, connected duration, scan timeout, and monitor timeout.

**Step 4: Implement the shell**

Export one `ble` Letter Shell command and dispatch:

```text
ble scan [seconds]
ble list
ble connect <index|address>
ble services
ble read <handle>
ble notify <value_handle> <cccd_handle> on|off
ble status
ble monitor [seconds]
ble disconnect
```

Print interval in both raw 1.25 ms units and milliseconds, supervision timeout
in raw 10 ms units and milliseconds, and connect time in milliseconds. Print
UUIDs in standard order and read/notify payloads as hex plus printable ASCII.

**Step 5: Run host tests and verify GREEN**

Rebuild and run `/tmp/test_ble_test_client_core`.

Expected: all command and state tests pass.

**Step 6: Commit**

```sh
git add samples/bluetooth/ble/central/client/src \
  samples/bluetooth/ble/central/client/tests
git commit -m "feat(samples): add interactive BLE central client"
```

### Task 6: Add build configuration and documentation

**Files:**
- Create: `samples/bluetooth/ble/central/client/CMakeLists.txt`
- Create: `samples/bluetooth/ble/central/client/Kconfig`
- Create: `samples/bluetooth/ble/central/client/prj.conf`
- Create: `samples/bluetooth/ble/central/client/bt_config.h`
- Create: `samples/bluetooth/ble/central/client/sample.yaml`
- Create: `samples/bluetooth/ble/central/client/src/CMakeLists.txt`
- Create: `samples/bluetooth/ble/central/client/src/arcs_flash_if.c`
- Create: `samples/bluetooth/ble/central/client/src/arcs_flash_if.h`
- Create: `samples/bluetooth/ble/central/client/README.rst`
- Modify: `samples/bluetooth/ble/index_zh.rst`

**Step 1: Add project files matching existing BLE samples**

Base CMake, flash/NVS support, and `bt_config.h` on the broadcaster sample.
Enable `CONFIG_LISA_BLUETOOTH=y`, `CONFIG_LISA_BLUETOOTH_BLE=y`, local role,
Letter Shell, flash IF, and NVS. Keep `BLE_GATT_CLI=1`. Include all new sample
sources in `src/CMakeLists.txt`.

Set:

```yaml
tests:
  samples.bluetooth.ble.central.test_client:
    build_only: true
```

**Step 2: Write the README and index entry**

Document hardware prerequisites, build/flash/serial steps, every command,
expected output fields, and a table mapping TC-BLE-nRF-001 through 005 to the
commands and acceptance evidence. State that TC-006 is a peripheral/netcfg
test and is outside this sample.

**Step 3: Run static consistency checks**

```sh
rg -n '^CONFIG_' samples/bluetooth/ble/central/client/prj.conf
rg -n 'lisa_ble_client_' components/lisa_bluetooth samples/bluetooth/ble/central/client
git diff --check
```

Confirm every CONFIG exists in a Kconfig file, every public function has one
definition for local and IPC builds, every included project header exists, and
the README logs match implementation strings.

**Step 4: Commit**

```sh
git add samples/bluetooth/ble/central/client \
  samples/bluetooth/ble/index_zh.rst
git commit -m "docs(samples): document BLE central test client"
```

### Task 7: Run complete host and cross-build verification

**Files:**
- Modify only files required by failures found in this task.

**Step 1: Run fresh host tests**

Rebuild both test executables with `-Wall -Wextra -Werror`, run them, and record
the number of passed assertions/tests.

**Step 2: Run the clean sample build**

```sh
./build.sh -C -S samples/bluetooth/ble/central/client -DBOARD=arcs_evb -w
```

Expected: exit 0 with no warnings treated as errors.

**Step 3: Check the final diff and configuration**

```sh
git diff --check
git status --short
```

Review the design requirement line by line. Do not claim BLE behavior passed
from build output alone.

**Step 4: Request code review**

Use `requesting-code-review` and address verified findings with a fresh TDD
cycle. Re-run Steps 1-3 after any change.

### Task 8: Perform real `arcs_evb` BLE validation

**Files:**
- Create only a validation log/report path if the repository has an established location; otherwise report evidence in the final response.

**Step 1: Confirm hardware**

Identify the `arcs_evb` serial port and a target BLE peripheral in advertising
mode. Record the peripheral model and expected services. Do not substitute
host simulation for this step.

**Step 2: Flash and capture serial output**

Use the repository-approved ARCS burn command and capture the complete serial
session. Record the exact commands and port.

**Step 3: Execute TC-BLE-nRF-001 through 005**

Run scan/list and record name/RSSI; connect and record elapsed time and
negotiated parameters; discover services and compare advertised/actual UUIDs;
read one readable characteristic; enable one notification and trigger a peer
change; run `ble monitor 300` to completion.

**Step 4: Evaluate evidence**

Report each TC as PASS, FAIL, or NOT RUN. RSSI and expected service checks use
the actual peripheral specification. A missing board, peripheral, readable
attribute, or triggerable notification yields NOT RUN, not PASS.

**Step 5: Final verification**

After any board-found fix, rerun host tests, the clean `arcs_evb` build, and the
affected board scenario. Only then claim implementation completion or test
case success.
