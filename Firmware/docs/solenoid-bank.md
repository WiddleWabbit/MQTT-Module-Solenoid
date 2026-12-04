# Solenoid bank

[Home](home.md) · Reference: [Solenoid bank](reference/solenoid-bank.md)

## What it does

This board drives four sprinkler solenoids. Turning a channel on
pulses it from two charged capacitors for 100 ms, then leaves it held
from the buck rail. Turning it off drops that hold. The hold rail
comes on at the first pass and stays on. It connects to a channel
when that channel's pulse starts, and it stays connected for as long
as that solenoid is meant to be on. The channels stay off until one
is asked for.

Only one channel pulses at a time. The capacitors charge while they
are disconnected, and they are given 500 ms between pulses.

## What it is for

A sprinkler solenoid needs a strong pull-in, then a hold to stay open.
The capacitor pulse is the pull-in. The buck rail is the hold. After
15 minutes with no command, every channel turns off.

## Turning a channel on

A turn-on is remembered as soon as it arrives, and the answer goes
back at once. The switches move on a later pass.

The board waits until 500 ms has passed since startup, or since the
last pulse let the capacitors go. It then connects both capacitors,
selects that channel, and fires the pulse for 100 ms. The hold
connects to that channel at the same moment. When the 100 ms ends,
the pulse path opens and the hold stays connected.

The next channel is the lowest number that is waiting and not yet
holding. It waits out whatever is left of the 500 ms, then pulses.
Four channels asked on together are all holding about 1.9 seconds
later when the capacitors were already charged, or about 2.4 seconds
from startup.

Asking again for a channel that is already holding leaves it held.
There is no second pulse.

A channel is reported on only after its pulse has finished and it is
holding. Until then, including for the whole pulse, the answer for
that channel is busy. The request is kept, and the pulse still runs.

## Turning a channel off

A turn-off is remembered and answered off at once. The hold opens on
the next pass.

If that channel is the one currently pulsing, the pulse is released
as well and the 500 ms charge wait starts again. Turning off some
other channel, while a pulse is running, drops only that other hold.

## When commands stop

The 15 minute window starts on the first pass, and again on every
accepted turn-on or turn-off. A turn-on of a channel that is already
holding still restarts it. Reading a channel leaves the window where
it is.

When the window runs out, every channel turns off. A pulse that is
still running is released the same way as a turn-off.

While a channel should stay on, a fresh command about once a minute
keeps the window from running out.

## When the hold current faults

A confirmed fault opens that channel's hold on the same pass and
leaves the other channels alone. The channel is not pulsed again.
Asking for it does not turn it on, and it does not restart the 15
minute window. Turning it off does not clear the fault. The fault
stays until a reset command, including across a reset and a power
loss. What counts as a fault is on the
[solenoid current](solenoid-current.md) page.

Switch order, status bytes, and tests are on the
[reference](reference/solenoid-bank.md).
