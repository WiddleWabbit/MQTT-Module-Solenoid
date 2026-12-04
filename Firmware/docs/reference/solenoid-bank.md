# Solenoid bank reference

[Home](../home.md) · Guide: [Solenoid bank](../solenoid-bank.md)

## Purpose

Turn sprinkler channels on with a capacitor pulse and hold them from
the buck. Turn them off by dropping the hold. One pulse runs at a
time. The first `update()` drives `S_PWR_EN` on, and every later
`update()` leaves that rail on. `S_EN` connects the rail to a channel when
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
| `setChannelHold` | `S_EN_1` .. `S_EN_4` |
| `setChannelPulse` | `P_EN_1` .. `P_EN_4` |
| `setCapacitor` | `C_S_1` .. `C_S_3` |
| `setPulseTie` | `PULSE_T` |

Wire index 0 is channel 1. The count command returns `channelCount`.
A reported state is `off` (0), `on` (1), or `fault` (3).
`disconnected` is not used.

## States

```text
off        desired clear. The hold is off after the next update.
waiting    desired on, charge time still missing. Pulse switches off.
pulsing    capacitors, P_EN, PULSE_T, and S_EN on for that channel.
holding    desired on, pulse switches off, S_EN left on.
```

`state()` and `setDesired()`:

| Condition | Access | Wire state |
| --- | --- | --- |
| index outside the count, or level other than 0 or 1 | `Rejected` | the link replies `BadLength` |
| latched current fault | `Ok` | `fault` |
| desired off | `Ok` | `off` |
| desired on, not yet holding | `Busy` | the link replies `Busy` |
| holding | `Ok` | `on` |

`on` is reported only once `_holding` is set. That bit is set when
the pulse cleans up and `S_EN` is left on. From the stored turn-on
until then — the charge wait, a wait behind another channel, and the
whole pulse — `state()` and a further turn-on return `Busy`. During
the pulse `S_EN` is already closed, and the reply is still `Busy`
with an empty payload. The host retries `Busy` only a few times, so
the desired bit is kept and the pulse still finishes. A later
`GET_SOLENOID_STATE` reports `on` once that channel is holding.

`SET` off is `Ok` and `off` before the pins move. The next `update()`
drops them.

`SET` on or off while a fault is latched is `Ok` and `fault`. The
level is not stored, and the silence window is not restarted.
`reset` clears the RAM reason, clears desired, and returns `Ok` and
`off`. The silence window stays. The pin drops on the next `update()`
if it was on. A bad index is `Rejected`.

## Faults

`update` opens the clock, clears desired on faulted channels, drops
released holds, advances at most one channel, runs the current
watcher, clears desired again, and drops released holds. A reason
latched in that watcher opens the hold before `update` returns.
Other channels are left alone. There is no second pulse.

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
`GET_SOLENOID_CYCLE`, `GET_SOLENOID_TOTALS`, and a `SET` of a faulted
channel do not. A rejected index or level
does not. The window also starts on the first `update()`.
When it elapses, every desired bit clears, which aborts a pulse the
same way `SET` off does.

The motherboard is expected to send `SET_SOLENOID` about once a
minute while any output should stay on. This firmware does not send
that repeat.

## Errors

`Rejected` is a bad index or a level other than off or on. The link
maps it to `BadLength`. The desired bits and the silence window stay
as they were.

`Busy` is not a failure. The command was stored.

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
| `testFaultDropsTheHold` | A dropout on the step that closes the hold opens it again and reports `fault` |
| `testSetOnWhileFaultedDoesNotPulseOrRestartSilence` | On for a faulted channel does not pulse and does not move the other channel's deadline |
| `testSetOffWhileFaultedStaysFault` | Off while faulted still reports `fault` |
| `testResetThenSetOnPulses` | `reset` reports `off`. The next on closes the hold |
| `testStoredFaultIsNotPulsed` | A stored dropout is not pulsed. The next channel still holds |
| `testSolenoidFramesAndRejects` | Count, off, `Busy`, and `BadLength` for a bad length, index, or level. A rejected set leaves the channel `Busy` |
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
