#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SKILL_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SKILL_DIR/../../.." && pwd)

readonly BUILD_SCRIPT="$REPO_ROOT/build.sh"
readonly BURN_TOOL="$REPO_ROOT/tools/burn/cskburn"
readonly PACKAGE_TOOL="$REPO_ROOT/system/uboot/tools/package_ota.py"
readonly BOOT_SAMPLE="samples/subsys/uboot/recovery_basic"
readonly APP_SAMPLE="samples/subsys/uboot/app_only_trigger"
readonly APP_RES_CONFIG="$REPO_ROOT/$APP_SAMPLE/res/config.json"
readonly DEFAULT_SERIAL="/dev/ttyACM0"
readonly DEFAULT_BOARD="arcs_evb"
readonly DEFAULT_OUT_ROOT="$REPO_ROOT/.cache/uboot_ota_board_verify"
readonly APP_SLOT_BURN_ADDR="0x40000"
readonly APP_LOAD_ADDR="0x30040000"
readonly FLASH_OTA_BURN_ADDR="0x600000"
readonly FLASH_OTA_SRC_ADDR="0x30600000"
readonly BURN_BAUD="3000000"
readonly SERIAL_BAUD="921600"
readonly FIRST_BOOT_CAPTURE_S="70"
readonly POST_RESET_CAPTURE_S="20"

SOURCE="flash"
SERIAL="$DEFAULT_SERIAL"
BOARD="$DEFAULT_BOARD"
OUT_ROOT="$DEFAULT_OUT_ROOT"
RUN_DIR=""
RECOVERY_BUILD_DIR=""
APP_BUILD_DIR=""
RECOVERY_CONF=""
RECOVERY_BOOT_BIN=""
APP_BIN=""
OTA_TXZ=""
FULL_FW_BIN=""
OTA_SIZE_HEX=""
STATUS="FAIL"
REASON="not_started"
SUMMARY_LINES=()

log() {
    printf '[uboot-ota-board-verify] %s\n' "$*"
}

add_summary() {
    SUMMARY_LINES+=("$1")
}

usage() {
    cat <<EOF2
Usage: bash .agents/skills/uboot-ota-board-verify/scripts/run_verify.sh [options]

Options:
  --source flash         OTA source to verify (default: flash; tf is unsupported)
  --serial <path>        Serial port used by cskburn and log capture (default: $DEFAULT_SERIAL)
  --board <board>        Build board (default: $DEFAULT_BOARD)
  --out-root <dir>       Evidence output root (default: $DEFAULT_OUT_ROOT)
  -h, --help             Show this help text
EOF2
}

write_summary() {
    local summary_path

    if [[ -z "$RUN_DIR" ]]; then
        return 0
    fi

    mkdir -p "$RUN_DIR"
    summary_path="$RUN_DIR/summary.txt"

    {
        printf 'status=%s\n' "$STATUS"
        printf 'reason=%s\n' "$REASON"
        printf 'source=%s\n' "$SOURCE"
        printf 'board=%s\n' "$BOARD"
        printf 'serial=%s\n' "$SERIAL"
        printf 'run_dir=%s\n' "$RUN_DIR"
        printf 'recovery_build_dir=%s\n' "$RECOVERY_BUILD_DIR"
        printf 'app_build_dir=%s\n' "$APP_BUILD_DIR"
        printf 'recovery_boot_bin=%s\n' "$RECOVERY_BOOT_BIN"
        printf 'app_bin=%s\n' "$APP_BIN"
        printf 'full_firmware=%s\n' "$FULL_FW_BIN"
        printf 'ota_txz=%s\n' "$OTA_TXZ"
        printf 'ota_size_hex=%s\n' "$OTA_SIZE_HEX"
        printf '\n[checks]\n'
        for line in "${SUMMARY_LINES[@]}"; do
            printf '%s\n' "$line"
        done
    } > "$summary_path"
}

trap write_summary EXIT

fail() {
    REASON="$*"
    log "ERROR: $*"
    exit 1
}

require_command() {
    command -v "$1" >/dev/null 2>&1 || fail "missing required command: $1"
}

require_file() {
    [[ -f "$1" ]] || fail "missing required file: $1"
}

record_command() {
    local name="$1"
    local outfile="$RUN_DIR/${name}.txt"
    local rc

    shift
    log "Running [$name]: $*"

    if (set -o pipefail; "$@" 2>&1 | tee "$outfile"); then
        add_summary "cmd.$name=PASS"
        return 0
    fi

    rc=$?
    add_summary "cmd.$name=FAIL(rc=$rc)"
    return "$rc"
}

