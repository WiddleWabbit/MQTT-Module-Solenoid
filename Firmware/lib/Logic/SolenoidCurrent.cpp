#include "SolenoidCurrent.h"


namespace
{

constexpr uint8_t kDropout = module_protocol::kSolenoidFaultDropout;
constexpr uint8_t kShort = module_protocol::kSolenoidFaultShort;
constexpr uint8_t kUnder = module_protocol::kSolenoidFaultUndercurrent;

}


// ========== Construction ==========

/**
 * Binds the sense port and the fault image. A blank stored pair
 * starts that channel clear. Any other pair starts it faulted.
 * The constructor reads the image and does not start the ADC.
 *
 * @param sense Samples for the watched channels.
 * @param eeprom Fault image. Two bytes per channel from address 0.
 * @param channelCount Channels to watch. Above the protocol
 *        maximum is stored as that maximum.
 * @param config Thresholds and timings. Copied. A seed of 0 is
 *        stored as 1.
 */
SolenoidCurrent::SolenoidCurrent(ISolenoidSense& sense, IEeprom& eeprom,
                                 uint8_t channelCount,
                                 const SolenoidSenseConfig& config)
  : _sense(sense),
    _eeprom(eeprom),
    _count(channelCount > module_protocol::kMaxSolenoidsPerModule
               ? module_protocol::kMaxSolenoidsPerModule
               : channelCount),
    _sampleUs(config.sampleUs),
    _settleMs(config.settleMs),
    _bumpCounts(config.bumpCounts),
    _bumpMinUs(static_cast<uint32_t>(config.bumpMinMs) * 1000UL),
    _bumpMaxUs(static_cast<uint32_t>(config.bumpMaxMs) * 1000UL),
    _releaseCounts(config.releaseCounts),
    _shortCounts(config.shortCounts),
    _shortLimitUs(static_cast<uint32_t>(config.shortLimitMs) * 1000UL),
    _underCounts(config.underCounts),
    _underLimitUs(static_cast<uint32_t>(config.underLimitMs) * 1000UL),
    _shift(config.baselineShift > 30 ? static_cast<uint8_t>(30)
                                    : config.baselineShift),
    _seedSamples(config.seedSamples == 0 ? static_cast<uint8_t>(1)
                                        : config.seedSamples),
    _inFlight(false),
    _inFlightAddress(0),
    _inFlightValue(kBlank)
{
  for (uint8_t index = 0; index < module_protocol::kMaxSolenoidsPerModule;
       ++index)
  {
    Channel& channel = _channel[index];
    channel.reason = module_protocol::kFaultNone;
    channel.held = false;
    channel.holdSinceMs = 0;
    channel.seeded = false;
    channel.seedCount = 0;
    channel.seedSum = 0;
    channel.baseline = 0;
    channel.frozen = false;
    channel.haveSequence = false;
    channel.lastSequence = 0;
    channel.bumpOpen = false;
    channel.riseConfirmed = false;
    channel.bumpUs = 0;
    channel.shortOpen = false;
    channel.shortUs = 0;
    channel.underOpen = false;
    channel.underUs = 0;
    _image[index * kBytesPerChannel] = kBlank;
    _image[index * kBytesPerChannel + 1U] = kBlank;
  }

  for (uint8_t index = 0; index < _count; ++index)
  {
    const uint16_t reasonAddress =
        static_cast<uint16_t>(index * kBytesPerChannel);
    const uint8_t storedReason = _eeprom.read(reasonAddress);
    const uint8_t storedInverse = _eeprom.read(
        static_cast<uint16_t>(reasonAddress + 1U));
    _image[reasonAddress] = storedReason;
    _image[reasonAddress + 1U] = storedInverse;
    _channel[index].reason = _interpret(storedReason, storedInverse);
  }
}


// ========== Public API ==========

