# Module link reference

[Home](../home.md) · Guide: [Module link](../module-link.md)

## Purpose

Slave side of the module protocol for one solenoid module. It accepts
an address while MOD is low, then identifies as the type and firmware
version it was given, with protocol version 1. Solenoid commands read
and command the bank it was given.

Frame layout, CRC-8/SMBus, and command bytes are in
`lib/Interfaces/ModuleProtocol.h`. If this page and that header
disagree, the header wins. When a channel is `Busy`, and how a pulse
runs, are on the [solenoid bank reference](solenoid-bank.md).

## Classes

`ModuleLink(IModuleSlavePort& port, SolenoidBank& bank, uint16_t typeId, uint16_t firmwareVersion)`
binds the port and the bank, and registers the master-write handler.
The slave stays off. Copy and assignment are deleted.

`update(bool modIsLow)` is the call `loop` makes. It does not step the
bank.

The port methods the link uses are `enable`, `disable`, `setAddress`,
`setReply`, and `setMasterWriteHandler`. `setReply` copies the bytes
before it returns. The bank methods are `count`, `state`, `setDesired`,
`reset`, `requestCheck`, `readFault`, `readCycle`, and `readTotals`.

## States

`kUnconfiguredAddress` is `0x0A`.

```text
boot, MOD high          slave off; stored address is 0x0A
MOD low                 enable 0x0A once
MOD low again           no second enable
MOD high, no address    disable once
MOD low after that      enable 0x0A again
SET_ADDRESS accepted    setAddress(new); stay enabled; assigned
MOD high after that     stay enabled at the new address
```

## Sequences

A master write is checked in this order:

1. A null buffer, or fewer than `kMinFrameBytes` (3), replies `BadLength`.
2. The length byte must be from 2 through `2 + kMaxPayload`, and the buffer size must be that length plus one. Otherwise `BadLength`.
3. CRC-8/SMBus over the bytes the length covers must match the CRC byte. Otherwise `BadCrc`, and the address stays as it is.
4. The command runs.

A reply is `kMaxFrameBytes` (19) long. The real frame comes first. The
rest is `0xFF`. `SET_ADDRESS`, accepted or refused as an address, queues
no reply.

On the AVR the handler runs from the TWI interrupt. On the desktop,
`FakeModuleSlavePort::deliver` calls it. It finishes inside
`kClockStretchMaxMs`. A solenoid command only latches or reads. The
main steps the bank from `loop()`.

## Commands

