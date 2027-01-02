#include "SolenoidBank.h"


// ========== Construction ==========

/**
 * Binds the port and copies the settings. The constructor does not
 * touch the pins, because globals run before the chip is ready.
 *
 * @param port Hold rail and the channel, capacitor, and pulse switches.
 * @param sense Current samples. Started by main, not by the bank.
 * @param eeprom Fault image. Two bytes per channel from address 0.
 * @param config Counts and times. Copied. Counts above the board's
 *        switches are clamped.
 * @param senseConfig Current thresholds. Copied into the watcher.
 */
SolenoidBank::SolenoidBank(ISolenoidPort& port, ISolenoidSense& sense,
                           IEeprom& eeprom, const SolenoidConfig& config,
                           const SolenoidSenseConfig& senseConfig)
  : _port(port),
    _sense(sense),
    _current(sense, eeprom, config.channelCount, senseConfig),
    _channelCount(config.channelCount),
    _capacitorCount(config.capacitorCount),
    _chargeMs(config.chargeMs),
    _pulseMs(config.pulseMs),
    _silenceMs(config.commandSilenceMs),
    _probeMs(config.probeMs),
    _probeGapMs(config.probeGapMs),
    _powerGoodMs(config.powerGoodMs),
    _powerGoodBlankMs(config.powerGoodBlankMs),
    _disconnectCounts(senseConfig.disconnectCounts),
    _shortCounts(senseConfig.shortCounts),
    _active(0),
    _sweepIndex(0),
    _pulseStartedMs(0),
    _lastReleaseMs(0),
    _silenceAnchor(0),
    _railSinceMs(0),
    _pgBlankAnchor(0),
    _sweepSinceMs(0),
    _probeLastCounts(0),
    _phase(Phase::Idle),
    _sweepPhase(SweepPhase::Idle),
    _booted(false),
    _silenceRestarted(false),
    _railOn(false),
    _pgSeen(false),
    _pgBlankArmed(false),
    _sweepActive(false),
    _sweepDone(false),
    _checkWanted(false),
    _checkReady(false),
    _probeSawSample(false),
    _probeSawShort(false)
{
  if (_channelCount > SolenoidCurrent::kChannelSlots)
  {
    _channelCount = SolenoidCurrent::kChannelSlots;
  }
  if (_capacitorCount > kCapacitorSlots)
  {
    _capacitorCount = kCapacitorSlots;
  }
  for (uint8_t index = 0; index < SolenoidCurrent::kChannelSlots; ++index)
  {
    _desired[index] = false;
    _holding[index] = false;
    _seen[index] = false;
  }
}


// ========== Public API ==========

/**
 * Services the hold rail and the presence sweep, drops holds that
 * are no longer wanted, and advances at most one pulse. The first
 * call starts the charge clock and the silence window. A pulse
 * waits until the sweep has classified every channel.
 *
 * @param nowMs Milliseconds from the same clock as the last call.
 *        Unsigned wrap is valid.
 * @return Nothing.
 */
void SolenoidBank::update(uint32_t nowMs)
{
  _openClock(nowMs);
  _servicePowerAndSweep(nowMs);
  _applyFaults();
  _dropReleasedHolds();
  if (_railOn && _sweepDone && !_sweepActive)
  {
    _advance(nowMs);
  }
  _current.update(nowMs, _holding);
  _armProbeWatch();
  _applyFaults();
  _dropReleasedHolds();
}

/**
 * Reports the channel count from the settings.
 *
 * @return Channel count, 0..SolenoidCurrent::kChannelSlots.
 */
uint8_t SolenoidBank::count() const
{
  return _channelCount;
}

/**
 * Reports one channel. Fault when a current fault is latched.
 * Disconnected when the coil is open. Off when this channel has no
 * stored reason and any channel holds a power fault, including
 * before the sweep can run. Busy until the sweep has classified it,
 * and Busy again until a committed hold has stayed clear through
 * the prove window. Off when it is not wanted. On when that window
 * has passed. Rejected when the index is outside the count.
 *
 * @param index Zero-based channel.
 * @return Access and, when Ok, the wire state.
 */
