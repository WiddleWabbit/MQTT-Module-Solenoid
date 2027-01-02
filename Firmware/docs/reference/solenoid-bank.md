# Solenoid bank reference

[Home](../home.md) · Guide: [Solenoid bank](../solenoid-bank.md)

## Purpose

Turn sprinkler channels on with a capacitor pulse and hold them from
the buck. Turn them off by dropping the hold. One pulse runs at a
time. The first `update()` drives `S_PWR_EN` on and waits for
`holdRailGood`. A power-good fault drives `S_PWR_EN` low and leaves
it driven low. After power-good rises, a presence sweep closes `S_EN`
on one clear channel at a time. `S_EN` also connects the rail when
that channel's pulse starts, and leaves it connected while the
channel is still wanted.

`count()`, `state()`, and `setDesired()` may run from the TWI
interrupt. `update()` runs from the main loop with interrupts off.

## Classes

`SolenoidBank(ISolenoidPort& port, ISolenoidSense& sense, IEeprom& eeprom, const SolenoidConfig& config, const SolenoidSenseConfig& senseConfig)`
copies the settings and does not touch the pins. Copy and assignment
are deleted. The watcher is constructed inside the bank.

`ISolenoidPort` is the seam. `AvrSolenoidPort` drives the board.
`FakeSolenoidPort` records levels and edges. High is the switch on.

| Method | Net in `main.cpp` |
| --- | --- |
| `setHoldRail` | `S_PWR_EN` |
| `holdRailGood` | `S_PWR_PG`. High means the buck has raised power-good |
| `setChannelHold` | `S_EN_1` .. `S_EN_4` |
| `setChannelPulse` | `P_EN_1` .. `P_EN_4` |
| `setCapacitor` | `C_S_1` .. `C_S_3` |
| `setPulseTie` | `PULSE_T` |

Wire index 0 is channel 1. The count command returns `channelCount`.
A reported state is `off` (0), `on` (1), `disconnected` (2), or
`fault` (3).

`requestCheck()` latches a presence sweep. The first reply is `Busy`.
A later call is `Ok` once the sweep that was asked for has finished,
including a startup sweep that was already running. A second call
while one is waiting does not start another.

## States

```text
off        desired clear. The hold is off after the next update.
waiting    desired on, charge time still missing. Pulse switches off.
pulsing    capacitors, P_EN, PULSE_T, and S_EN on for that channel.
holding    desired on, pulse switches off, S_EN left on.
```

`state()` and `setDesired()`:

| Condition, first match | Access | Wire state |
| --- | --- | --- |
| index outside the count, or level other than 0 or 1 | `Rejected` | the link replies `BadLength` |
| latched reason, including no-power and power-lost | `Ok` | `fault` |
| open coil | `Ok` | `disconnected` |
| no latched reason, and any channel holds no-power or power-lost | `Ok` | `off`. The coil check is not run |
| not yet classified (`_seen` clear), including before the first `update` | `Busy` | the link replies `Busy` |
| desired off | `Ok` | `off` |
| `_holding` and `proven` | `Ok` | `on` |
| desired on, hold not yet proven | `Busy` | the link replies `Busy` |

`proven` is set by the watcher after `settleMs + underLimitMs` with
no under-current and no open coil. From the stored turn-on until
then — the charge wait, a wait behind another channel, the whole
pulse, and that confirm — `state()` and a further turn-on return
`Busy`. During the pulse, and during the confirm, `S_EN` is already
closed. The reply is still `Busy` with an empty payload. The desired
bit is kept and the pulse still finishes. A later
`GET_SOLENOID_STATE` reports `on` once the hold is proven. No samples
and enough time still reports `on`.

`SET` off is `Ok` and `off` before the pins move. The next `update()`
drops them.

`SET` on or off while a fault is latched is `Ok` and `fault`. `SET`
on or off while disconnected is `Ok` and `disconnected`. The level
is not stored, and the silence window is not restarted. `SET` on
while any channel holds no-power or power-lost, and this channel has
no latched reason, is `Ok` and `off`. The level is not stored, and
the silence window is not restarted. `SET` off in that case stores
off, restarts silence, and returns `Ok` and `off`. `SET` on while
the channel is not yet classified stores the level, restarts
silence, and returns `Busy`. The pulse waits until the sweep
finishes, then the normal charge rule applies.

`reset` clears the RAM reason and the open-coil flag, clears desired,
marks the channel seen, and returns `Ok` and `off`. The silence
window stays. The pin drops on the next `update()` if it was on. If
any power-good reason remains, the rail stays off and `_seen` is left
set, so that channel stays `off`. When the last no-power or
power-lost reason is gone, the next `update()` turns the rail on,
clears `_seen`, and starts the one-second wait again. A bad index is
`Rejected`.

