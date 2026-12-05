# Solenoid current reference

[Home](../home.md) · Guide: [Solenoid current](../solenoid-current.md)

## Purpose

Watch hold current on each channel. After the settle, a rise above
the baseline that falls back is a dropout. A reading that stays at
the short level, or in the under band, latches that fault instead.
At or below the open-coil level is disconnected. It is not stored.
The first reason wins. The bank opens that channel's hold on the
same pass. No-power and power-lost are stored when the bank asks,
and only on a channel whose reason is still 0.

`SolenoidCurrent` is owned by `SolenoidBank`. main constructs
`AvrSolenoidSense` and `AvrEeprom` and passes them in. It does not
call the watcher.

## Classes

`SolenoidCurrent(ISolenoidSense& sense, IEeprom& eeprom, uint8_t channelCount, const SolenoidSenseConfig& config)`
reads the stored image and does not start the converter. Copy and
assignment are deleted. A seed of 0 is stored as 1. A channel count
above `kChannelSlots` (4) is stored as that many. The protocol still
allows 16 on the wire. Four full records are what fits in the 2 KB
RAM, and they match the sense inputs and the totals image.

`update(nowMs, holding)` arms channels that are holding, settled,
clear, and not disconnected, drains samples, and arms at most one
EEPROM byte. `reason` returns the RAM reason, or 0 for an index
outside the count. `disconnected` is the open-coil flag. `proven` is
true after `settleMs + underLimitMs` on a hold that is still clear
and still connected. `setDisconnected` sets or clears the flag and
does not write EEPROM. A latched reason makes the set a no-op.
Clearing the flag also clears the disconnect streak. `latchIfClear`
stores a reason only when the channel is still clear. `reset`
clears that RAM reason and the open-coil flag, and leaves the stored
pair for later updates.
`readFault` writes one record per channel, reason then index.
`readCycle` and `readTotals` write the 16-byte records below. An index
outside the count, or a null destination, returns 0.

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
| under-current | `kSolenoidFaultUndercurrent` (3) | Above the open-coil level and at or below the under level for the limit |
| no-power | `kSolenoidFaultNoPower` (4) | Power-good still low `powerGoodMs` after the rail is enabled. Latched by the bank |
| power-lost | `kSolenoidFaultPowerLost` (5) | Power-good was high, then read low. Latched by the bank |

The bank reports wire state `kSolenoidStateFault` (3) while the reason
is not 0. An open coil with reason 0 is wire state
`kSolenoidStateDisconnected` (2). The open-coil flag is RAM only.
`_resetHold` clears `proven` and the streaks. It leaves the flag, so
opening the hold does not look like a coil that came back.

Per channel, after the settle: seeding, then tracking. A rise is
open, then confirmed once it has stayed up for `bumpMinMs`. Short and
under streaks run in parallel with that, including during the seed.
An open-coil sample does not enter the under streak or the baseline.
A gap, a release of the hold, or a failed rise clears the streaks.
The latched reason stays. A gap does not clear an open-coil flag
that has already been set.

Cycle phase, the `GET_SOLENOID_CYCLE` byte at offset 1:

| Phase | Value | Meaning |
| --- | --- | --- |
| none | `kSolenoidCycleNone` (0) | No hold since power-up. The other fields are 0 |
| live | `kSolenoidCycleLive` (1) | The hold is committed. Fields are this hold so far |
| closed | `kSolenoidCycleClosed` (2) | The hold has opened. Fields stay until the next hold commits |

## Sequences

Arming. `holding` true, `nowMs - holdSinceMs >= settleMs`, reason 0,
and not disconnected calls `watch(index, true)`. Anything else calls
`watch(index, false)` and, when the hold has just dropped, freezes
the cycle record, then forgets the seed and the streaks. The next
time the hold commits, that record is cleared and `phase` becomes
live. `_openCycle` adds one to `lifeCycles`. `_closeCycle` stores
`closedMs` and adds the whole seconds to `lifeSeconds`. `update`
stores `liveMs` on every pass of a live hold. A read adds those live
seconds onto the closed total without storing them again.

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

Short, then the open-coil band, then under, then the seed or the
rise. `counts >= shortCounts` for `shortLimitMs` latches short.
`counts <= disconnectCounts` resets the under streak, runs the
open-coil streak for `underLimitMs`, and returns. On expiry it sets
the open-coil flag and does not call `_latch`. A sample above that
line clears the open-coil streak. `counts <= underCounts` for
`underLimitMs` latches under. The first qualifying sample opens that
streak at 0 µs. A sample that misses the level clears that streak. A
latch returns before the later checks, and later samples in that
update are skipped once the reason is set. An open-coil sample does
not seed the baseline and does not feed a rise.

After the samples, a hold that is still clear and still connected is
`proven` once `nowMs - holdSinceMs` reaches `settleMs` plus
`underLimitMs` in milliseconds. An open coil or a latched reason
clears `proven`.