SolenoidView SolenoidBank::state(uint8_t index) const
{
  return _view(index);
}

/**
 * Stores on or off for one channel and restarts the silence window.
 * Off is Ok once the channel has been classified, and Ok while a
 * power fault holds the rail off. On is Busy until the hold has
 * been proved, or Ok when that channel is already proved on. On
 * while any channel holds a power fault answers off and does not
 * store the level or restart the window. A faulted channel answers
 * fault. An open coil answers disconnected. Neither stores the
 * level or restarts the window. A bad index or a level other than
 * off or on is Rejected and does not restart the window.
 *
 * @param index Zero-based channel.
 * @param level kSolenoidStateOff or kSolenoidStateOn.
 * @return Access and, when Ok, the wire state.
 */
SolenoidView SolenoidBank::setDesired(uint8_t index, uint8_t level)
{
  SolenoidView rejected;
  rejected.access = SolenoidAccess::Rejected;
  rejected.state = module_protocol::kSolenoidStateOff;
  if (index >= _channelCount)
  {
    return rejected;
  }
  if (level != module_protocol::kSolenoidStateOff &&
      level != module_protocol::kSolenoidStateOn)
  {
    return rejected;
  }
  if (_current.reason(index) != module_protocol::kFaultNone ||
      _current.disconnected(index))
  {
    return _view(index);
  }
  if (level == module_protocol::kSolenoidStateOn && _anyPowerFault())
  {
    return _view(index);
  }
  _desired[index] = level == module_protocol::kSolenoidStateOn;
  _silenceRestarted = true;
  return _view(index);
}

/**
 * Clears one channel's fault and open-coil flag and leaves it off.
 * The pin drops on the next update. The silence window stays
 * where it is. A bad index is Rejected. The reply is off. A later
 * rail restart classifies the channel again.
 *
 * @param index Zero-based channel.
 * @return Access and, when Ok, the wire state.
 */
SolenoidView SolenoidBank::reset(uint8_t index)
{
  SolenoidView rejected;
  rejected.access = SolenoidAccess::Rejected;
  rejected.state = module_protocol::kSolenoidStateOff;
  if (index >= _channelCount)
  {
    return rejected;
  }
  _current.reset(index);
  _desired[index] = false;
  _seen[index] = true;
  return _view(index);
}

/**
 * Latches a presence sweep. The first reply is Busy. A later
 * call is Ok once that sweep has finished, including a sweep
 * that was already running. A second call while one is waiting
 * does not start another. Ok has an empty payload.
 *
 * @return Busy while the sweep is still owed, otherwise Ok.
 */
SolenoidAccess SolenoidBank::requestCheck()
{
  if (_checkReady)
  {
    _checkReady = false;
    return SolenoidAccess::Ok;
  }
  _checkWanted = true;
  return SolenoidAccess::Busy;
}

/**
 * Writes the GET_FAULT payload. One record per channel.
 *
 * @param dest Destination. Not retained.
 * @return Payload length in bytes.
 */
uint8_t SolenoidBank::readFault(uint8_t* dest) const
{
  return _current.readFault(dest);
}

/**
 * Writes the GET_SOLENOID_CYCLE payload for one channel.
 *
 * @param index Zero-based channel.
 * @param dest Destination. Not retained.
 * @return Payload length, or 0 when the index is outside the count.
 */
uint8_t SolenoidBank::readCycle(uint8_t index, uint8_t* dest) const
{
  return _current.readCycle(index, dest);
}

/**
 * Writes the GET_SOLENOID_TOTALS payload for one channel.
 *
 * @param index Zero-based channel.
 * @param dest Destination. Not retained.
 * @return Payload length, or 0 when the index is outside the count.
 */
uint8_t SolenoidBank::readTotals(uint8_t index, uint8_t* dest) const
{
  return _current.readTotals(index, dest);
}


// ========== Clock and holds ==========