## Faults

`update` opens the clock, services the rail and the presence sweep,
clears desired on faulted or open channels, drops released holds,
advances at most one pulse when the rail is on and the sweep is
finished, runs the current watcher, arms the probe watch when a
probe window is open, clears desired again, and drops released
holds. A reason latched in that watcher, or an open coil, opens the
hold before `update` returns. Other channels are left alone. There
is no second pulse. Dropout, short, and under-current leave
`S_PWR_EN` on.

The sweep is not `_holding`. `_dropReleasedHolds` only opens pins
that are holding, so the probe opens its own pin. The probe does not
overlap a pulse. Samples for the probe are drained before the
watcher runs, because the watcher takes the queue for channels it is
watching. After the watcher, the open probe window is armed again.
A `probeMs` of 0 with an empty queue classifies the channel present
in that same `update`. A window that is still open does not consume
samples on the update that opened it.

The detector, the stored pair, and its tests are on the
[solenoid current reference](solenoid-current.md).

## Sequences

A turn-on uses `C_S_1` upward for `capacitorCount`. Zero capacitors
closes `S_EN` on the next `update()` and does not pulse.

```text
wait until chargeMs has elapsed since boot or the last release
C_S_1 .. C_S_N on
P_EN of that channel on
PULSE_T on and S_EN on
wait pulseMs
PULSE_T off, P_EN off, capacitors off, S_EN stays on
```

There is no extra wait after the capacitors are selected. They charge
while they are off the bank.

The lowest waiting index goes first. The next channel waits until
this release, then for whatever charge time is still missing. `SET`
on for a channel that is already holding does not pulse again.

`SET` off of the pulsing channel releases `PULSE_T`, `P_EN`, the
capacitors, and `S_EN`, and stamps the release. `SET` off of a
different channel drops only that `S_EN`.

An accepted `SET` restarts the silence window, including one that
replies `Busy`, and including on for a channel that is already
holding. `GET`, `PING`, `GET_IDENTITY`, `GET_FAULT`, `RESET_SOLENOID`,
`CHECK_SOLENOIDS`, `GET_SOLENOID_CYCLE`, `GET_SOLENOID_TOTALS`, a
`SET` of a faulted channel, and a `SET` of a disconnected channel do
not. A rejected index or level does not. The window also starts on
the first `update()`. When it elapses, every desired bit clears,
which aborts a pulse the same way `SET` off does. An open coil stays
disconnected.

## Presence and the hold rail

`_servicePowerAndSweep` runs near the start of `update`. If any
channel holds `kSolenoidFaultNoPower` (4) or
`kSolenoidFaultPowerLost` (5), it drives `S_PWR_EN` low, opens every
hold, and completes a waiting check. A pulse that is still running
is released the same way as a turn-off: capacitors, `PULSE_T`,
`P_EN`, and that channel's `S_EN` all open. A low `holdRailGood`
while the rail is commanded off does not change the reason and does
not start the sweep.

Otherwise, a rail that is off is driven on, `_railSinceMs` is
stamped, `_pgSeen` and `_pgBlankArmed` are cleared, and every
`_seen` bit is cleared. The
first high `holdRailGood` sets `_pgSeen` and starts the sweep when
one is not already finished. A later low, after `_pgSeen`, latches
power-lost on every channel whose reason is still 0, then shuts the
rail off. While `powerGoodBlankMs` is non-zero, a low reading
while `_phase` is pulsing does not latch. `_endPulse` stamps
`_pgBlankAnchor`, and a low reading for `powerGoodBlankMs` after
that does not latch either. A blank of 0 stores the fault on that
pass and opens the pulse. The pulse lifts
the hold rail. This blank is temporary and comes out when a series
diode keeps the pulse off the rail. If power-good is still low at
`powerGoodMs`, the same path latches no-power. A fresh enable that
has never seen power-good is no-power. Channels that already hold
dropout, short, or under-current keep that reason.

The sweep walks the lowest index first. A channel whose reason is
not 0 is marked seen and skipped. Each other channel gets `S_EN` for
`probeMs`. The samples drained at the end of the window are the
reading. Any sample at or above `shortCounts` latches short and opens
the switch on that pass. Otherwise the last sample at or below
`disconnectCounts` sets disconnected and clears desired. No sample,
or a sample above that line, is present. `S_EN` opens, the channel
is seen, and `probeGapMs` passes before the next index. A probe of
0 ms and a gap of 0 ms finish every channel in one `update`. The
loop advances the index every iteration.

