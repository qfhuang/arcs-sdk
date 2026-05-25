#!/usr/bin/env python3
"""Measure ADB push/pull throughput in uboot recovery mode (CherryUSB)."""

import argparse
import os
import re
import shutil
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

SKILL_DIR = Path(__file__).resolve().parent.parent
REPO_ROOT = SKILL_DIR.parent.parent.parent

DEFAULT_SERIAL_READ_PY = Path.home() / ".agents" / "skills" / "arcs-dev-tools" / "serial_read.py"


def log(msg: str) -> None:
    print(f"[boot-adb-bench] {msg}", flush=True)


def fail(msg: str) -> None:
    print(f"[boot-adb-bench][error] {msg}", file=sys.stderr, flush=True)
    sys.exit(1)


def run(cmd: list[str], timeout: int | None = None, capture: bool = False) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=capture, text=True, timeout=timeout)


def find_serial_port(port_override: str) -> str:
    if port_override:
        return port_override
    import glob
    ports = sorted(glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*"))
    if not ports and sys.platform == "win32":
        import serial.tools.list_ports  # type: ignore[import-untyped]
        ports = [p.device for p in serial.tools.list_ports.comports()]
    if not ports:
        fail("找不到串口（Linux: /dev/ttyACM*，Windows: 需要 pyserial）")
    return ports[0]


def resolve_serial(adb: str, serial: str) -> str:
    if serial:
        return serial
    r = run([adb, "devices"], capture=True, timeout=10)
    devices = [l.split()[0] for l in r.stdout.splitlines()[1:] if "device" in l.split()[1:2]]
    if len(devices) != 1:
        fail(f"请用 --serial 指定设备（当前在线设备数: {len(devices)}）")
    return devices[0]


def parse_adb_stats(output: str) -> tuple[int, float, float] | None:
    match = None
    for line in output.splitlines():
        m = re.search(r"\((\d+) bytes in ([0-9.]+)s\)", line)
        if m:
            match = m
    if match is None:
        return None
    b, s = int(match.group(1)), float(match.group(2))
    return b, s, b / s / (1024 * 1024)


def adb_cmd(adb: str, serial: str, *args: str, timeout: int = 120) -> subprocess.CompletedProcess:
    cmd = [adb] + (["-s", serial] if serial else []) + list(args)
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def do_build(board: str, run_dir: Path) -> None:
    toolchain = os.environ.get("NUCLEI_TOOLCHAIN_PATH", "")
    if not toolchain:
        gcc = shutil.which("riscv64-unknown-elf-gcc")
        if gcc is None:
            fail("找不到 riscv64-unknown-elf-gcc，请设置 NUCLEI_TOOLCHAIN_PATH")
        toolchain = str(Path(gcc).resolve().parent.parent)

    log("编译 recovery_basic...")
    env = {**os.environ, "NUCLEI_TOOLCHAIN_PATH": toolchain}
    r = subprocess.run(
        ["bash", str(REPO_ROOT / "build.sh"), "-C",
         "-S", "samples/subsys/uboot/recovery_basic", f"-DBOARD={board}"],
        env=env, capture_output=True, text=True, timeout=300,
    )
    (run_dir / "build.txt").write_text(r.stdout + r.stderr)
    if r.returncode != 0:
        for line in (r.stdout + r.stderr).splitlines()[-15:]:
            print(line)
        fail("编译失败")
    for line in (r.stdout + r.stderr).splitlines()[-5:]:
        print(line)


def do_burn(serial_port: str, burn_baud: int, run_dir: Path) -> None:
    bin_path = REPO_ROOT / "build" / "boot.bin"
    if not bin_path.exists():
        fail(f"找不到 {bin_path}")
    log(f"烧录 {bin_path.name} -> {serial_port} ...")
    cskburn = str(REPO_ROOT / "tools" / "burn" / "cskburn")
    r = subprocess.run(
        [cskburn, "-C", "arcs", "-s", serial_port, "-b", str(burn_baud), "0x0", str(bin_path)],
        capture_output=True, text=True, timeout=120,
    )
    (run_dir / "burn.txt").write_text(r.stdout + r.stderr)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
        fail("烧录失败")
    log("烧录完成")


def wait_recovery(serial_port: str, run_dir: Path,
                  normal_timeout: int, recovery_timeout: int,
                  serial_read_py: str) -> None:
    serial_log = run_dir / "serial_recovery.txt"
    total = normal_timeout + recovery_timeout
    log(f"等待设备进入 recovery 模式 (timeout={recovery_timeout}s)...")

    log_fh = open(serial_log, "w")
    proc = subprocess.Popen(
        ["python3", serial_read_py, serial_port, "-b", "921600", "-t", str(total)],
        stdout=log_fh, stderr=subprocess.STDOUT,
    )

    deadline = time.time() + total
    try:
        while time.time() < deadline:
            if serial_log.exists() and "boot adb: stage=ready" in serial_log.read_text(errors="replace"):
                log("recovery ADB ready")
                return
            time.sleep(0.5)
        log("警告：串口未观察到 'boot adb: stage=ready'，继续尝试 adb wait-for-device")
    finally:
        proc.terminate()
        proc.wait(timeout=5)
        log_fh.close()


def run_bench_round(adb: str, serial: str, direction: str, target: str,
                    remote: str, payload: Path, run_dir: Path,
                    round_num: int, rounds: int) -> tuple[int, float, float]:
    arrow = "->" if direction == "push" else "<-"
    tag = f"{direction}_{target}_r{round_num}"
    log(f"  {direction} [{target}] round {round_num}/{rounds} {arrow} {remote}")

    if direction == "push":
        r = adb_cmd(adb, serial, "push", str(payload), remote, timeout=120)
    else:
        recv = run_dir / f"{tag}_recv.bin"
        r = adb_cmd(adb, serial, "pull", remote, str(recv), timeout=120)
        recv.unlink(missing_ok=True)

    output = r.stdout + r.stderr
    (run_dir / f"{tag}.txt").write_text(output)

    stats = parse_adb_stats(output)
    if stats is None:
        fail(f"adb {direction} 失败或无法解析: target={target} round={round_num}\n{output}")
    # CherryUSB packet pool needs time to reclaim buffers via TX completion after large transfers
    time.sleep(1)
    return stats


def run_target(adb: str, serial: str, target: str, rounds: int,
               size_mb: int, nand_size_mb: int, nand_addr_hex: str,
               sd_raw_addr_hex: str, payload: Path, nand_payload: Path,
               run_dir: Path) -> list[tuple[str, int, int, float, float]]:
    results = []

    if target == "sd_raw":
        size_hex = format(size_mb * 1024 * 1024, "x")
        remote_push = f"/RAW/SDRAW/{sd_raw_addr_hex}"
        remote_pull = f"/RAW/SDRAW/{sd_raw_addr_hex}/{size_hex}"
        log(f"=== target: sd_raw  (addr=0x{sd_raw_addr_hex}, {size_mb}MiB) ===")
        for r in range(1, rounds + 1):
            b, s, mbps = run_bench_round(adb, serial, "push", target,
                                         remote_push, payload, run_dir, r, rounds)
            results.append((f"push_{target}", r, b, s, mbps))
            log(f"    {mbps:.3f} MB/s  ({b} bytes in {s:.3f}s)")
            b, s, mbps = run_bench_round(adb, serial, "pull", target,
                                         remote_pull, payload, run_dir, r, rounds)
            results.append((f"pull_{target}", r, b, s, mbps))
            log(f"    {mbps:.3f} MB/s  ({b} bytes in {s:.3f}s)")

    elif target == "nand_read":
        size_hex = format(nand_size_mb * 1024 * 1024, "x")
        remote = f"/RAW/NAND/{nand_addr_hex}/{size_hex}"
        log(f"=== target: nand_read  ({remote}, {nand_size_mb}MiB) ===")
        for r in range(1, rounds + 1):
            b, s, mbps = run_bench_round(adb, serial, "pull", target,
                                         remote, nand_payload, run_dir, r, rounds)
            results.append((f"pull_{target}", r, b, s, mbps))
            log(f"    {mbps:.3f} MB/s  ({b} bytes in {s:.3f}s)")

    elif target == "nand_write":
        size_hex = format(nand_size_mb * 1024 * 1024, "x")
        remote = f"/RAW/NAND/{nand_addr_hex}/{size_hex}"
        log(f"=== target: nand_write  ({remote}, {nand_size_mb}MiB) ===")
        log("    警告：写入会擦除该区域，测试后需重新烧录固件！")
        for direction in ("push", "pull"):
            for r in range(1, rounds + 1):
                b, s, mbps = run_bench_round(adb, serial, direction, target,
                                             remote, nand_payload, run_dir, r, rounds)
                results.append((f"{direction}_{target}", r, b, s, mbps))
                log(f"    {mbps:.3f} MB/s  ({b} bytes in {s:.3f}s)")
    else:
        fail(f"未知目标: {target}")

    return results


def summarize(results: list[tuple[str, int, int, float, float]]) -> dict[str, dict]:
    from collections import defaultdict
    groups: dict[str, list[float]] = defaultdict(list)
    for tag, _, _, _, mbps in results:
        groups[tag].append(mbps)
    summary = {}
    for tag, values in groups.items():
        summary[tag] = {
            "rounds": len(values),
            "avg": sum(values) / len(values),
            "min": min(values),
            "max": max(values),
        }
    return summary


def main() -> None:
    p = argparse.ArgumentParser(description="Measure uboot recovery ADB push/pull throughput")
    p.add_argument("--serial", default="")
    p.add_argument("--size-mb", type=int, default=10, help="SD RAW file size MiB")
    p.add_argument("--nand-size-mb", type=int, default=3, help="NAND file size MiB")
    p.add_argument("--rounds", type=int, default=3)
    p.add_argument("--targets", default="sd_raw,nand_read")
    p.add_argument("--nand-addr-hex", default="40000")
    p.add_argument("--sd-raw-addr-hex", default="20000")
    p.add_argument("--out-root", default=str(SKILL_DIR / ".cache" / "boot_adb_bench"))
    p.add_argument("--skip-build", action="store_true")
    p.add_argument("--skip-burn", action="store_true")
    p.add_argument("--port", default="")
    p.add_argument("--board", default="arcs_evb")
    p.add_argument("--burn-baud", type=int, default=3000000)
    p.add_argument("--serial-read-py", default=str(DEFAULT_SERIAL_READ_PY))
    p.add_argument("--normal-timeout", type=int, default=20)
    p.add_argument("--recovery-timeout", type=int, default=30)
    args = p.parse_args()

    adb = os.environ.get("ADB_BIN", "adb")
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    run_dir = Path(args.out_root) / stamp
    run_dir.mkdir(parents=True, exist_ok=True)
    latest = Path(args.out_root) / "latest"
    latest.unlink(missing_ok=True)
    latest.symlink_to(run_dir)

    if not args.skip_build:
        do_build(args.board, run_dir)

    if not args.skip_burn:
        port = find_serial_port(args.port)
        do_burn(port, args.burn_baud, run_dir)
        wait_recovery(port, run_dir, args.normal_timeout, args.recovery_timeout, args.serial_read_py)

    adb_cmd(adb, args.serial or "", "wait-for-device", timeout=30)
    serial = resolve_serial(adb, args.serial or "")
    log(f"设备: {serial}")

    payload = run_dir / "test.bin"
    log(f"生成 {args.size_mb}MiB SD RAW 测试文件")
    payload.write_bytes(b"\x00" * (args.size_mb * 1024 * 1024))

    nand_payload = run_dir / "test_nand.bin"
    log(f"生成 {args.nand_size_mb}MiB NAND 测试文件")
    nand_payload.write_bytes(b"\x00" * (args.nand_size_mb * 1024 * 1024))

    all_results: list[tuple[str, int, int, float, float]] = []
    targets = [t.strip() for t in args.targets.split(",")]
    for target in targets:
        results = run_target(adb, serial, target, args.rounds,
                             args.size_mb, args.nand_size_mb,
                             args.nand_addr_hex, args.sd_raw_addr_hex,
                             payload, nand_payload, run_dir)
        all_results.extend(results)

    with open(run_dir / "results.tsv", "w") as f:
        for tag, r, b, s, mbps in all_results:
            f.write(f"{tag} {r} {b} {s:.6f} {mbps:.3f}\n")

    log("")
    log("========== 结果汇总 ==========")
    summary_lines = [
        f"serial={serial}",
        f"size_mb={args.size_mb}",
        f"nand_size_mb={args.nand_size_mb}",
        f"rounds={args.rounds}",
        f"targets={args.targets}",
        "",
    ]
    for tag, info in summarize(all_results).items():
        line = f"{tag}\trounds={info['rounds']}\tavg={info['avg']:.3f} MB/s\tmin={info['min']:.3f} MB/s\tmax={info['max']:.3f} MB/s"
        summary_lines.append(line)

    summary_text = "\n".join(summary_lines)
    print(summary_text)
    (run_dir / "summary.txt").write_text(summary_text + "\n")
    log(f"产物路径: {run_dir}")


if __name__ == "__main__":
    main()