/**
 * Starts the clocks on the first call. An accepted set since the
 * previous call restarts silence. Otherwise a finished window
 * clears every desired bit.
 *
 * @param nowMs Milliseconds from update.
 * @return Nothing.
 */
void SolenoidBank::_openClock(uint32_t nowMs)
{
  if (!_booted)
  {
    _booted = true;
    _lastReleaseMs = nowMs;
    _silenceAnchor = nowMs;
  }
  if (_silenceRestarted)
  {
    _silenceAnchor = nowMs;
    _silenceRestarted = false;
    return;
  }
  if (static_cast<uint32_t>(nowMs - _silenceAnchor) < _silenceMs)
  {
    return;
  }
  for (uint8_t index = 0; index < _channelCount; ++index)
  {
    _desired[index] = false;
  }
}

/**
 * Turns off holds whose desired bit is clear.
 *
 * @return Nothing.
 */
void SolenoidBank::_dropReleasedHolds()
{
  for (uint8_t index = 0; index < _channelCount; ++index)
  {
    if (_holding[index] && !_desired[index])
    {
      _holding[index] = false;
      _port.setChannelHold(index, false);
    }
  }
}

/**
 * Reports whether the bank has been idle long enough to pulse.
 *
 * @param nowMs Milliseconds from update.
 * @return True when no charge wait remains, or when no capacitors
 *         are in use.
 */
bool SolenoidBank::_chargeReady(uint32_t nowMs) const
{
  if (_capacitorCount == 0)
  {
    return true;
  }
  return static_cast<uint32_t>(nowMs - _lastReleaseMs) >= _chargeMs;
}

/**
 * Finds the lowest channel that is wanted and not holding.
 *
 * @return Channel index, or -1.
 */
int8_t SolenoidBank::_nextChannel() const
{
  for (uint8_t index = 0; index < _channelCount; ++index)
  {
    if (_desired[index] && !_holding[index])
    {
      return static_cast<int8_t>(index);
    }
  }
  return -1;
}


// ========== Pulse ==========

/**
 * Ends the pulse that is running, or starts the lowest channel
 * that is wanted and not yet holding.
 *
 * @param nowMs Milliseconds from update.
 * @return Nothing.
 */
void SolenoidBank::_advance(uint32_t nowMs)
{
  if (_phase == Phase::Pulsing)
  {
    const uint32_t pulsed = static_cast<uint32_t>(nowMs - _pulseStartedMs);
    if (!_desired[_active])
    {
      _endPulse(nowMs, false);
    }
    else if (pulsed >= _pulseMs)
    {
      _endPulse(nowMs, true);
    }
    else
    {
      return;
    }
  }

  const int8_t next = _nextChannel();
  if (next < 0 || !_chargeReady(nowMs))
  {
    return;
  }
  _beginPulse(static_cast<uint8_t>(next), nowMs);
}

/**
 * Closes the hold, or connects the capacitors and fires the pulse.
 *
 * @param index Channel to turn on.
 * @param nowMs Milliseconds from update.
 * @return Nothing.
 */
void SolenoidBank::_beginPulse(uint8_t index, uint32_t nowMs)
{
  if (_capacitorCount == 0)
  {
    _port.setChannelHold(index, true);
    _holding[index] = true;
    return;
  }

  // The capacitors are already charging while they sit off the bank.
  // Selecting them does not add another wait.
  for (uint8_t cap = 0; cap < _capacitorCount; ++cap)
  {
    _port.setCapacitor(cap, true);
  }
  _port.setChannelPulse(index, true);
  _port.setPulseTie(true);
  _port.setChannelHold(index, true);
  _active = index;
  _pulseStartedMs = nowMs;
  _phase = Phase::Pulsing;
}

/**
 * Turns the pulse switches off and stamps the release. keepHold
 * leaves the channel hold on when that channel is still wanted.
 *
 * @param nowMs Milliseconds from update. Becomes the release time.
 * @param keepHold True to leave the hold switch on.
 * @return Nothing.
 */