/**
 * Arms the channels that are holding and settled, drains the
 * samples, and arms at most one EEPROM byte.
 *
 * @param nowMs Milliseconds from the same clock as the last call.
 *        Unsigned wrap is valid.
 * @param holding True for each channel whose hold is committed.
 *        One entry per channel. Not retained.
 * @return Nothing.
 */
void SolenoidCurrent::update(uint32_t nowMs, const bool* holding)
{
  bool armed[module_protocol::kMaxSolenoidsPerModule];
  for (uint8_t index = 0; index < _count; ++index)
  {
    const bool isHeld = holding != nullptr && holding[index];
    Channel& channel = _channel[index];
    if (!isHeld)
    {
      if (channel.held)
      {
        _resetHold(index);
      }
      armed[index] = false;
      _sense.watch(index, false);
      continue;
    }
    if (!channel.held)
    {
      channel.held = true;
      channel.holdSinceMs = nowMs;
    }
    const bool settled =
        static_cast<uint32_t>(nowMs - channel.holdSinceMs) >= _settleMs;
    armed[index] = settled && channel.reason == module_protocol::kFaultNone;
    _sense.watch(index, armed[index]);
  }

  SolenoidSample sample;
  while (_sense.take(&sample))
  {
    if (sample.index >= _count || !armed[sample.index])
    {
      continue;
    }
    if (_channel[sample.index].reason != module_protocol::kFaultNone)
    {
      continue;
    }
    _onSample(sample.index, sample);
  }

  _serviceStore();
}

/**
 * Reports the latched reason. 0 is no fault.
 *
 * @param index Zero-based channel.
 * @return Reason byte, or 0 when the index is outside the count.
 */
uint8_t SolenoidCurrent::reason(uint8_t index) const
{
  if (index >= _count)
  {
    return module_protocol::kFaultNone;
  }
  return _channel[index].reason;
}

/**
 * Clears the RAM reason for one channel. The stored pair clears
 * on later updates. An index outside the count does nothing.
 *
 * @param index Zero-based channel.
 * @return Nothing.
 */
void SolenoidCurrent::reset(uint8_t index)
{
  if (index >= _count)
  {
    return;
  }
  _channel[index].reason = module_protocol::kFaultNone;
}

/**
 * Writes the GET_FAULT payload. One record per channel, reason
 * then index. dest holds two bytes per channel.
 *
 * @param dest Destination. Not retained. Ignored when null.
 * @return Payload length in bytes.
 */
uint8_t SolenoidCurrent::readFault(uint8_t* dest) const
{
  if (dest == nullptr)
  {
    return 0;
  }
  for (uint8_t index = 0; index < _count; ++index)
  {
    dest[index * kBytesPerChannel] = _channel[index].reason;
    dest[index * kBytesPerChannel + 1U] = index;
  }
  return static_cast<uint8_t>(_count * kBytesPerChannel);
}

/**
 * Reports the channel count.
 *
 * @return Channel count.
 */
uint8_t SolenoidCurrent::count() const
{
  return _count;
}


// ========== Samples ==========

/**
 * Judges one sample for a channel that is armed.
 *
 * @param index Channel the sample belongs to.
 * @param sample Counts, sequence, and gap flag.
 * @return Nothing.
 */
