# Solenoid current reference

[Home](../home.md) · Guide: [Solenoid current](../solenoid-current.md)

## Purpose

Watch hold current on each channel. After the settle, a rise above
the baseline that falls back is a dropout. A reading that stays at
the short level, or at or below the under level, latches that fault
instead. The first reason wins. The bank opens that channel's hold
on the same pass.

`SolenoidCurrent` is owned by `SolenoidBank`. main constructs
`AvrSolenoidSense` and `AvrEeprom` and passes them in. It does not
call the watcher.

## Classes

`SolenoidCurrent(ISolenoidSense& sense, IEeprom& eeprom, uint8_t channelCount, const SolenoidSenseConfig& config)`
reads the stored image and does not start the converter. Copy and
assignment are deleted. A seed of 0 is stored as 1. A channel count
above `kMaxSolenoidsPerModule` is stored as that maximum.

`update(nowMs, holding)` arms channels that are holding, settled, and
clear, drains samples, and arms at most one EEPROM byte. `reason`
returns the RAM reason, or 0 for an index outside the count. `reset`
clears that RAM reason and leaves the stored pair for later updates.
`readFault` writes one record per channel, reason then index.

`ISolenoidSense` is the sample seam. `AvrSolenoidSense` uses the
internal ADC. `FakeSolenoidSense` queues samples the test pushes.
`take` runs with interrupts off.

`IEeprom` is the image seam, the same shape as the sensor board.
`AvrEeprom` programs one byte in the background. `FakeEeprom` commits
on `poll` unless `hold` is set.

## States

RAM reason, and the `GET_FAULT` reason byte:

| Reason | Value | Meaning |
| --- | --- | --- |
| none | `kFaultNone` (0) | Clear. A blank stored pair |
| dropout | `kSolenoidFaultDropout` (1) | Rise that fell back inside the window |
| short | `kSolenoidFaultShort` (2) | At or above the short level for the limit |
| under-current | `kSolenoidFaultUndercurrent` (3) | At or below the under level for the limit |

The bank reports wire state `kSolenoidStateFault` (3) while the reason
is not 0. `disconnected` is not used.

Per channel, after the settle: seeding, then tracking. A rise is
open, then confirmed once it has stayed up for `bumpMinMs`. Short and
under streaks run in parallel with that, including during the seed.
A gap, a release of the hold, or a failed rise clears the streaks.
The latched reason stays.

## Sequences

Arming. `holding` true and `nowMs - holdSinceMs >= settleMs` and
reason 0 calls `watch(index, true)`. Anything else calls
`watch(index, false)` and, when the hold has just dropped, forgets
the seed and the streaks.

Time. `sampleUs` is one conversion, shared by every watched channel.
A sample's elapsed time is `(sequence - lastSequence) * sampleUs`
when the channel already has a sequence and `gap` is clear. The first
kept sample of a channel adds no time. A gap clears the streaks and
adds no time, then that same sample may open a new streak at 0 µs.

Baseline. The first `seedSamples` armed samples are averaged, then
the channel is seeded. After that, a sample that is not a rise moves
the baseline by `(sample - baseline) >> baselineShift`. A baseline
is frozen while a rise is open. The shift is clamped to 30.

Dropout. After the seed, `counts >= baseline + bumpCounts` opens a
rise at 0 µs and freezes the baseline. The rise confirms when its
time reaches `bumpMinMs`. A later sample within `releaseCounts` of
the frozen baseline, above or below, latches dropout. That check
runs before the 8 ms cancel, so a return at exactly `bumpMaxMs`
latches. The sample that confirms the rise does not also count as
the return. A fall before the rise is confirmed cancels it and leaks.
A rise still outside `releaseCounts` at `bumpMaxMs` cancels and leaks.

Short, then under, then the seed or the rise. `counts >= shortCounts`
for `shortLimitMs` latches short. `counts <= underCounts` for
`underLimitMs` latches under. The first qualifying sample opens that
streak at 0 µs. A sample that misses the level clears that streak. A
latch returns before the later checks, and later samples in that
update are skipped once the reason is set.

