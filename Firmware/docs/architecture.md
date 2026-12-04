# Firmware architecture

[Home](home.md) · Reference: [Architecture](reference/architecture.md)

## What it does

This firmware runs on the solenoid daughterboard, an ATmega328PB. It
drives four sprinkler solenoids and answers the module bus as a slave.
At startup the solenoid outputs are held off, the current converter
is enabled, and the board then signals that it is seated. Each pass
steps the solenoids and watches the hold current, then looks at the
select line.

## What it is for

The board is one module on the shared bus. It takes an address when it
is selected, reports that it is a solenoid module, and opens or closes
channels. The pulse and the hold are on the
[solenoid bank](solenoid-bank.md) page. Hold-current faults are on
the [solenoid current](solenoid-current.md) page. Finding the board,
and the commands it answers, are on the
[module link](module-link.md) page.

## Startup

main owns the pins and the timings. Before the board signals that it
is seated, it drives the solenoid outputs off: the four holds, the
four pulse paths, the capacitor switches, the pulse tie, and the
hold-rail enable. The hold-rail enable is pulled up on the board, so
startup drives it low before the seated line goes low. A plug-in finds
the valves off.

The select line is an input with a pull-up. The current-sense lines
and the hold-rail power-good line are inputs. The converter is
enabled before the seated line goes low. The programming header is
left alone.

The board stays silent on the bus until a pass sees the select line
low.

## Each pass

A pass steps the solenoids, watches the channels that are holding,
then reads the select line, and returns at once. A fault drops that
channel's hold before the pass returns. The solenoid step runs to
completion before a new command can change it. A pass does not wait,
so a short select is still seen. The select timing and the address
rules are on the [module link](module-link.md) page.

The first pass turns the hold rail on and leaves it on. A channel
stays off until a command asks for it.

Pins, the image build, and the pass in source order are on the
[reference](reference/architecture.md).
