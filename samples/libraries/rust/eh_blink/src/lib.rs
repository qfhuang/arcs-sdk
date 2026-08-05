#![no_std]

extern crate alloc;

use embedded_hal::delay::DelayNs;
use embedded_hal::digital::OutputPin;

/// Generic over any embedded-hal OutputPin + DelayNs — proves trait
/// composition works against ARCS hardware via arcs::GpioPin / arcs::Delay.
fn blink_n<P, D>(
    pin: &mut P,
    delay: &mut D,
    active_low: bool,
    n: u32,
) -> core::result::Result<(), P::Error>
where
    P: OutputPin,
    D: DelayNs,
{
    for _ in 0..n {
        if active_low {
            pin.set_low()?;
        } else {
            pin.set_high()?;
        }
        delay.delay_ms(200);
        if active_low {
            pin.set_high()?;
        } else {
            pin.set_low()?;
        }
        delay.delay_ms(200);
    }
    Ok(())
}

extern "C" {
    fn rust_eh_blink_board_led_pin() -> u32;
    fn rust_eh_blink_board_led_active_low() -> u32;
}

#[arcs::main]
fn main() -> arcs::Result<()> {
    let led_pin = unsafe { rust_eh_blink_board_led_pin() };
    let active_low = unsafe { rust_eh_blink_board_led_active_low() } != 0;
    let gpio = arcs::Gpio::open(c"gpiob")?;
    let mut led = gpio.pin(led_pin).into_output(arcs::OutputOpts {
        init_high: active_low,
        ..Default::default()
    })?;
    let mut delay = arcs::Delay::new();

    arcs::log::info!("eh_blink: blinking 5x via generic OutputPin driver");
    blink_n(&mut led, &mut delay, active_low, 5)?;
    arcs::log::info!("eh_blink:done");
    Ok(())
}