void SolenoidCurrent::_onSample(uint8_t index, const SolenoidSample& sample)
{
  Channel& channel = _channel[index];
  uint32_t deltaUs = 0;
  if (channel.haveSequence && !sample.gap)
  {
    const uint16_t steps =
        static_cast<uint16_t>(sample.sequence - channel.lastSequence);
    deltaUs = static_cast<uint32_t>(steps) * _sampleUs;
  }
  if (sample.gap)
  {
    _resetStreak(index);
  }
  channel.lastSequence = sample.sequence;
  channel.haveSequence = true;

  if (sample.counts >= _shortCounts)
  {
    if (channel.shortOpen)
    {
      channel.shortUs += deltaUs;
    }
    else
    {
      channel.shortOpen = true;
      channel.shortUs = 0;
    }
    if (channel.shortUs >= _shortLimitUs)
    {
      _latch(index, kShort);
      return;
    }
  }
  else
  {
    channel.shortOpen = false;
    channel.shortUs = 0;
  }

  if (sample.counts <= _underCounts)
  {
    if (channel.underOpen)
    {
      channel.underUs += deltaUs;
    }
    else
    {
      channel.underOpen = true;
      channel.underUs = 0;
    }
    if (channel.underUs >= _underLimitUs)
    {
      _latch(index, kUnder);
      return;
    }
  }
  else
  {
    channel.underOpen = false;
    channel.underUs = 0;
  }

  if (!channel.seeded)
  {
    channel.seedSum += sample.counts;
    channel.seedCount = static_cast<uint8_t>(channel.seedCount + 1U);
    if (channel.seedCount >= _seedSamples)
    {
      channel.baseline =
          static_cast<uint16_t>(channel.seedSum / channel.seedCount);
      channel.seeded = true;
    }
    return;
  }

  const uint32_t riseAt =
      static_cast<uint32_t>(channel.baseline) + _bumpCounts;
  const bool high = sample.counts >= riseAt;
  if (!channel.bumpOpen)
  {
    if (!high)
    {
      _leak(index, sample.counts);
      return;
    }
    channel.bumpOpen = true;
    channel.riseConfirmed = false;
    channel.bumpUs = 0;
    channel.frozen = true;
    return;
  }

  channel.bumpUs += deltaUs;
  if (!channel.riseConfirmed)
  {
    if (!high)
    {
      _resetStreak(index);
      _leak(index, sample.counts);
      return;
    }
    if (channel.bumpUs >= _bumpMinUs)
    {
      channel.riseConfirmed = true;
    }
    return;
  }

  const int32_t offset = static_cast<int32_t>(sample.counts) -
                         static_cast<int32_t>(channel.baseline);
  const int32_t distance = offset < 0 ? -offset : offset;
  if (distance <= static_cast<int32_t>(_releaseCounts))
  {
    _latch(index, kDropout);
    return;
  }
  if (channel.bumpUs >= _bumpMaxUs)
  {
    _resetStreak(index);
    _leak(index, sample.counts);
  }
}

/**
 * Latches a reason when the channel is still clear.
 *
 * @param index Channel to latch.
 * @param fault Reason byte.
 * @return Nothing.
 */
void SolenoidCurrent::_latch(uint8_t index, uint8_t fault)
{
  if (_channel[index].reason != module_protocol::kFaultNone)
  {
    return;
  }
  _channel[index].reason = fault;
}

/**
 * Moves the baseline a fraction of the way toward the sample.
 *
 * @param index Channel whose baseline moves.
 * @param counts Latest sample.
 * @return Nothing.
 */
void SolenoidCurrent::_leak(uint8_t index, uint16_t counts)
{
  Channel& channel = _channel[index];
  const int32_t error =
      static_cast<int32_t>(counts) - static_cast<int32_t>(channel.baseline);
  int32_t next = static_cast<int32_t>(channel.baseline) + (error >> _shift);
  if (next < 0)
  {
    next = 0;
  }
  if (next > 1023)
  {
    next = 1023;
  }
  channel.baseline = static_cast<uint16_t>(next);
}

/**
 * Forgets an open bump, short, or under streak.
 *
 * @param index Channel to reset.
 * @return Nothing.
 */
void SolenoidCurrent::_resetStreak(uint8_t index)
{
  Channel& channel = _channel[index];
  channel.frozen = false;
  channel.bumpOpen = false;
  channel.riseConfirmed = false;
  channel.bumpUs = 0;
  channel.shortOpen = false;
  channel.shortUs = 0;
  channel.underOpen = false;
  channel.underUs = 0;
}

/**
 * Forgets settle progress as well as the streak. The latched
 * reason stays.
 *
 * @param index Channel that is no longer holding.
 * @return Nothing.
 */