parse_args() {
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --source)
                SOURCE="$2"
                shift 2
                ;;
            --serial)
                SERIAL="$2"
                shift 2
                ;;
            --board)
                BOARD="$2"
                shift 2
                ;;
            --out-root)
                OUT_ROOT="$2"
                shift 2
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                usage >&2
                fail "unknown argument: $1"
                ;;
        esac
    done

    case "$SOURCE" in
        flash)
            ;;
        tf)
            fail 'TF source is not implemented by this first-boot Flash OTA verifier'
            ;;
        *)
            usage >&2
            fail '--source must be flash'
            ;;
    esac
}

setup_run_dir() {
    local stamp

    stamp=$(date +%Y%m%d-%H%M%S)
    RUN_DIR="$OUT_ROOT/${stamp}-${SOURCE}-firstboot"
    mkdir -p "$RUN_DIR/build/recovery_basic" "$RUN_DIR/build/app_only_trigger"
    ln -sfn "$RUN_DIR" "$OUT_ROOT/latest"
}

preflight() {
    require_command python3
    require_file "$BUILD_SCRIPT"
    require_file "$BURN_TOOL"
    require_file "$PACKAGE_TOOL"
    require_file "$APP_RES_CONFIG"

    if [[ ! -e "$SERIAL" ]]; then
        fail "serial device not found: $SERIAL"
    fi

    add_summary 'preflight=PASS'
}

write_recovery_config() {
    RECOVERY_CONF="$RUN_DIR/recovery_firstboot_flash.conf"

    cat > "$RECOVERY_CONF" <<EOF2
CONFIG_BOOT_ADB_SYNC=y
CONFIG_BOOT_ADB_SDMMC_RAW=y
CONFIG_BOOT_ADB_SDMMC_FS=y
CONFIG_BOOT_ADB_BACKEND_CHERRYUSB=y
CONFIG_BOOT_OTA_PACKAGE=y
CONFIG_BOOT_OTA_SOURCE_TF=y
CONFIG_BOOT_APP_CORE_CP=y
CONFIG_APPLICATION_ADDRESS=$APP_LOAD_ADDR
EOF2

    add_summary "recovery.config=$RECOVERY_CONF"
}

require_config_line() {
    local file="$1"
    local expected="$2"
    local key="$3"

    if grep -Fxq "$expected" "$file"; then
        add_summary "config.$key=PASS"
        return 0
    fi

    add_summary "config.$key=FAIL"
    fail "missing config line in $file: $expected"
}

build_recovery() {
    RECOVERY_BUILD_DIR="$RUN_DIR/build/recovery_basic"
    RECOVERY_BOOT_BIN="$RECOVERY_BUILD_DIR/boot.bin"

    write_recovery_config
    record_command build_recovery \
        "$BUILD_SCRIPT" -C -S "$BOOT_SAMPLE" -c "$RECOVERY_CONF" \
        -B "$RECOVERY_BUILD_DIR" "-DBOARD=$BOARD" \
        "-DBOOT_STANDALONE_CONFIG_DEFAULT=$RECOVERY_CONF" || \
        fail 'recovery boot build failed'

    require_file "$RECOVERY_BOOT_BIN"
    require_config_line "$RECOVERY_BUILD_DIR/boot/.config" "CONFIG_APPLICATION_ADDRESS=$APP_LOAD_ADDR" 'boot_app_address'
    require_config_line "$RECOVERY_BUILD_DIR/boot/.config" 'CONFIG_BOOT_APP_CORE_CP=y' 'boot_app_core_cp'
    require_config_line "$RECOVERY_BUILD_DIR/boot/.config" 'CONFIG_BOOT_OTA_PACKAGE=y' 'boot_ota_package'
}

build_app() {
    APP_BUILD_DIR="$RUN_DIR/build/app_only_trigger"
    APP_BIN="$APP_BUILD_DIR/uboot_ota_app_only_trigger.bin"

    record_command build_app \
        "$BUILD_SCRIPT" -C -S "$APP_SAMPLE" -B "$APP_BUILD_DIR" "-DBOARD=$BOARD" || \
        fail 'app_only_trigger build failed'

    require_file "$APP_BIN"
    require_config_line "$APP_BUILD_DIR/.config" '# CONFIG_BOOT is not set' 'app_boot_disabled'
    require_config_line "$APP_BUILD_DIR/.config" "CONFIG_MEM_FLASH_BASE=$APP_LOAD_ADDR" 'app_load_address'
    require_config_line "$APP_BUILD_DIR/.config" 'CONFIG_SAMPLE_BOOT_OTA_TRIGGER_FLASH=y' 'app_flash_source'
}

