#![no_std]

extern crate alloc;

use arcs::{Gpio, Level, OutputOpts, Thread};

const LED_GPIO: &core::ffi::CStr = c"gpiob";

extern "C" {
    fn rust_blinky_board_led_pin() -> u32;
    fn rust_blinky_board_led_active_low() -> u32;
}

arcs::entry!(rust_blinky_main, {
    let led_pin = unsafe { rust_blinky_board_led_pin() };
    let active_low = unsafe { rust_blinky_board_led_active_low() } != 0;
    let gpio = Gpio::open(LED_GPIO)?;
    gpio.configure_output(
        led_pin,
        OutputOpts {
            init_high: active_low,
            ..Default::default()
        },
    )?;

    let mut on = false;
    let mut tick: u32 = 0;
    loop {
        on = !on;
        let level = if on != active_low {
            Level::High
        } else {
            Level::Low
        };
        gpio.write(led_pin, level)?;
        if tick % 4 == 0 {
            arcs::log::info!("blinky:tick:{}", tick);
        }
        tick = tick.wrapping_add(1);
        Thread::sleep_ms(500);
    }
});
