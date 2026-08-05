# Rust Blinky on ARCS SDK

Blinks the on-board LED at 500ms cadence using `arcs::Gpio` and
`arcs::Thread::sleep_ms`. Demonstrates the minimal GPIO + scheduler surface
of the Rust HAL on top of the ARCS SDK.

## Board

- `arcs_evb`: the on-board LED is wired to **`gpiob` pin 9** (PAD_B[9])
  and is active high.
- `venusa_rd_evb`: the red channel (`PA14_LEDR`) of the on-board D134 RGB LED
  is routed through J47 5-6 to TF_D1 (SDIO_DAT1), which the sample drives as
  **`gpiob` pin 13**. The LED is active low.

On `venusa_rd_evb`, remove the TF card and do not enable SDMMC while running
this sample because the RGB LED shares the TF_D1/TF_D2/TF_D3 signals.

## Prerequisites

- Rust toolchain via [rustup](https://rustup.rs). First build auto-installs
  the version locked in `modules/rust/rust-toolchain.toml` (1.83.0) and the
  `riscv32imac-unknown-none-elf` target.

## Build

```sh
bash build.sh -b arcs_evb samples/libraries/rust/blinky
```

## Flash

```sh
../cskburn/build/cskburn/cskburn --reset-strategy cross-coupled \
    -C 6 -b 1500000 0x0 build/rust_blinky.bin
```

(Adjust port/baud as appropriate for your setup.)

## Expected behaviour

- The selected board's LED toggles every 500 ms (visible blink). On
  `venusa_rd_evb`, the red channel is used and low level means ON.
- Serial log shows `blinky:tick:N` every 4 toggles (every 2 s):

```
[I/rust_blinky] === Rust Blinky Starting ===
[I/rust] blinky:tick:0
[I/rust] blinky:tick:4
[I/rust] blinky:tick:8
...
```

If the VenusA LED does not toggle, check that J47 5-6 is installed and confirm
that the TF card and SDMMC are not using the shared signals.