package_ota() {
    OTA_TXZ="$APP_BUILD_DIR/ota.txz"

    record_command package_ota \
        python3 "$PACKAGE_TOOL" --config "$APP_RES_CONFIG" --txz "$OTA_TXZ" || \
        fail 'package_ota.py failed'

    require_file "$OTA_TXZ"
    OTA_SIZE_HEX=$(printf '0x%x' "$(stat -c %s "$OTA_TXZ")")
    add_summary "ota.size=$OTA_SIZE_HEX"
}

verify_flash_package_size() {
    local configured
    local configured_lower

    configured=$(awk -F= '/^CONFIG_SAMPLE_BOOT_OTA_FLASH_PACKAGE_SIZE=/{print $2}' "$APP_BUILD_DIR/.config")
    configured_lower=$(printf '%s' "$configured" | tr 'A-F' 'a-f')

    if [[ -z "$configured" ]]; then
        fail 'missing CONFIG_SAMPLE_BOOT_OTA_FLASH_PACKAGE_SIZE in app config'
    fi

    if [[ "$configured_lower" != "$OTA_SIZE_HEX" ]]; then
        add_summary "flash.package_size=FAIL(config=$configured actual=$OTA_SIZE_HEX)"
        fail "flash package size mismatch: config=$configured actual=$OTA_SIZE_HEX"
    fi

    add_summary "flash.package_size=PASS($OTA_SIZE_HEX)"
}

merge_full_firmware() {
    FULL_FW_BIN="$RUN_DIR/uboot_ota_app_only_trigger_full.bin"

    python3 - "$RECOVERY_BOOT_BIN" "$APP_BIN" "$FULL_FW_BIN" \
        "$APP_SLOT_BURN_ADDR" "$APP_LOAD_ADDR" <<'PY'
from pathlib import Path
import struct
import sys

boot_path, app_path, out_path, slot_text, load_text = sys.argv[1:6]
slot_size = int(slot_text, 0)
expected_load = int(load_text, 0)
boot = Path(boot_path).read_bytes()
app = Path(app_path).read_bytes()

if len(boot) > slot_size:
    raise SystemExit(f"boot image too large: {len(boot)} > {slot_size}")

header = app[0x140:0x180]
if header[:2] != b"Hr":
    raise SystemExit("app image header magic not found at 0x140")

load_addr = struct.unpack_from("<I", header, 8)[0]
if load_addr != expected_load:
    raise SystemExit(f"app load address mismatch: 0x{load_addr:08x} != 0x{expected_load:08x}")

full = boot + (b"\xff" * (slot_size - len(boot))) + app
Path(out_path).write_bytes(full)
print(f"boot_size={len(boot)} slot_size=0x{slot_size:x}")
print(f"app_size={len(app)} full_size={len(full)}")
print(f"app_load_addr=0x{load_addr:08x}")
PY

    require_file "$FULL_FW_BIN"
    add_summary "full_firmware=PASS($FULL_FW_BIN)"
}

capture_serial_bytes() {
    local outfile="$1"
    local timeout_s="$2"

    python3 - "$SERIAL" "$SERIAL_BAUD" "$timeout_s" "$outfile" <<'PY'
import fcntl
import os
import select
import struct
import sys
import termios
import time

port, baud_text, timeout_text, out_path = sys.argv[1:5]
baudrate = int(baud_text)
timeout_s = float(timeout_text)
TIOCMBIC = 0x5417
TIOCM_DTR = 0x002
TIOCM_RTS = 0x004
BAUD_MAP = {
    115200: termios.B115200,
    460800: termios.B460800,
    921600: termios.B921600,
    3000000: termios.B3000000,
}

fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
try:
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0
    attrs[1] = 0
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0
    attrs[4] = BAUD_MAP[baudrate]
    attrs[5] = BAUD_MAP[baudrate]
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    termios.tcflush(fd, termios.TCIOFLUSH)
    fcntl.ioctl(fd, TIOCMBIC, struct.pack("I", TIOCM_DTR | TIOCM_RTS))

    end = time.monotonic() + timeout_s
    with open(out_path, "wb") as output:
        while time.monotonic() < end:
            readable, _, _ = select.select([fd], [], [], 0.5)
            if not readable:
                continue
            data = os.read(fd, 4096)
            if data:
                sys.stdout.buffer.write(data)
                sys.stdout.buffer.flush()
                output.write(data)
                output.flush()
finally:
    os.close(fd)
PY
}

