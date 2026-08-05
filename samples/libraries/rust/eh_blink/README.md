# Rust embedded-hal Blink Demo

Proves the R1 `embedded-hal` trait layer + `#[arcs::main]` proc-macro:

- `blink_n` is **generic** over any `embedded_hal::digital::OutputPin` +
  `DelayNs` — it has no ARCS-specific types in its signature.
- `main` (via `#[arcs::main]`) wires it to the real LED through
  `arcs::GpioPin` and `arcs::Delay`.

## Board

- `arcs_evb`: LED on `gpiob:9`, active high.
- `venusa_rd_evb`: red channel (`PA14_LEDR`) of the D134 RGB LED, routed
  through J47 5-6 to TF_D1 (SDIO_DAT1) and driven as `gpiob:13`, active low.

On `venusa_rd_evb`, remove the TF card and do not enable SDMMC because the RGB
LED shares the TF_D1/TF_D2/TF_D3 signals.

## Build & flash
```sh
export ARCS_BASE=$(pwd)
bash build.sh -C -S samples/libraries/rust/eh_blink -DBOARD=arcs_evb
../cskburn/build/cskburn/cskburn -C arcs -s <serial> -b 1500000 \
    --reset-strategy cross-coupled --verify-all 0x0 build/rust_eh_blink.bin
```

## Expected

- The selected board's LED blinks 5 times at ~200ms half-period and finishes
  in the OFF state. VenusA uses the red RGB channel.
- Serial: `eh_blink: blinking 5x ...` then `eh_blink:done`.
