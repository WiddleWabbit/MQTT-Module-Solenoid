# Solenoid current

[Home](home.md) · Reference: [Solenoid current](reference/solenoid-current.md)

## What it does

Each channel has a current measurement. While a channel is holding,
this firmware watches that current for a plunger that drops out, a
short, a coil that is drawing too little, and a coil that is drawing
nothing. The first confirmed fault is kept. An open coil is separate
from that fault.

## What it is for

A hold voltage that is a little low lets the plunger fall back. That
fall is a brief rise in current, then a return to the same hold
current. A short, and a coil that is not drawing its hold current,
are separate from that rise. The fault stays through a reset and a
power loss. Only a reset command clears it.

## What is watched

The sense lines are filtered at about 4.8 kHz, so one sample is not
the event. One conversion takes 104 µs. The converter is shared. It
visits only the channels that are holding, and that have been holding
for 50 ms. With all four holding, each channel is seen about every
416 µs.

The first eight samples after that wait set the baseline. Later
samples ease the baseline toward the reading, unless a rise is open.
The rise is judged against the baseline it started from.

## Dropout

A dropout is a rise of 20 mA that stays up for 2 ms, then comes back
to within 10 mA of that baseline before 8 ms from the start of the
rise. A rise that is still high at 8 ms is not a dropout. A rise that
falls back before 2 ms is not a dropout either. The hold on that
channel opens on the same pass. The other channels are left as they
are. The channel is not pulsed again.

## Short and under-current

A short is 690 mA, held for 30 ms. Under-current is from just above
10 mA through 100 mA, held for 30 ms. Both use the same 50 ms wait as
the baseline. A reading at the top of the scale counts toward that
same 30 ms, because 690 mA is below the top of the scale. The first
confirmed reason is the one that is kept.

At or below 10 mA, held for the same 30 ms, the coil is disconnected.
That reading is checked before under-current. It does not count
toward the under-current time, and it does not set the baseline, so
a later reading in the under-current band can confirm on its own. A
mid-band reading that then falls to 10 mA or below becomes an open
coil. The hold opens. The reason stays clear, and nothing is stored.
The flag stays until a reset, or until a later presence check finds
current. The 15 minute window does not clear it.

The hold is treated as proven only after the 50 ms settle and the
30 ms confirm have both passed with no under-current and no open
coil. Until then the channel is still busy. The bank page says when
that answer is sent.

A rail that never raises power-good within one second, and a rail
that loses power-good after it had it, are stored faults as well.
They are raised by the bank, on the
[solenoid bank](solenoid-bank.md) page. A dead rail is one of those
faults. It is not an open coil.

## Keeping the fault

The reason is stored so that a reset or a loss of power brings it
back. An open coil is not part of that copy. Clearing a fault writes
the stored copy back to blank over later passes, one byte at a time.
Until that copy is blank, a power loss brings the fault back. Asking
for the channel while it is faulted, or while it is disconnected,
does not turn it on, and it does not restart the 15 minute window.
Turning it off does not clear either one.

The thresholds and the times are set in main. They are listed on the
[reference](reference/solenoid-current.md).

## What a hold remembers

Each channel keeps a record of the hold that is running, or of the
hold that just finished. The record has the average hold current, the
average distance of those samples from the slow hold level, the lowest
and highest of those samples, how many times the plunger fell, and the
average size of those falls. A fall's size is how far the current rose
above the hold level frozen when the rise started. The record also
has how long the hold has been committed.

The average starts once the hold level is known, after the 50 ms wait.
An open rise is left out of the average and out of the ripple. The
record is empty until the first hold. While the channel is holding,
the numbers are this hold so far. After the hold opens, they stay on
that hold until the next one begins. During the pulse, before the hold
commits, a read still returns the previous record.

A second read keeps the totals: how many holds have started, the
seconds they have been held, how many falls, the average size of
those falls, and the average hold current across every quiet sample.
A long hold counts for more of that average than a short one. Those
totals are kept across a power cycle. The hold that is still running
is not part of them, so a power loss while a channel is holding drops
that hold. The cycle record itself starts empty after power-up.
Clearing a fault leaves both records.

When a hold opens, the totals are written to EEPROM. The fault record
is finished first. Each pass programs one byte. A close that happens
while a write is still going starts that write over from the totals
as they stand then.

The first confirmed fall still opens the channel, so a hold records
one fall. The count itself can hold more, for a later change that
keeps the channel held and lets the detector start again. A read does
not restart the 15 minute window.