burn_full_firmware_and_capture() {
    local burn_log="$RUN_DIR/burn_full_firmware_and_ota.txt"
    local serial_log="$RUN_DIR/serial_first_boot_full_firmware.txt"

    python3 - "$SERIAL" "$BURN_TOOL" "$BURN_BAUD" \
        "$FULL_FW_BIN" "$OTA_TXZ" "$FLASH_OTA_BURN_ADDR" "$SERIAL_BAUD" \
        "$FIRST_BOOT_CAPTURE_S" "$burn_log" "$serial_log" <<'PY'
import fcntl
import os
import select
import struct
import subprocess
import sys
import termios
import time

(
    serial,
    burn_tool,
    burn_baud,
    full_fw,
    ota_txz,
    ota_addr,
    serial_baud,
    capture_s,
    burn_log,
    serial_log,
) = sys.argv[1:11]

cmd = [
    burn_tool,
    "-C", "arcs",
    "-s", serial,
    "-b", burn_baud,
    "--verify-all",
    "0x0", full_fw,
    ota_addr, ota_txz,
]
print("BURN_CMD:", " ".join(cmd), flush=True)
with open(burn_log, "wb") as output:
    process = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert process.stdout is not None
    for line in iter(process.stdout.readline, b""):
        sys.stdout.buffer.write(line)
        sys.stdout.buffer.flush()
        output.write(line)
        output.flush()
    rc = process.wait()
if rc != 0:
    raise SystemExit(rc)

TIOCMBIC = 0x5417
TIOCM_DTR = 0x002
TIOCM_RTS = 0x004
BAUD_MAP = {921600: termios.B921600, 3000000: termios.B3000000}
fd = os.open(serial, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
try:
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0
    attrs[1] = 0
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0
    attrs[4] = BAUD_MAP[int(serial_baud)]
    attrs[5] = BAUD_MAP[int(serial_baud)]
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    termios.tcflush(fd, termios.TCIOFLUSH)
    fcntl.ioctl(fd, TIOCMBIC, struct.pack("I", TIOCM_DTR | TIOCM_RTS))

    print(f"SERIAL_CAPTURE: {capture_s}s", flush=True)
    end = time.monotonic() + float(capture_s)
    with open(serial_log, "wb") as output:
        while time.monotonic() < end:
            readable, _, _ = select.select([fd], [], [], 0.5)
            if not readable:
                continue
            data = os.read(fd, 4096)
            if data:
                sys.stdout.buffer.write(data)
                sys.stdout.buffer.flush()
                output.write(data)
                output.flush()
finally:
    os.close(fd)
PY

    add_summary 'burn.full_firmware_and_ota=PASS'
    add_summary "serial.first_boot=$serial_log"
}

require_marker() {
    local file="$1"
    local marker="$2"
    local key="$3"

    if python3 - "$file" "$marker" <<'PY'
from pathlib import Path
import sys

data = Path(sys.argv[1]).read_bytes()
marker = sys.argv[2].encode("utf-8")
sys.exit(0 if marker in data else 1)
PY
    then
        add_summary "marker.$key=PASS"
        return 0
    fi

    add_summary "marker.$key=FAIL"
    fail "missing marker [$marker] in $file"
}

verify_first_boot_flow() {
    local serial_log="$RUN_DIR/serial_first_boot_full_firmware.txt"

    require_marker "$serial_log" 'APP-only OTA trigger sample running' 'app_running'
    require_marker "$serial_log" 'APP-only OTA source: flash' 'app_flash_source'
    require_marker "$serial_log" 'APP-only OTA request saved, rebooting' 'app_request_saved'
    require_marker "$serial_log" 'boot running...' 'boot_running'
    require_marker "$serial_log" 'ota: txz update start' 'boot_ota_start'
    require_marker "$serial_log" "ota: src=$FLASH_OTA_SRC_ADDR size=$OTA_SIZE_HEX" 'boot_ota_src'
    require_marker "$serial_log" 'ota: txz update success' 'boot_ota_success'
    require_marker "$serial_log" 'ota: lifecycle updated, reboot' 'boot_lifecycle_reboot'
    require_marker "$serial_log" 'APP-only OTA upgraded firmware running' 'upgraded_fw_first_flow'
}

verify_post_upgrade_reset() {
    local serial_log="$RUN_DIR/serial_post_upgrade_reset.txt"

    record_command reset_chip_id \
        "$BURN_TOOL" -C arcs -s "$SERIAL" -b "$BURN_BAUD" --chip-id || \
        fail 'chip-id reset failed'

    capture_serial_bytes "$serial_log" "$POST_RESET_CAPTURE_S"
    add_summary "serial.post_upgrade_reset=$serial_log"
    require_marker "$serial_log" 'APP-only OTA upgraded firmware running' 'upgraded_fw_after_reset'
}

main() {
    parse_args "$@"
    setup_run_dir
    preflight
    build_recovery
    build_app
    package_ota
    verify_flash_package_size
    merge_full_firmware
    burn_full_firmware_and_capture
    verify_first_boot_flow
    verify_post_upgrade_reset

    STATUS='PASS'
    REASON='verification completed'
    log "PASS: Flash OTA first-boot verification completed. Summary: $RUN_DIR/summary.txt"
}

main "$@"