Stored image. Two bytes per channel from address 0: reason, then
complement. Blank is `0xFF 0xFF`.

| Pair | RAM reason |
| --- | --- |
| `0xFF 0xFF` | 0 |
| reason byte 1, 2, 3, 4, or 5, any complement | that reason |
| complement matches `~1`, `~2`, `~3`, `~4`, or `~5`, reason byte not a reason | that reason |
| anything else | dropout |

A fault programs the complement first, then the reason. A clear
programs the reason byte back to `0xFF` first, then the complement.
`update` arms one byte. `poll` runs first, so a finished program is
visible before the next byte is chosen. `reset` clears the RAM reason
immediately and does not touch the image. A power loss before both
bytes of a clear are `0xFF` boots faulted. A power loss after the
complement of a new fault is programmed also boots faulted.

Totals image. Four 128-byte slots start at address 8, after the four
fault pairs. Slot byte 0 is the magic `0xA5`, written last and cleared
first. Byte 1 is the CRC-8/SMBus of bytes 2 through 127. Bytes 2
through 5 are the sequence, little-endian. Bytes 6 through 125 are
four channel records of 30 bytes. Bytes 126 and 127 are 0 and sit
inside the CRC.

Each record, little-endian, is `lifeCycles` uint32, `lifeSeconds`
uint32, `lifeFalls` uint16, `lifeDropPeakSum` uint32, `lifeQuietSum`
uint64, and `lifeQuietCount` uint64. `lifeSeconds` is closed holds
only. The watcher keeps those four channels. A count below four
leaves the unused records at 0.

The constructor loads the newest slot whose magic and CRC match. A
higher sequence replaces a lower one. An equal sequence does not. A
blank `0xFF` image loads as zeros. The cycle record is not in the
slot, so a new boot reads it empty. The next sequence is one past the
loaded one, starting at 1 when no slot matches.

`_closeCycle` arms a save after it adds the seconds. A live hold does
not. `reset` does not clear the totals or the slot. A fault pair that
still differs is programmed before the next totals byte. A close while
a save is running starts again on the next slot, `(sequence - 1) mod 4`,
with a fresh copy of every channel. The abandoned slot has its magic
cleared, so a torn slot does not load.

One slot takes 129 steps: offset 0 cleared to 0, then offsets 2
through 127, then the CRC at offset 1, then the magic. A byte that
already matches is skipped and does not use the program. `_saveStep`
advances when that byte finishes, and only when the save was not
restarted onto another slot in between.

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

Quiet samples. After the baseline exists, a sample that leaks is
quiet. The seed samples are not. Samples inside an open rise are not.
An open-coil sample returns before the baseline, so it is not quiet.
The sample that cancels a rise does leak, so it is quiet. Each quiet
sample adds to `quietSum`, `rippleSum`, and `quietCount`, and to
`lifeQuietSum` and `lifeQuietCount`. Ripple is the absolute
distance from the baseline before that sample moves it. Minimum and
maximum are the quiet samples. A confirmed fall adds one to `falls`
and to `lifeFalls`, and adds `bumpPeak - baseline` to the drop-peak
sums. Both fall counts stop at 65535, and the sums stop with them.
`reset` does not clear the records. Power-up clears the cycle record
and reloads the totals. The live seconds are not stored.

`GET_SOLENOID_CYCLE` (`0x54`) asks with one index. The reply is
`kSolenoidCyclePayloadLen` (16), big-endian. Milliamps are
`(counts * 55 + 32) / 64` for one count, and
`(sum * 55 + count * 32) / (count * 64)` for a mean. A count of 0
reads as 0 mA.

| Offset | Field |
| --- | --- |
| 0 | index |
| 1 | phase |
| 2 | average hold, mA |
| 4 | average ripple, mA |
| 6 | falls this hold |
| 8 | minimum quiet sample, mA |
| 10 | maximum quiet sample, mA |
| 12 | average drop peak, mA above the frozen baseline |
| 14 | whole seconds since the hold committed, or the frozen length |

`GET_SOLENOID_TOTALS` (`0x55`) uses the same request. The reply is
`kSolenoidTotalsPayloadLen` (16). Seconds are the closed holds plus
the live hold's whole seconds. The hold average weights every quiet
sample in the stored totals, plus quiet samples taken since power-up.
The drop-peak average weights every confirmed fall.

| Offset | Field |
| --- | --- |
| 0 | index |
| 1 | 0 |
| 2 | holds committed, uint32 |
| 6 | seconds held, uint32 |
| 10 | falls, uint16 |
| 12 | average drop peak, mA |
| 14 | average hold, mA |

An empty cycle read for index 0 is `12 00` followed by sixteen `00`
and CRC `FA`.

## Errors

An index outside the count reads as reason 0. `reset` of that index
does nothing. A null `readFault`, `readCycle`, or `readTotals`
destination returns 0. `readCycle` and `readTotals` also return 0
for an index outside the count.