void SolenoidBank::_endPulse(uint32_t nowMs, bool keepHold)
{
  _port.setPulseTie(false);
  _port.setChannelPulse(_active, false);
  for (uint8_t cap = 0; cap < _capacitorCount; ++cap)
  {
    _port.setCapacitor(cap, false);
  }
  if (keepHold && _desired[_active])
  {
    _holding[_active] = true;
  }
  else
  {
    _port.setChannelHold(_active, false);
    _holding[_active] = false;
  }
  _lastReleaseMs = nowMs;
  _pgBlankAnchor = nowMs;
  _pgBlankArmed = true;
  _phase = Phase::Idle;
}

/**
 * Builds the view for one in-range or rejected index.
 *
 * @param index Zero-based channel.
 * @return Access and, when Ok, the wire state.
 */
SolenoidView SolenoidBank::_view(uint8_t index) const
{
  SolenoidView view;
  view.access = SolenoidAccess::Rejected;
  view.state = module_protocol::kSolenoidStateOff;
  if (index >= _channelCount)
  {
    return view;
  }
  if (_current.reason(index) != module_protocol::kFaultNone)
  {
    view.access = SolenoidAccess::Ok;
    view.state = module_protocol::kSolenoidStateFault;
    return view;
  }
  if (_current.disconnected(index))
  {
    view.access = SolenoidAccess::Ok;
    view.state = module_protocol::kSolenoidStateDisconnected;
    return view;
  }
  if (_anyPowerFault())
  {
    view.access = SolenoidAccess::Ok;
    return view;
  }
  if (!_seen[index])
  {
    view.access = SolenoidAccess::Busy;
    return view;
  }
  if (!_desired[index])
  {
    view.access = SolenoidAccess::Ok;
    return view;
  }
  if (_holding[index] && _current.proven(index))
  {
    view.access = SolenoidAccess::Ok;
    view.state = module_protocol::kSolenoidStateOn;
    return view;
  }
  view.access = SolenoidAccess::Busy;
  return view;
}

/**
 * Clears the desired bit on every faulted or open channel.
 *
 * @return Nothing.
 */
void SolenoidBank::_applyFaults()
{
  for (uint8_t index = 0; index < _channelCount; ++index)
  {
    if (_current.reason(index) != module_protocol::kFaultNone ||
        _current.disconnected(index))
    {
      _desired[index] = false;
    }
  }
}


// ========== Power and presence ==========

/**
 * Enables the rail, waits out power-good, and runs the sweep.
 * A power-good fault drives the rail low and opens holds.
 *
 * @param nowMs Milliseconds from update.
 * @return Nothing.
 */
void SolenoidBank::_servicePowerAndSweep(uint32_t nowMs)
{
  if (_anyPowerFault())
  {
    _failPower(nowMs);
    return;
  }

  if (!_railOn)
  {
    _port.setHoldRail(true);
    _railOn = true;
    _railSinceMs = nowMs;
    _pgSeen = false;
    _pgBlankArmed = false;
    _sweepDone = false;
    _sweepActive = false;
    _cancelProbePin();
    for (uint8_t index = 0; index < _channelCount; ++index)
    {
      _seen[index] = false;
    }
  }

  if (_port.holdRailGood())
  {
    if (!_pgSeen)
    {
      _pgSeen = true;
      if (!_sweepDone && !_sweepActive)
      {
        _beginSweep();
      }
    }
  }
  else if (!_powerGoodIgnored(nowMs))
  {
    if (_pgSeen)
    {
      _latchPower(module_protocol::kSolenoidFaultPowerLost);
      _failPower(nowMs);
      return;
    }
    if (static_cast<uint32_t>(nowMs - _railSinceMs) >= _powerGoodMs)
    {
      _latchPower(module_protocol::kSolenoidFaultNoPower);
      _failPower(nowMs);
      return;
    }
  }

  _advanceSweep(nowMs);
}

