# Solenoid bank

[Home](home.md) · Reference: [Solenoid bank](reference/solenoid-bank.md)

## What it does

This board drives four sprinkler solenoids. Turning a channel on
pulses it from two charged capacitors for 100 ms, then leaves it held
from the buck rail. Turning it off drops that hold. The hold rail
comes on at the first pass, after which the board waits for
power-good and checks each coil. The rail stays on while power-good
holds and no channel has a power fault. It connects to a channel when
that channel's pulse starts, and it stays connected for as long as
that solenoid is meant to be on. The channels stay off until one is
asked for.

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

A channel is reported on only after its pulse has finished, it is
holding, and that hold has stayed clear for the 50 ms settle and the
next 30 ms. Until then, including for the whole pulse and that
confirm, the answer for that channel is busy. The hold switch is
already closed during the confirm. The request is kept, and the
pulse still runs.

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
loss. An open coil opens the hold the same way. It is not stored.
What counts as a fault, and what counts as an open coil, are on the
[solenoid current](solenoid-current.md) page.

## When the hold rail fails

The rail turns on at the first pass. If power-good is still low one
second later, every channel that is still clear takes a no-power
fault. The coil check does not run. If power-good has been high and
then reads low, every channel that is still clear takes a power-lost
fault on that pass, and any hold opens. A low reading during the
100 ms pulse, and for 20 ms after the pulse switches open, does not
store a fault. The pulse lifts the hold rail, and those 20 ms let
power-good recover. If it is still low after that, it is power-lost.
This ignore is temporary. It comes out when a series diode keeps the
pulse off the rail. A power fault that is stored while a pulse is
still running opens the capacitors, the tie, and the pulse switch
on that pass, which disconnects the 12 V feed from the coil. A coil
check that was running opens its switch. The low current is a
power fault.

Either fault drives the hold-rail enable low on that pass and leaves
it driven low. Dropout, a short, and under-current leave the rail on.
While any channel still holds a power fault, the rail stays off, and
a low power-good reading is ignored because the rail is off. A
channel with no stored reason answers off, including before the
first pass and after a restart. The fault list still shows none for
that channel. Turn-on does not store the level and does not restart
the 15 minute window. The channels that still store no-power or
power-lost answer fault, and those are the ones a reset clears.

Reset clears one channel and answers off. The rail turns on again
only when the last power fault is gone. It then waits for power-good
once more. Still low at one second is no-power again. A rise and a
later fall is power-lost.

## Finding a missing coil

Current is about zero while a hold is open, so a missing coil and a
channel that is off look the same until the hold is closed. The board
checks at startup, and again when asked. The check does not fire the
capacitor pulse. Hold voltage is below pull-in.

Once power-good is high, each clear channel is held for 20 ms, lowest
number first, then released for 5 ms before the next. The reading is
the last sample in that window. At or below 10 mA the coil is
disconnected. Above that, or if no sample arrived, the coil is
present and the channel is reported off. A short opens the switch on
that pass. A current above 10 mA is present on this check, including
a current that would be under-current once the channel is holding. A
channel that already holds a stored fault is left off.

Until a channel has been checked, a read is busy, unless a power
fault is holding the rail off. That check cannot run, so a channel
with no stored reason answers off instead. One already found
disconnected answers disconnected. A turn-on during the check is
remembered. The pulse waits until the check finishes, then the usual
500 ms charge wait applies. The charge clock still starts at the
first pass, so a check that finishes inside that wait does not add
a second delay.

Disconnected stays until a later check finds current, or until a
reset. The 15 minute window leaves it in place. Asking for that
channel answers disconnected, does not pulse, and does not restart
the window.

A check asked while any channel is on, pulsing, or still wanted
waits. The answer stays busy, and the hold is not dropped to make
room. The sweep starts on the next pass after every channel is off.
A second request while one is waiting does not start another. A
check that arrives during the startup sweep is satisfied when that
sweep finishes. If the rail is off because of a power fault, the
check finishes without measuring. The result is each channel's
state. The check itself answers busy until the sweep it started has
finished, then ok.

Switch order, status bytes, and tests are on the
[reference](reference/solenoid-bank.md).