A command sweep starts only when a check is wanted, the previous
sweep has finished, power-good has been seen, the rail is on, and
every output is idle. Idle is checked before released holds are
dropped, so the update that opens a hold does not start the sweep.
The next one does. A valve that is desired, holding, or pulsing
keeps its hold. Completing a sweep while a check is wanted sets the
check ready and clears wanted. A power fault completes a waiting
check without probing.

The motherboard is expected to send `SET_SOLENOID` about once a
minute while any output should stay on. This firmware does not send
that repeat.

## Errors

`Rejected` is a bad index or a level other than off or on. The link
maps it to `BadLength`. The desired bits and the silence window stay
as they were.

`Busy` is not a failure. A turn-on was stored. A check was latched. A channel that has not been classified yet has nothing stored beyond that.

Silence is not reported. The holds go off, and the next read says
`off`.

## Configuration

main owns the values. They are listed on the
[architecture reference](architecture.md).

| Field | Constant in `main.cpp` | Role |
| --- | --- | --- |
| `channelCount` | `SOLENOID_COUNT` | Count reported to the host |
| `capacitorCount` | `CAPACITOR_COUNT` | `C_S_1` upward. 0 means hold only |
| `chargeMs` | `CAP_CHARGE_MS` | Idle time before the next pulse |
| `pulseMs` | `PULSE_MS` | How long `PULSE_T` stays on |
| `commandSilenceMs` | `COMMAND_SILENCE_MS` | Off after the last accepted set |
| `probeMs` | `PROBE_MS` | Hold time for one presence sample. 0 finishes in that `update` |
| `probeGapMs` | `PROBE_GAP_MS` | Idle gap before the next channel |
| `powerGoodMs` | `POWER_GOOD_MS` | Low power-good after a fresh enable latches no-power |
| `powerGoodBlankMs` | `POWER_GOOD_BLANK_MS` | Non-zero ignores a low power-good during a pulse and for this long after the switches open. Zero stores the fault on that pass. Temporary, until a series diode keeps the pulse off the rail |

`kCapacitorSlots` is 3, shared with `AvrSolenoidPort::kCapacitorCount`.
A `channelCount` above `SolenoidCurrent::kChannelSlots` (4) is stored
as 4.

## Tests

`test/test_desktop/test_solenoid.cpp` drives `FakeSolenoidPort`.
`test/test_desktop/test_module_link.cpp` checks the framed replies.
`runSolenoidTests()` is called from the link file's `main()`.