/**
 * Steps the presence sweep. A zero probe and gap finish every
 * channel in this call. A channel that already holds a reason
 * is not energized.
 *
 * @param nowMs Milliseconds from update.
 * @return Nothing.
 */
void SolenoidBank::_advanceSweep(uint32_t nowMs)
{
  if (!_sweepActive)
  {
    if (_checkWanted && _sweepDone && _pgSeen && _railOn && _outputsIdle())
    {
      _beginSweep();
    }
    else
    {
      return;
    }
  }

  for (uint8_t guard = 0; guard <= _channelCount; ++guard)
  {
    if (!_sweepActive)
    {
      return;
    }
    if (_sweepIndex >= _channelCount)
    {
      _finishSweep();
      return;
    }

    if (_sweepPhase == SweepPhase::Idle)
    {
      if (_current.reason(_sweepIndex) != module_protocol::kFaultNone)
      {
        _seen[_sweepIndex] = true;
        _sweepIndex = static_cast<uint8_t>(_sweepIndex + 1U);
        continue;
      }
      _port.setChannelHold(_sweepIndex, true);
      _sweepSinceMs = nowMs;
      _probeSawSample = false;
      _probeSawShort = false;
      _probeLastCounts = 0;
      _sweepPhase = SweepPhase::Energized;
      if (_probeMs > 0)
      {
        return;
      }
    }

    if (_sweepPhase == SweepPhase::Energized)
    {
      const bool asShort = _consumeProbeSamples();
      const uint32_t elapsed = static_cast<uint32_t>(nowMs - _sweepSinceMs);
      if (!asShort && elapsed < _probeMs)
      {
        return;
      }
      _closeProbe(asShort);
      if (_probeGapMs > 0)
      {
        _sweepPhase = SweepPhase::Gap;
        _sweepSinceMs = nowMs;
        return;
      }
      _sweepIndex = static_cast<uint8_t>(_sweepIndex + 1U);
      _sweepPhase = SweepPhase::Idle;
      continue;
    }

    if (_sweepPhase == SweepPhase::Gap)
    {
      const uint32_t elapsed = static_cast<uint32_t>(nowMs - _sweepSinceMs);
      if (elapsed < _probeGapMs)
      {
        return;
      }
      _sweepIndex = static_cast<uint8_t>(_sweepIndex + 1U);
      _sweepPhase = SweepPhase::Idle;
    }
  }

  if (_sweepActive && _sweepIndex >= _channelCount)
  {
    _finishSweep();
  }
}

/**
 * Starts a sweep at channel 0.
 *
 * @return Nothing.
 */
void SolenoidBank::_beginSweep()
{
  _sweepActive = true;
  _sweepDone = false;
  _sweepIndex = 0;
  _sweepPhase = SweepPhase::Idle;
  _probeSawSample = false;
  _probeSawShort = false;
  _probeLastCounts = 0;
}

/**
 * Marks the sweep finished. A check that was waiting becomes ready.
 *
 * @return Nothing.
 */
void SolenoidBank::_finishSweep()
{
  _sweepActive = false;
  _sweepDone = true;
  _sweepPhase = SweepPhase::Idle;
  if (_checkWanted)
  {
    _checkWanted = false;
    _checkReady = true;
  }
}

/**
 * Drains samples for the probe channel. A short sample is remembered.
 *
 * @return True when any sample was at or above the short level.
 */
bool SolenoidBank::_consumeProbeSamples()
{
  SolenoidSample sample;
  while (_sense.take(&sample))
  {
    if (sample.index != _sweepIndex)
    {
      continue;
    }
    _probeSawSample = true;
    _probeLastCounts = sample.counts;
    if (sample.counts >= _shortCounts)
    {
      _probeSawShort = true;
    }
  }
  return _probeSawShort;
}

/**
 * Opens the probe switch and records short, disconnected, or present.
 * A window with no sample is present.
 *
 * @param asShort True when a short sample aborted the window.
 * @return Nothing.
 */