| Command | When | Result |
| --- | --- | --- |
| `PING` | empty payload | status `Ok`, empty payload. Worked reply starts `02 00 2A` |
| `PING` | any payload | `BadLength` |
| `GET_IDENTITY` | empty payload | type, protocol 1, firmware version |
| `GET_IDENTITY` | any payload | `BadLength` |
| `SET_ADDRESS` | enabled, not yet assigned, one payload byte, address `0x10`–`0x6F` | `setAddress`, no reply. Slot 1 is `03 03 10 F2` |
| `SET_ADDRESS` | payload length is not 1 | `BadLength`, no commit |
| `SET_ADDRESS` | disabled, already assigned, or address outside `0x10`–`0x6F` | no reply, no commit |
| `GET_SOLENOID_COUNT` | empty payload | `Ok` and one byte, the bank count, including during a pulse |
| `GET_SOLENOID_COUNT` | any payload | `BadLength` |
| `GET_SOLENOID_STATE` | one byte, index inside the count, desired off and already classified | `Ok`, then index and `off` |
| `GET_SOLENOID_STATE` | one byte, holding and proven | `Ok`, then index and `on` |
| `GET_SOLENOID_STATE` | one byte, a current fault is latched, including before the first `update` when the reason was stored | `Ok`, then index and `fault` |
| `GET_SOLENOID_STATE` | one byte, open coil | `Ok`, then index and `disconnected` |
| `GET_SOLENOID_STATE` | one byte, no latched reason, while any channel holds no-power or power-lost | `Ok`, then index and `off`. Includes before the first `update` |
| `GET_SOLENOID_STATE` | one byte, not yet classified, or desired on and not yet proven, including during the pulse | `Busy`, empty payload. `on` is sent only once the hold is proven |
| `GET_SOLENOID_STATE` | length other than 1, or index outside the count | `BadLength` |
| `SET_SOLENOID` | index and `off` | stores off, `Ok`, then index and `off`. The next bank step drops the pins |
| `SET_SOLENOID` | index and `on`, already holding | stores on, `Ok`, then index and `on`. No second pulse |
| `SET_SOLENOID` | index and `on`, holding not yet proven, including during the pulse and before the channel is classified | stores on, `Busy`, empty payload |
| `SET_SOLENOID` | index and `on`, no latched reason, while any channel holds no-power or power-lost | does not store, `Ok`, then index and `off`. Silence stays |
| `SET_SOLENOID` | length other than 2, level other than `off` or `on`, or index outside the count | `BadLength`, desired bits unchanged |
| `SET_SOLENOID` | channel already faulted, level `off` or `on` | `Ok`, then index and `fault`. Desired and the silence window stay |
| `SET_SOLENOID` | channel disconnected, level `off` or `on` | `Ok`, then index and `disconnected`. Desired and the silence window stay |
| `GET_FAULT` | empty payload, and the record list fits in `kMaxPayload` | `Ok`, then one record per channel: reason, then index |
| `GET_FAULT` | any payload | `BadLength` |
| `GET_FAULT` | a count above `kChannelSlots` | Stored as four channels. The list fits, so the reply is `Ok` |
| `RESET_SOLENOID` | one byte, index inside the count | clears that RAM reason and the open-coil flag, marks the channel seen, `Ok`, then index and `off` |
| `CHECK_SOLENOIDS` (`0x56`) | empty payload | `Busy` while the sweep that command started is still owed, including while a valve is on. `Ok` and an empty payload once that sweep has finished. A second request does not restart a sweep that is already waiting |
| `CHECK_SOLENOIDS` | any payload | `BadLength`. A check that was already wanted stays wanted |
| `RESET_SOLENOID` | length other than 1, or index outside the count | `BadLength` |
| `GET_SOLENOID_CYCLE` | one byte, index inside the count, including during a pulse | `Ok` and 16 bytes. Layout is on the [solenoid current reference](solenoid-current.md). Does not restart silence |
| `GET_SOLENOID_CYCLE` | length other than 1, or index outside the count | `BadLength` |
| `GET_SOLENOID_TOTALS` | one byte, index inside the count, including during a pulse | `Ok` and 16 bytes. Same page. Does not restart silence |
| `GET_SOLENOID_TOTALS` | length other than 1, or index outside the count | `BadLength` |
| `ECHO`, any other command | | `UnknownCmd` |

Identity payload, big-endian: type high, type low, `kProtocolVersion`,
firmware high, firmware low. `kIdentityPayloadLen` is 5. main
passes board revision 1 and firmware revision 6, packed as `0x0106`.
For `kTypeSolenoidModule` and protocol 1 the worked frame is
`07 00 01 00 01 01 06 1D`. The desktop identity test uses firmware
`0x0001`, frame `07 00 01 00 01 00 01 1D`.

`SET_ADDRESS` commits from the stop callback, before the motherboard
releases MOD. A later `SET_ADDRESS` is ignored. `0x00` is not an
assignable address. `isAssignableAddress` accepts `kMinAssignedAddress`
through `kMaxAssignedAddress`.

A level other than `off` or `on` is rejected in the link, before
`setDesired`. An index outside the count is rejected by the bank. Both
replies are `BadLength`.

## Errors

| Status | Constant | When |
| --- | --- | --- |
| `Ok` | `kStatusOk` (`0x00`) | PING, identity, the count, a fault list, or a committed solenoid state |
| `BadCrc` | `kStatusBadCrc` (`0x01`) | CRC byte does not match |
| `UnknownCmd` | `kStatusUnknownCmd` (`0x02`) | Command this type does not implement |
| `BadLength` | `kStatusBadLength` (`0x03`) | Short frame, length mismatch, a payload length the command rejects, a bad index, or a level other than off or on |
| `Busy` | `kStatusBusy` (`0x04`) | That channel is not yet classified, or it is desired on and not yet proven, including during its pulse. A channel with no latched reason answers `off` instead while any channel holds no-power or power-lost. Also `CHECK_SOLENOIDS` while its sweep is still owed. Empty payload. `on` is sent only once the hold is proven |
| `Unsupported` | `kStatusUnsupported` (`0x05`) | `GET_FAULT` record list longer than `kMaxPayload` |

A refused `SET_ADDRESS` leaves the address in place and queues no
status. `Unsupported` is sent when a `GET_FAULT` list would not fit
in `kMaxPayload`. The bank stores at most `kChannelSlots` (4), so the
list is 8 bytes and the status is not used on this board.