| Test | Path |
| --- | --- |
| `testTurnOnPulsesThenHolds` | Charge wait with the bank off, then caps, `P_EN`, `PULSE_T` with `S_EN`, the width, then cleanup with `S_EN` left on. `Busy` while pulsing, then `Ok` `on` |
| `testSecondChannelWaitsForItsOwnCharge` | The second channel starts only after the first release plus its own charge time |
| `testChargeAlreadyElapsedFiresWithoutAnotherWait` | A late command selects the capacitors on that step |
| `testSetOnWhileHoldingDoesNotPulse` | A repeat on leaves the pulse switches off |
| `testSetOffMidPulseReleasesAndStamps` | Off replies `Ok` `off`, then releases the bank and the hold. The next channel waits from that stamp |
| `testSetOffOfHoldingChannelDuringAnotherPulse` | Off drops only that hold |
| `testNoCapacitorsCloseHoldOnly` | Capacitor count 0 closes `S_EN` and leaves the pulse switches off |
| `testThirdCapacitorStaysOff` | Two capacitors never drive `C_S_3` |
| `testRejectedSetDoesNotRestartSilence` | Level 2 and a bad index leave the deadline where it was |
| `testReadDoesNotRestartSilence` | `state()` does not move the deadline |
| `testAcceptedSetRestartsSilence` | On for a channel that is already holding moves the deadline |
| `testSilenceAbortsAPulse` | The deadline releases the bank and the hold |
| `testTimesWrap` | Charge and silence across the millisecond wrap |
| `testOffOfTheActiveChannelLetsTheNextRun` | Off for the pulsing channel lets the queued channel run, and the first stays off |
| `testBootSilenceLeavesHoldsOff` | No command: the rail comes on, the channels stay off |
| `testQuietChannelReportsItsHoldDuringAPulse` | A holding channel stays `on` while another is pulsing. A quiet channel stays `off` |
| `testFaultDropsTheHold` | A dropout on the step that closes the hold opens it again and reports `fault`. The hold rail stays on |
| `testSetOnWhileFaultedDoesNotPulseOrRestartSilence` | On for a faulted channel does not pulse and does not move the other channel's deadline |
| `testSetOffWhileFaultedStaysFault` | Off while faulted still reports `fault` |
| `testResetThenSetOnPulses` | `reset` reports `off`. The next on closes the hold |
| `testStoredFaultIsNotPulsed` | A stored dropout is not pulsed. The next channel still holds |
| `testOnWaitsOutTheProveWindow` | The hold is already on, and the reply stays `Busy` until `settleMs + underLimitMs` |
| `testProbePresentCoilEndsOff` | A 20 ms probe with current ends `off`. The pulse switches stay off. The next channel is still `Busy` |
| `testProbeWithoutASampleIsPresent` | An empty queue at the end of the window is present and `off` |
| `testProbeOpenCoilIsDisconnected` | A sample at the open-coil line is `disconnected`, reason 0, EEPROM still `0xFF`. The 15 minute window leaves it |
| `testProbeMidBandIsPresent` | A sample between the floors is `off`, reason 0 |
| `testProbeShortOpensEarly` | One short sample opens that hold before the window ends and latches short. The rail stays on |
| `testSetDuringSweepPulsesAfterIt` | `SET` on during the sweep stays `Busy`. The pulse starts once the sweep has finished and the charge time has elapsed |
| `testProbeSkipsALatchedFault` | A stored dropout is not energized. The next clear channel is |
| `testNoPowerAfterOneSecond` | Power-good still low at 999 ms leaves the channels `Busy`. At 1 s they latch no-power, the rail is driven low, and the pair is stored |
| `testPowerGoodRiseThenFall` | Power-good rising starts the probe. A later fall latches power-lost on that pass |
| `testPulsePowerGoodDipRecovers` | Power-good low for the pulse, and high again inside the blank, leaves the channel clear. The pulse finishes, the hold stays, and the rail stays on |
| `testPulsePowerGoodDipThatStaysLow` | Power-good still low when the blank ends stores power-lost, drives the rail low, and opens the hold |
| `testPowerFaultDuringPulseOpensThePulse` | A blank of 0 stores power-lost during the pulse. The capacitors, `PULSE_T`, `P_EN`, and `S_EN` open on that pass and stay open |
| `testHoldingPowerGoodFallAfterTheBlank` | A fall while holding, after the blank, stores power-lost on that pass |
| `testStoredPowerFaultLeavesTheRailOff` | A stored no-power image reports `fault` before `update`, and the rail stays off |
| `testPowerFaultResetRestoresTheRail` | Reset of one power fault leaves the rail off. Reset of the last one turns it on. A fresh enable that never sees power-good is no-power. A rise and a fall is power-lost. A low pin while the rail is commanded off does not change the reason |
| `testCheckWaitsAndCanClearDisconnected` | A check waits while a hold is on, then runs once every output is off and clears an open coil when current is present |
| `testSecondCheckDoesNotRestart` | A second check during a sweep does not start again at channel 0 |
| `testHoldDisconnectAndUnderBands` | Zeros for 30 ms open the coil with a blank stored pair. A mid-band level latches under-current. `SET` while disconnected does not pulse and does not move the other channel's silence |
| `testClearChannelAnswersOffWhilePowerFaultRemains` | A blank pair answers `off` before `update` while the other three store power-lost. The rail stays off, EEPROM is unchanged, and the fault list keeps `none` on the blank channel. `SET` on answers `off` and does not close the hold. After the last power fault is reset the rail turns on, the coil check leaves that channel `off`, and a later on still obeys the silence window |
| `testSolenoidFramesAndRejects` | Count, `Busy` before any `update`, and `BadLength` for a bad length, index, or level. A rejected set leaves the channel `Busy` |
| `testSolenoidCountWhilePulsing` | Count stays 4 during a pulse. A quiet channel is `off`. After cleanup the channel is `on`. Set off replies `off` before the pin drops |

```text
C:\Users\Nathan\.platformio\penv\Scripts\platformio.exe test -e native
```

## Source

- `lib/Logic/SolenoidBank.h`
- `lib/Logic/SolenoidBank.cpp`
- `lib/Interfaces/ISolenoidPort.h`
- `lib/Drivers/AvrSolenoidPort.h`
- `lib/Drivers/AvrSolenoidPort.cpp`
- `test/test_desktop/test_solenoid.cpp`
- `test/test_desktop/fakes/FakeSolenoidPort.h`
- `lib/Logic/SolenoidCurrent.h`
- `lib/Logic/SolenoidCurrent.cpp`
