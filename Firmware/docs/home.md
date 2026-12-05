# Solenoid module firmware

The solenoid daughter is one module. main wires the solenoid bank and
the link, and steps each of them on every pass.

## How the firmware runs

Each of these is a short overview of this board. Bytes, pins, and
tests are on the reference pages.

1. [Architecture](architecture.md) — startup, and what one pass does.
2. [Solenoid bank](solenoid-bank.md) — the pulse, the hold, and the timings.
3. [Solenoid current](solenoid-current.md) — dropout, short, under-current, a missing coil, and the hold record.
4. [Module link](module-link.md) — the select line, the address, and the commands.

## When you need a byte, a state, or a test

The [reference index](reference/index.md) is the lookup. Each page
there has the states, the sequences, the errors, and the desktop test
that covers them.

## Wire contract

`lib/Interfaces/ModuleProtocol.h` is the copy of the motherboard
header. The include lines use `stddef.h` and `stdint.h` so this AVR
toolchain can compile it. Frame layout, CRC-8/SMBus, command bytes,
`kModGateMaxMs`, and `kClockStretchMaxMs` live there. If a page in
this tree and that header disagree, the header wins. Change the
motherboard header, then copy it here.

This tree documents the slave. The motherboard's master sequences stay
in the motherboard firmware.
