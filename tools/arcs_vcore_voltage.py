#!/usr/bin/env python3
"""Convert LS26 VCORE LDO voltage and TUNE_LDOCORE register code."""

import argparse


MIN_VOLTAGE_MV = 580
MAX_VOLTAGE_MV = 1210
STEP_MV = 10
CODE_MASK = 0x3F


def voltage_to_code(voltage_mv: int) -> int:
    """Return the six-bit register value for a voltage in millivolts."""
    if not MIN_VOLTAGE_MV <= voltage_mv <= MAX_VOLTAGE_MV:
        raise ValueError("voltage must be between 580 and 1210 mV")
    if (voltage_mv - MIN_VOLTAGE_MV) % STEP_MV:
        raise ValueError("voltage must use 10 mV steps")

    signed_code = voltage_mv // STEP_MV - 90
    return signed_code & CODE_MASK


def code_to_voltage(code: int) -> int:
    """Return the voltage in millivolts for a six-bit register value."""
    if not 0 <= code <= CODE_MASK:
        raise ValueError("register code must be between 0x00 and 0x3f")

    signed_code = code if code < 0x20 else code - 0x40
    return (90 + signed_code) * STEP_MV


def print_table() -> None:
    print("code  voltage")
    print("----  -------")
    for code in range(CODE_MASK + 1):
        print(f"0x{code:02X}  {code_to_voltage(code)} mV")


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Convert LS26 TUNE_LDOCORE code and VCORE voltage."
    )
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument(
        "--voltage",
        type=int,
        metavar="MV",
        help="convert voltage in millivolts to a register code",
    )
    group.add_argument(
        "--code",
        type=lambda value: int(value, 0),
        metavar="CODE",
        help="convert a register code, for example 0x38, to millivolts",
    )
    group.add_argument(
        "--table",
        action="store_true",
        help="print the complete 6-bit code-to-voltage table",
    )
    args = parser.parse_args()

    try:
        if args.table:
            print_table()
        elif args.voltage is not None:
            code = voltage_to_code(args.voltage)
            print(f"{args.voltage} mV ({args.voltage / 1000:.3f} V) -> 0x{code:02X}")
        else:
            voltage_mv = code_to_voltage(args.code)
            print(f"0x{args.code:02X} -> {voltage_mv} mV ({voltage_mv / 1000:.3f} V)")
    except ValueError as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