Stored image. Two bytes per channel from address 0: reason, then
complement. Blank is `0xFF 0xFF`.

| Pair | RAM reason |
| --- | --- |
| `0xFF 0xFF` | 0 |
| reason byte 1, 2, or 3, any complement | that reason |
| complement matches `~1`, `~2`, or `~3`, reason byte not a reason | that reason |
| anything else | dropout |

A fault programs the complement first, then the reason. A clear
programs the reason byte back to `0xFF` first, then the complement.
`update` arms one byte. `poll` runs first, so a finished program is
visible before the next byte is chosen. `reset` clears the RAM reason
immediately and does not touch the image. A power loss before both
bytes of a clear are `0xFF` boots faulted. A power loss after the
complement of a new fault is programmed also boots faulted.

Converter. `AvrSolenoidSense` takes MiniCore pins. `SNS_1` is pin 14,
which is ADC0, so the mux is the pin minus 14. `begin` selects the
internal 1.1 V reference and enables the ADC at prescaler 64. It does
not start a conversion. `watch` starts one when a channel turns on
and the converter is idle. The first conversion after leaving idle is
discarded. The ISR reads the result, points the mux at the next
watched channel, and starts that conversion. The queue is 32 deep.
Overflow drops the newest sample and sets `gap` on the next one that
is queued. With no channel watched, conversion stops.

EEPROM. `AvrEeprom::startWrite` arms one erase-and-write, about
3.4 ms, with interrupts on after `EEPE` is set. `poll` does nothing.
The hardware clears the busy flag. `read` waits out a program that
is already running.

## Errors

An index outside the count reads as reason 0. `reset` of that index
does nothing. A null `readFault` destination returns 0.

A gap cancels an open rise, short, or under streak. It does not clear
a latched reason.

The first reason wins. A later waveform does not replace it, and the
channel is not watched again until `reset`.

Count 1023 is the top of the scale, about 879 mA. The short trip is
803 counts, so a railed reading is a short when it lasts the limit.

## Configuration

main owns the values. Counts are the nearest count for that
milliamps: `(milliamps * 64 + 27) / 55`. One count is 55/64 mA, from
a 1.1 V reference, a 50 mΩ shunt, and a gain of 25 (1.25 V/A).
23 counts is 19.8 mA.

| Constant | Value | Counts | Role |
| --- | --- | --- | --- |
| `BUMP_MILLIAMPS` | 20 | 23 | Rise above the frozen baseline |
| `RELEASE_MILLIAMPS` | 10 | 12 | How close a return must come |
| `UNDER_CURRENT_MILLIAMPS` | 34 | 40 | At or below this for the under limit |
| `SHORT_MILLIAMPS` | 690 | 803 | At or above this for the short limit |
| `SENSE_SAMPLE_US` | 104 | | One conversion. Prescaler 64, 13 cycles, 8 MHz |
| `SENSE_SETTLE_MS` | 50 | | Wait after the hold bit before arming |
| `BUMP_MIN_MS` | 2 | | Rise must stay up this long |
| `BUMP_MAX_MS` | 8 | | Return window, from the start of the rise |
| `SHORT_LIMIT_MS` | 30 | | Short must hold this long |
| `UNDER_LIMIT_MS` | 30 | | Under-current must hold this long |
| `SENSE_BASELINE_SHIFT` | 8 | | Leak is a right shift of 8, one part in 256 |
| `SENSE_SEED_SAMPLES` | 8 | | Samples averaged into the baseline |

The sense filter on the board is 1 kΩ and 33 nF, about 4.8 kHz.
`SNS_1_PIN` through `SNS_4_PIN` are 14 through 17 (PC0 through PC3,
ADC0 through ADC3). `setup` calls `solenoidSense.begin()` after those
pins are inputs and before `SNS_PIN` is driven low.

Fuses are already brown-out 2.7 V and EEPROM save. One byte is armed
from `update`, which runs with interrupts off. The program itself
runs for about 3.4 ms with interrupts on. The TWI handler does not
program a byte. `kClockStretchMaxMs` is 40 ms.