void SolenoidBank::_closeProbe(bool asShort)
{
  const uint8_t index = _sweepIndex;
  if (asShort)
  {
    _current.latchIfClear(index, module_protocol::kSolenoidFaultShort);
    _desired[index] = false;
  }
  else if (_probeSawSample && _probeLastCounts <= _disconnectCounts)
  {
    _current.setDisconnected(index, true);
    _desired[index] = false;
  }
  else
  {
    _current.setDisconnected(index, false);
  }
  _seen[index] = true;
  _port.setChannelHold(index, false);
}

/**
 * Turns the probe switch off when a sweep is energizing one channel.
 *
 * @return Nothing.
 */
void SolenoidBank::_cancelProbePin()
{
  if (_sweepActive && _sweepPhase == SweepPhase::Energized &&
      _sweepIndex < _channelCount)
  {
    _port.setChannelHold(_sweepIndex, false);
  }
}

/**
 * Latches one power-good reason on every channel that is still clear.
 *
 * @param fault kSolenoidFaultNoPower or kSolenoidFaultPowerLost.
 * @return Nothing.
 */
void SolenoidBank::_latchPower(uint8_t fault)
{
  for (uint8_t index = 0; index < _channelCount; ++index)
  {
    _current.latchIfClear(index, fault);
  }
}

/**
 * Reports whether a low power-good is the pulse lifting the rail.
 * A non-zero blank ignores the pulse and the recovery after it.
 * Zero does not.
 *
 * @param nowMs Milliseconds from update.
 * @return True when a low reading must not latch.
 */
bool SolenoidBank::_powerGoodIgnored(uint32_t nowMs) const
{
  if (_powerGoodBlankMs == 0)
  {
    return false;
  }
  if (_phase == Phase::Pulsing)
  {
    return true;
  }
  if (!_pgBlankArmed)
  {
    return false;
  }
  return static_cast<uint32_t>(nowMs - _pgBlankAnchor) < _powerGoodBlankMs;
}

/**
 * Drives the rail low, opens the pulse path and every hold, and
 * completes a waiting check. The stored reason is left as it is.
 *
 * @param nowMs Milliseconds from update. Becomes the release time
 *        when a pulse is still running.
 * @return Nothing.
 */
void SolenoidBank::_failPower(uint32_t nowMs)
{
  if (_phase == Phase::Pulsing)
  {
    _endPulse(nowMs, false);
  }
  _cancelProbePin();
  _sweepActive = false;
  for (uint8_t index = 0; index < _channelCount; ++index)
  {
    if (_holding[index])
    {
      _holding[index] = false;
      _port.setChannelHold(index, false);
    }
  }
  _port.setHoldRail(false);
  _railOn = false;
  if (_checkWanted)
  {
    _checkWanted = false;
    _checkReady = true;
  }
}

/**
 * Reports whether any channel holds a power-good reason.
 *
 * @return True when the rail must stay off.
 */
bool SolenoidBank::_anyPowerFault() const
{
  for (uint8_t index = 0; index < _channelCount; ++index)
  {
    const uint8_t reason = _current.reason(index);
    if (reason == module_protocol::kSolenoidFaultNoPower ||
        reason == module_protocol::kSolenoidFaultPowerLost)
    {
      return true;
    }
  }
  return false;
}

/**
 * Reports whether no channel is wanted, holding, or pulsing.
 *
 * @return True when a command sweep may close holds.
 */
bool SolenoidBank::_outputsIdle() const
{
  if (_phase == Phase::Pulsing)
  {
    return false;
  }
  for (uint8_t index = 0; index < _channelCount; ++index)
  {
    if (_desired[index] || _holding[index])
    {
      return false;
    }
  }
  return true;
}

/**
 * Turns the probe channel's converter on after the watcher has
 * applied the hold mask.
 *
 * @return Nothing.
 */
void SolenoidBank::_armProbeWatch()
{
  if (!_sweepActive || _sweepPhase != SweepPhase::Energized ||
      _sweepIndex >= _channelCount)
  {
    return;
  }
  _sense.watch(_sweepIndex, true);
}