A gap cancels an open rise, short, under, or open-coil streak. It
does not clear a latched reason or an open-coil flag that has already
been set.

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
| `DISCONNECT_MILLIAMPS` | 10 | 12 | At or below this for the open-coil limit. Same window as under-current |
| `UNDER_CURRENT_MILLIAMPS` | 100 | 116 | Above the open-coil line and at or below this for the under limit |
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
from `update`, which runs with interrupts off. A fault byte is chosen
before a totals byte. The program itself runs for about 3.4 ms with
interrupts on. The TWI handler does not program a byte.
`kClockStretchMaxMs` is 40 ms.

## Tests

`test/test_desktop/test_solenoid_current.cpp` drives `FakeSolenoidSense`
and `FakeEeprom`. The fast config uses 1000 µs per sample, no settle,
and a seed of one, except where a test says otherwise. Bump is 20
counts, release is 5, short is 400, under is 10, and the open-coil
line is 0 except where a test sets it.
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
| `testUnderNeedsThirtyMilliseconds` | Ten samples at 5 stay clear. Thirty-one latch under-current. The channel is not disconnected |
| `testDisconnectNeedsThirtyMilliseconds` | Ten zeros stay connected. Thirty-one set disconnected, leave reason 0, and leave the stored pair `0xFF`. Opening the hold keeps the flag. `reset` clears it |
| `testDisconnectAndUnderKeepTheirOwnBands` | Zeros then a mid-band level latch under-current. A mid-band level then zeros is disconnected, and the stored pair stays blank |
| `testStoredPowerReasonsBootAsThemselves` | A stored no-power pair boots as no-power. A complement-only power-lost pair boots as power-lost |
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
| `testResetClearsRamThenTheImage` | `reset` clears RAM at once. The pair goes blank over the next updates, reason byte first. A reader stays faulted until both bytes are `0xFF`. The totals save waits while the pair still differs |
| `testShortWinsOverALaterBump` | Thirty-one shorts latch short. A dropout waveform after that stays short |
| `testCycleIsEmptyUntilAHold` | Cycle and totals are zero before any hold. A null destination or an index past the count returns 0 |
| `testFlatHoldAveragesTheQuietSamples` | Four quiet samples after the seed set the hold average and the band. Ripple and falls stay 0. Totals count one cycle |
| `testSettleSamplesStayOutOfTheAverage` | Samples through 49 ms stay out. After 50 ms, 90 and 110 around a seed of 100 set the average and a ripple of 10 counts |
| `testRippleIsTheMeanDistanceFromTheBaseline` | 110, 90, 110, 90 around a baseline of 100 report that 10-count ripple. The band is 90 to 110 |
| `testShortRiseStaysOutOfTheDropPeak` | Seed, one high, and a return leave the fall count and the drop peak at 0. The average is the return |
| `testRiseThatStaysHighLeavesTheDropPeakAtZero` | Nine highs still high at 8 ms leave the drop peak at 0 |
| `testConfirmedFallFeedsTheDropPeakAndTheTotals` | A 30-count rise sets the drop peak. The other channel stays empty. The closed record survives `reset`. The next hold clears the cycle and keeps the lifetime fall. A second waveform while faulted does not add a fall. The other channel's samples leave this total |
| `testShortRaisesTheAverageAndFreezes` | Thirty-one samples at 500 latch short, leave falls at 0, and freeze the average when the hold opens |
| `testLifetimeHoldAverageWeightsEveryQuietSample` | Two samples at 90 and one at 110 land on the sample-weighted mean, in the cycle and the totals |
| `testCycleSecondsFreezeAndTotalsAddTheLiveHold` | 1.5 s live reports 1 second. Closing at 2.5 s reports 2 and adds 2 to the totals. The next live second makes the totals 3 |
| `testBlankTotalsBootAtZero` | A blank image reads zero totals and programs nothing. The fault pairs stay `0xFF` |
| `testClosedHoldRestoresTotals` | A closed hold with one fall restores the cycles, the seconds, the fall, the drop peak, and the hold average. The new cycle read is empty. One later quiet sample keeps the weighted average |
| `testBadSlotIsSkipped` | A cleared magic and a bad CRC are skipped. The older valid slot loads, and the cycle read is empty |
| `testHigherSequenceWins` | Sequence 5 loads over sequences 1 and 4. The next save clears the following slot |
| `testSecondCloseRestartsTheSave` | A second close while the first save is running finishes on the next slot with the later totals. The first slot's magic stays clear |
| `testFaultBytePrecedesTotals` | After a totals byte has been armed, a dropout on the channel that is still held programs the complement next |
| `testOpenHoldDoesNotSave` | A hold that stays committed for 5 seconds leaves address 8 at `0xFF` and programs nothing |
| `testResetLeavesStoredTotals` | `reset` after a finished save leaves the totals for a new watcher, whose cycle read is empty |
| `testOnePassArmsOneByte` | The close arms one byte. The next pass arms one more |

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