## Tests

`test/test_desktop/test_solenoid_current.cpp` drives `FakeSolenoidSense`
and `FakeEeprom`. The fast config uses 1000 µs per sample, no settle,
and a seed of one, except where a test says otherwise. Bump is 20
counts, release is 5, short is 400, under is 10.
`runSolenoidCurrentTests()` is called from the link file's `main()`.
The bank's use of a latched reason is on the
[solenoid bank reference](solenoid-bank.md).

| Test | Path |
| --- | --- |
| `testFlatHoldDoesNotFault` | Twenty flat samples leave reason 0, program nothing, and watch only the held channel |
| `testDropoutLatchesAndSticks` | Seed, three highs, and a return latch dropout. A later copy stays dropout, and the channel is not watched |
| `testRiseThatStaysHighIsNotDropout` | Seed plus nine highs is still high at 8 ms, then a return, and the reason stays 0 |
| `testShortRiseDoesNotLatch` | Seed, one high, and a return stay clear |
| `testReturnAtEightMillisecondsLatches` | Seed, eight highs, and a return on the 8 ms sample latch dropout |
| `testShortNeedsThirtyMilliseconds` | Ten samples at 500 stay clear. Thirty-one latch short |
| `testUnderNeedsThirtyMilliseconds` | Ten zeros stay clear. Thirty-one latch under-current |
| `testSamplesBeforeSettleAndWhileIdleAreIgnored` | Samples while idle, and through 49 ms, are dropped. At 50 ms, thirty-one highs latch short |
| `testDropoutOnOneChannelLeavesTheOtherClear` | A dropout on channel 2 leaves channel 0 clear |
| `testGapCancelsAnOpenBump` | A gap on the third high cancels the rise. The return stays clear |
| `testSeedAverageSetsTheBaseline` | 80, 80, 80, 120 average to 90. 109 does not open. Three 110s and a return to 90 latch dropout |
| `testSequenceDeltaIsTheTimeBase` | Sequence steps of 4 latch a two-sample rise. Steps of 1 do not |
| `testBlankImageBootsClear` | A blank image is reason 0 and programs nothing. An index past the count reads 0 |
| `testStoredDropoutBootsFaulted` | A matched dropout pair boots faulted and is not rewritten |
| `testStoredShortIsNotRewritten` | A matched short pair boots short and is not rewritten |
| `testTornComplementBootsDropout` | `0xFF` then `~dropout` boots dropout and repairs the reason byte |
| `testTornReasonStaysShort` | A short byte with a blank complement stays short and repairs the complement |
| `testGarbageImageBootsDropout` | `0x00 0x00` boots dropout |
| `testHalfClearedImageBootsUnder` | `0xFF` then `~under` boots under-current |
| `testFaultWritesTheComplementFirst` | The first byte armed is the complement, address 1. Channel 2 uses address 5 |
| `testResetClearsRamThenTheImage` | `reset` clears RAM at once. The pair goes blank over the next updates, reason byte first. A reader stays faulted until both bytes are `0xFF` |
| `testShortWinsOverALaterBump` | Thirty-one shorts latch short. A dropout waveform after that stays short |

```text
C:\Users\Nathan\.platformio\penv\Scripts\platformio.exe test -e native
```

The converter interrupt is not executed on the desktop.

## Source

- `lib/Logic/SolenoidCurrent.h`
- `lib/Logic/SolenoidCurrent.cpp`
- `lib/Interfaces/ISolenoidSense.h`
- `lib/Interfaces/IEeprom.h`
- `lib/Drivers/AvrSolenoidSense.h`
- `lib/Drivers/AvrSolenoidSense.cpp`
- `lib/Drivers/AvrEeprom.h`
- `lib/Drivers/AvrEeprom.cpp`
- `test/test_desktop/test_solenoid_current.cpp`
- `test/test_desktop/fakes/FakeSolenoidSense.h`
- `test/test_desktop/fakes/FakeEeprom.h`