## Configuration

`typeId` and `firmwareVersion` are constructor arguments. main
passes `MODULE_TYPE` and `FIRMWARE_VERSION`, listed on the
[architecture reference](architecture.md). `GET_IDENTITY` reports the
values it was given. The bank's times and counts are on that same
page.

## Tests

`test/test_desktop/test_module_link.cpp` drives `FakeModuleSlavePort`
and a `SolenoidBank` on `FakeSolenoidPort`, `FakeSolenoidSense`, and
`FakeEeprom`. The bank's own cases are on the
[solenoid bank reference](solenoid-bank.md). The watcher cases are
on the [solenoid current reference](solenoid-current.md). `main()` in
the link file calls `runSolenoidTests()` and `runSolenoidCurrentTests()`.

| Test | Path |
| --- | --- |
| `testCrc8SmbusCheckValue` | ASCII `123456789` returns `0xF4` |
| `testBootWithModHighLeavesSlaveDisabled` | MOD high at boot leaves the slave off |
| `testModLowEnablesUnconfiguredAddressAndModHighDisables` | `0x0A` follows MOD until assignment. A second call at the same level does not enable or disable again. MOD low after a disable enables `0x0A` again |
| `testPingReplyMatchesWorkedFrame` | `02 00 2A` and 19-byte `0xFF` pad |
| `testIdentityReportsSolenoidModule` | Type `0x0100`, protocol 1, firmware `0x0001`, CRC `0x1D` |
| `testSuppliedFirmwareVersion` | Identity uses the constructor values (type `0x00AB`, firmware `0x1234`) |
| `testSetAddressCommitsAndSurvivesModHigh` | Request `03 03 10 F2`. A write while off does not commit. Then commit `0x10`, ignore `0x11`, stay on after MOD rises, and still answer PING |
| `testSetAddressAcceptsTopOfRange` | `0x6F` commits and queues no reply |
| `testSetAddressRejectsBadCrcAndIllegalAddresses` | Bad CRC, `0x00`, `0x0A`, and `0x70` stay at `0x0A` |
| `testUnknownCommandAndMalformedFrames` | `ECHO`, a null buffer, a truncated frame, an extra byte, a bad CRC, PING with a payload, empty `SET_ADDRESS` |
| `testGetFaultWhenClear` | `GET_FAULT` lists `00 00 00 01 00 02 00 03` |
| `testFaultFramesAndReset` | Channel 1 stored dropout. State and set reply `fault` and the hold stays off. Reset replies `off` and the next fault list is clear. A bad index or length is `BadLength` |
| `testGetFaultRejectsPayloadAndOversize` | A payload is `BadLength`. A count of 16 is stored as 4 and the fault list is the four clear records |
| `testCycleAndTotalsFrames` | An empty cycle and totals record are 16 zero bytes for index 0. A missing index, an extra byte, or index 4 is `BadLength` for both |
| `testCycleReadDuringPulseDoesNotRestartSilence` | Both reads answer during the pulse. After the hold commits, the cycle is live and the totals count one hold. The original 15 minute window still opens the hold |
| `testEnumerationSequence` | PING, assign `0x10`, MOD high, PING, identity |
| `testSolenoidFramesAndRejects` | Count, `Busy` before any bank `update`, and `BadLength` for a bad length, index, or level. A rejected set leaves the channel `Busy` |
| `testCheckSolenoidsFrame` | An empty check before any `update` is `Busy`. A one-byte payload is `BadLength` and leaves the check wanted. The 0 ms startup sweep satisfies it, and the next check is `Ok` with an empty payload. State 0 is then `off` |
| `testClearChannelStateWhilePowerFaultRemains` | Channel 0 is blank and channels 1–3 store power-lost. State 0 is `off`, state 1 is `fault`, and `SET` on answers `off` with the hold rail still off. `GET_FAULT` is `00 00 05 01 05 02 05 03`. The blank EEPROM pair stays `0xFF` |
| `testSolenoidCountWhilePulsing` | Count stays 4 during a pulse. A quiet channel is `off`. After cleanup the channel is `on`. Set off replies `off` before the pin drops |

```text
C:\Users\Nathan\.platformio\penv\Scripts\platformio.exe test -e native
```

## Source

- `lib/Logic/ModuleLink.h`
- `lib/Logic/ModuleLink.cpp`
- `test/test_desktop/test_module_link.cpp`
- `test/test_desktop/fakes/FakeModuleSlavePort.h`
