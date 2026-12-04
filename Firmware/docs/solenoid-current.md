# Solenoid current

[Home](home.md) · Reference: [Solenoid current](reference/solenoid-current.md)

## What it does

Each channel has a current measurement. While a channel is holding,
this firmware watches that current for a plunger that drops out, a
short, and a coil that is drawing too little. The first one to be
confirmed is kept.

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

A short is 690 mA, held for 30 ms. Under-current is 34 mA or less,
held for 30 ms. Both use the same 50 ms wait as the baseline. A
reading at the top of the scale counts toward that same 30 ms,
because 690 mA is below the top of the scale. The first confirmed
reason is the one that is kept.

## Keeping the fault

The reason is stored so that a reset or a loss of power brings it
back. Clearing it writes that stored copy back to blank over later
passes, one byte at a time. Until that copy is blank, a power loss
brings the fault back. Asking for the channel while it is faulted
does not turn it on, and it does not restart the 15 minute window.
Turning it off does not clear the fault.

The thresholds and the times are set in main. They are listed on the
[reference](reference/solenoid-current.md).