void SolenoidCurrent::_resetHold(uint8_t index)
{
  Channel& channel = _channel[index];
  channel.held = false;
  channel.seeded = false;
  channel.seedCount = 0;
  channel.seedSum = 0;
  channel.haveSequence = false;
  _resetStreak(index);
}


// ========== Fault image ==========

/**
 * Polls the EEPROM port and arms at most one byte.
 *
 * @return Nothing.
 */
void SolenoidCurrent::_serviceStore()
{
  _eeprom.poll();
  if (_inFlight)
  {
    if (_eeprom.busy())
    {
      return;
    }
    if (_inFlightAddress < sizeof(_image))
    {
      _image[_inFlightAddress] = _inFlightValue;
    }
    _inFlight = false;
  }
  if (_eeprom.busy())
  {
    return;
  }
  uint16_t address = 0;
  uint8_t value = kBlank;
  if (!_selectByte(&address, &value))
  {
    return;
  }
  if (_eeprom.startWrite(address, value))
  {
    _inFlight = true;
    _inFlightAddress = address;
    _inFlightValue = value;
  }
}

/**
 * Chooses the next image byte that differs from the latched
 * reason. A fault writes the complement first. A clear writes
 * the reason byte back to 0xFF first.
 *
 * @param address Set to the byte address when a write is required.
 * @param value Set to the byte to program.
 * @return True when a byte should be programmed.
 */
bool SolenoidCurrent::_selectByte(uint16_t* address, uint8_t* value) const
{
  for (uint8_t index = 0; index < _count; ++index)
  {
    const uint16_t reasonAddress =
        static_cast<uint16_t>(index * kBytesPerChannel);
    const uint16_t inverseAddress =
        static_cast<uint16_t>(reasonAddress + 1U);
    if (inverseAddress >= _eeprom.length() || inverseAddress >= sizeof(_image))
    {
      return false;
    }
    const uint8_t storedReason = _image[reasonAddress];
    const uint8_t storedInverse = _image[inverseAddress];
    const uint8_t reason = _channel[index].reason;
    if (reason != module_protocol::kFaultNone)
    {
      const uint8_t complement = static_cast<uint8_t>(~reason);
      if (storedInverse != complement)
      {
        *address = inverseAddress;
        *value = complement;
        return true;
      }
      if (storedReason != reason)
      {
        *address = reasonAddress;
        *value = reason;
        return true;
      }
    }
    else if (storedReason != kBlank)
    {
      *address = reasonAddress;
      *value = kBlank;
      return true;
    }
    else if (storedInverse != kBlank)
    {
      *address = inverseAddress;
      *value = kBlank;
      return true;
    }
  }
  return false;
}

/**
 * Turns a stored pair into a RAM reason. A blank pair is clear.
 * A known reason byte is kept. A complement that matches a known
 * reason is kept. Anything else is dropout.
 *
 * @param reason Stored reason byte.
 * @param inverse Stored complement.
 * @return RAM reason, or 0 when the pair is blank.
 */
uint8_t SolenoidCurrent::_interpret(uint8_t reason, uint8_t inverse)
{
  if (reason == kBlank && inverse == kBlank)
  {
    return module_protocol::kFaultNone;
  }
  if (_isFault(reason))
  {
    return reason;
  }
  if (inverse == static_cast<uint8_t>(~kDropout))
  {
    return kDropout;
  }
  if (inverse == static_cast<uint8_t>(~kShort))
  {
    return kShort;
  }
  if (inverse == static_cast<uint8_t>(~kUnder))
  {
    return kUnder;
  }
  return kDropout;
}

/**
 * Reports whether the byte is a solenoid fault reason.
 *
 * @param reason Candidate reason.
 * @return True for dropout, short, or under-current.
 */
bool SolenoidCurrent::_isFault(uint8_t reason)
{
  return reason == kDropout || reason == kShort || reason == kUnder;
}
