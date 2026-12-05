#include "SolenoidCurrent.h"


namespace
{

constexpr uint8_t kDropout = module_protocol::kSolenoidFaultDropout;
constexpr uint8_t kShort = module_protocol::kSolenoidFaultShort;
constexpr uint8_t kUnder = module_protocol::kSolenoidFaultUndercurrent;
constexpr uint8_t kNoPower = module_protocol::kSolenoidFaultNoPower;
constexpr uint8_t kPowerLost = module_protocol::kSolenoidFaultPowerLost;
constexpr uint16_t kCountCeiling = 65535;

/**
 * Converts one ADC count to the nearest milliamp.
 *
 * @param counts 10-bit count.
 * @return Nearest milliamp. One count is 55/64 mA.
 */
uint16_t milliampsFromCounts(uint16_t counts)
{
  return static_cast<uint16_t>(
      (static_cast<uint32_t>(counts) * 55UL + 32UL) / 64UL);
}

/**
 * Converts a sum of ADC counts to the nearest milliamp.
 *
 * @param sum Sum of counts.
 * @param count How many counts were summed. 0 returns 0.
 * @return Nearest milliamp, limited to 65535.
 */
uint16_t milliampsFromSum(uint64_t sum, uint64_t count)
{
  if (count == 0)
  {
    return 0;
  }
  const uint64_t milli = (sum * 55ULL + count * 32ULL) / (count * 64ULL);
  if (milli > kCountCeiling)
  {
    return kCountCeiling;
  }
  return static_cast<uint16_t>(milli);
}

/**
 * Writes a big-endian uint16.
 *
 * @param dest Two-byte destination.
 * @param value Value to write.
 * @return Nothing.
 */
void writeBe16(uint8_t* dest, uint16_t value)
{
  dest[0] = static_cast<uint8_t>(value >> 8);
  dest[1] = static_cast<uint8_t>(value);
}

/**
 * Writes a big-endian uint32.
 *
 * @param dest Four-byte destination.
 * @param value Value to write.
 * @return Nothing.
 */
void writeBe32(uint8_t* dest, uint32_t value)
{
  dest[0] = static_cast<uint8_t>(value >> 24);
  dest[1] = static_cast<uint8_t>(value >> 16);
  dest[2] = static_cast<uint8_t>(value >> 8);
  dest[3] = static_cast<uint8_t>(value);
}

/**
 * Converts milliseconds to whole seconds, limited to 65535.
 *
 * @param milliseconds Duration.
 * @return Whole seconds.
 */
uint16_t seconds16(uint32_t milliseconds)
{
  const uint32_t seconds = milliseconds / 1000UL;
  if (seconds > kCountCeiling)
  {
    return kCountCeiling;
  }
  return static_cast<uint16_t>(seconds);
}

/**
 * Adds to a uint32 and stops at the top of the range.
 *
 * @param total Value to increase.
 * @param extra Amount to add.
 * @return Nothing.
 */
void addSaturating(uint32_t* total, uint32_t extra)
{
  if (*total > 0xFFFFFFFFUL - extra)
  {
    *total = 0xFFFFFFFFUL;
    return;
  }
  *total += extra;
}

/**
 * Writes a little-endian uint16.
 *
 * @param dest Two-byte destination.
 * @param value Value to write.
 * @return Nothing.
 */
void writeLe16(uint8_t* dest, uint16_t value)
{
  dest[0] = static_cast<uint8_t>(value);
  dest[1] = static_cast<uint8_t>(value >> 8);
}

/**
 * Writes a little-endian uint32.
 *
 * @param dest Four-byte destination.
 * @param value Value to write.
 * @return Nothing.
 */
void writeLe32(uint8_t* dest, uint32_t value)
{
  dest[0] = static_cast<uint8_t>(value);
  dest[1] = static_cast<uint8_t>(value >> 8);
  dest[2] = static_cast<uint8_t>(value >> 16);
  dest[3] = static_cast<uint8_t>(value >> 24);
}

/**
 * Writes a little-endian uint64.
 *
 * @param dest Eight-byte destination.
 * @param value Value to write.
 * @return Nothing.
 */
void writeLe64(uint8_t* dest, uint64_t value)
{
  for (uint8_t index = 0; index < 8; ++index)
  {
    dest[index] = static_cast<uint8_t>(value >> (index * 8));
  }
}

/**
 * Reads a little-endian uint16.
 *
 * @param data Two-byte source.
 * @return Decoded value.
 */
uint16_t readLe16(const uint8_t* data)
{
  return static_cast<uint16_t>(
      data[0] | (static_cast<uint16_t>(data[1]) << 8));
}

/**
 * Reads a little-endian uint32.
 *
 * @param data Four-byte source.
 * @return Decoded value.
 */
uint32_t readLe32(const uint8_t* data)
{
  return static_cast<uint32_t>(data[0]) |
         (static_cast<uint32_t>(data[1]) << 8) |
         (static_cast<uint32_t>(data[2]) << 16) |
         (static_cast<uint32_t>(data[3]) << 24);
}

/**
 * Reads a little-endian uint64.
 *
 * @param data Eight-byte source.
 * @return Decoded value.
 */
uint64_t readLe64(const uint8_t* data)
{
  uint64_t value = 0;
  for (uint8_t index = 0; index < 8; ++index)
  {
    value |= static_cast<uint64_t>(data[index]) << (index * 8);
  }
  return value;
}

}


// ========== Construction ==========

/**
 * Binds the sense port, the fault image, and the totals ring.
 * A blank stored pair starts that channel clear. Any other pair
 * starts it faulted. A blank ring starts the totals at zero.
 * The constructor reads both and does not start the ADC.
 *
 * @param sense Samples for the watched channels.
 * @param eeprom Fault pairs from address 0, then the totals ring.
 * @param channelCount Channels to watch. Above kChannelSlots is
 *        stored as kChannelSlots.
 * @param config Thresholds and timings. Copied. A seed of 0 is
 *        stored as 1.
 */
SolenoidCurrent::SolenoidCurrent(ISolenoidSense& sense, IEeprom& eeprom,
                                 uint8_t channelCount,
                                 const SolenoidSenseConfig& config)
  : _sense(sense),
    _eeprom(eeprom),
    _count(channelCount > kChannelSlots ? kChannelSlots : channelCount),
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
    _disconnectCounts(config.disconnectCounts),
    _shift(config.baselineShift > 30 ? static_cast<uint8_t>(30)
                                    : config.baselineShift),
    _seedSamples(config.seedSamples == 0 ? static_cast<uint8_t>(1)
                                        : config.seedSamples),
    _inFlight(false),
    _inFlightAddress(0),
    _inFlightValue(kBlank),
    _inFlightTotals(false),
    _inFlightStep(0),
    _inFlightSlot(0),
    _saveActive(false),
    _saveSlot(0),
    _saveStep(0),
    _saveSequence(0),
    _nextSequence(1),
    _saveImage()
{
  for (uint8_t index = 0; index < kChannelSlots; ++index)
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
    channel.disconnectOpen = false;
    channel.disconnectUs = 0;
    channel.absent = false;
    channel.proven = false;
    channel.phase = module_protocol::kSolenoidCycleNone;
    channel.quietSum = 0;
    channel.rippleSum = 0;
    channel.quietCount = 0;
    channel.minCounts = 0;
    channel.maxCounts = 0;
    channel.dropPeakSum = 0;
    channel.falls = 0;
    channel.liveMs = 0;
    channel.closedMs = 0;
    channel.bumpPeak = 0;
    channel.lifeCycles = 0;
    channel.lifeSeconds = 0;
    channel.lifeFalls = 0;
    channel.lifeDropPeakSum = 0;
    channel.lifeQuietSum = 0;
    channel.lifeQuietCount = 0;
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

  _loadTotals();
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
  bool armed[kChannelSlots];
  for (uint8_t index = 0; index < _count; ++index)
  {
    const bool isHeld = holding != nullptr && holding[index];
    Channel& channel = _channel[index];
    if (!isHeld)
    {
      if (channel.held)
      {
        _closeCycle(index, nowMs);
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
      _openCycle(index);
    }
    channel.liveMs = nowMs - channel.holdSinceMs;
    const bool settled =
        static_cast<uint32_t>(nowMs - channel.holdSinceMs) >= _settleMs;
    armed[index] = settled &&
                   channel.reason == module_protocol::kFaultNone &&
                   !channel.absent;
    _sense.watch(index, armed[index]);
  }

  SolenoidSample sample;
  while (_sense.take(&sample))
  {
    if (sample.index >= _count || !armed[sample.index])
    {
      continue;
    }
    if (_channel[sample.index].reason != module_protocol::kFaultNone ||
        _channel[sample.index].absent)
    {
      continue;
    }
    _onSample(sample.index, sample);
  }

  const uint32_t proveMs =
      static_cast<uint32_t>(_settleMs) + (_underLimitUs / 1000UL);
  for (uint8_t index = 0; index < _count; ++index)
  {
    Channel& channel = _channel[index];
    if (!channel.held || channel.reason != module_protocol::kFaultNone ||
        channel.absent)
    {
      channel.proven = false;
      continue;
    }
    channel.proven =
        static_cast<uint32_t>(nowMs - channel.holdSinceMs) >= proveMs;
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
 * Reports whether the channel is an open coil. A latched fault
 * is not an open coil. The flag survives the hold opening.
 * reset clears it. It is not stored.
 *
 * @param index Zero-based channel.
 * @return True when the channel is disconnected.
 */
bool SolenoidCurrent::disconnected(uint8_t index) const
{
  if (index >= _count)
  {
    return false;
  }
  return _channel[index].absent;
}

/**
 * Reports whether the hold has stayed clear through the settle
 * and the under-current window.
 *
 * @param index Zero-based channel.
 * @return True when the channel may be reported on.
 */
bool SolenoidCurrent::proven(uint8_t index) const
{
  if (index >= _count)
  {
    return false;
  }
  return _channel[index].proven;
}

/**
 * Sets or clears the open-coil flag. A channel that already
 * holds a reason is left unchanged. This does not write EEPROM.
 *
 * @param index Zero-based channel.
 * @param absent True when the coil reads as missing.
 * @return Nothing.
 */
void SolenoidCurrent::setDisconnected(uint8_t index, bool absent)
{
  if (index >= _count)
  {
    return;
  }
  if (_channel[index].reason != module_protocol::kFaultNone)
  {
    return;
  }
  _channel[index].absent = absent;
  if (!absent)
  {
    _channel[index].disconnectOpen = false;
    _channel[index].disconnectUs = 0;
  }
}

/**
 * Latches a reason when the channel is still clear. The first
 * reason wins. An index outside the count does nothing.
 *
 * @param index Zero-based channel.
 * @param fault Reason byte.
 * @return Nothing.
 */
void SolenoidCurrent::latchIfClear(uint8_t index, uint8_t fault)
{
  if (index >= _count)
  {
    return;
  }
  _latch(index, fault);
}

/**
 * Writes one cycle record. Current is nearest milliamps. Seconds
 * are whole seconds of the live or closed hold.
 *
 * @param index Zero-based channel.
 * @param dest Destination. Not retained. Ignored when null.
 * @return Payload length, or 0 when dest is null or the index
 *         is outside the count.
 */
uint8_t SolenoidCurrent::readCycle(uint8_t index, uint8_t* dest) const
{
  if (dest == nullptr || index >= _count)
  {
    return 0;
  }
  const Channel& channel = _channel[index];
  for (uint8_t offset = 0; offset < module_protocol::kSolenoidCyclePayloadLen;
       ++offset)
  {
    dest[offset] = 0;
  }
  dest[0] = index;
  dest[1] = channel.phase;
  writeBe16(dest + 2, milliampsFromSum(channel.quietSum, channel.quietCount));
  writeBe16(dest + 4,
            milliampsFromSum(channel.rippleSum, channel.quietCount));
  writeBe16(dest + 6, channel.falls);
  if (channel.quietCount > 0)
  {
    writeBe16(dest + 8, milliampsFromCounts(channel.minCounts));
    writeBe16(dest + 10, milliampsFromCounts(channel.maxCounts));
  }
  if (channel.falls > 0)
  {
    writeBe16(dest + 12,
              milliampsFromSum(channel.dropPeakSum, channel.falls));
  }
  uint32_t durationMs = 0;
  if (channel.phase == module_protocol::kSolenoidCycleLive)
  {
    durationMs = channel.liveMs;
  }
  else if (channel.phase == module_protocol::kSolenoidCycleClosed)
  {
    durationMs = channel.closedMs;
  }
  writeBe16(dest + 14, seconds16(durationMs));
  return module_protocol::kSolenoidCyclePayloadLen;
}

/**
 * Writes one totals record. A live hold's seconds are added to the
 * closed total for this read only.
 *
 * @param index Zero-based channel.
 * @param dest Destination. Not retained. Ignored when null.
 * @return Payload length, or 0 when dest is null or the index
 *         is outside the count.
 */
uint8_t SolenoidCurrent::readTotals(uint8_t index, uint8_t* dest) const
{
  if (dest == nullptr || index >= _count)
  {
    return 0;
  }
  const Channel& channel = _channel[index];
  for (uint8_t offset = 0; offset < module_protocol::kSolenoidTotalsPayloadLen;
       ++offset)
  {
    dest[offset] = 0;
  }
  dest[0] = index;
  writeBe32(dest + 2, channel.lifeCycles);
  uint32_t seconds = channel.lifeSeconds;
  if (channel.phase == module_protocol::kSolenoidCycleLive)
  {
    addSaturating(&seconds, channel.liveMs / 1000UL);
  }
  writeBe32(dest + 6, seconds);
  writeBe16(dest + 10, channel.lifeFalls);
  if (channel.lifeFalls > 0)
  {
    writeBe16(dest + 12,
              milliampsFromSum(channel.lifeDropPeakSum, channel.lifeFalls));
  }
  writeBe16(dest + 14,
            milliampsFromSum(channel.lifeQuietSum, channel.lifeQuietCount));
  return module_protocol::kSolenoidTotalsPayloadLen;
}

/**
 * Clears the RAM reason and the open-coil flag for one channel.
 * The stored pair clears on later updates. An index outside the
 * count does nothing.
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
  _channel[index].absent = false;
  _channel[index].proven = false;
  _channel[index].disconnectOpen = false;
  _channel[index].disconnectUs = 0;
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
 * Judges one sample for a channel that is armed. A sample at or
 * below the open-coil level only feeds that streak. It does not
 * count as under-current and it does not move the baseline, so a
 * later mid-band level can confirm on its own.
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

  if (sample.counts <= _disconnectCounts)
  {
    channel.underOpen = false;
    channel.underUs = 0;
    if (channel.disconnectOpen)
    {
      channel.disconnectUs += deltaUs;
    }
    else
    {
      channel.disconnectOpen = true;
      channel.disconnectUs = 0;
    }
    if (channel.disconnectUs >= _underLimitUs)
    {
      channel.absent = true;
    }
    return;
  }

  channel.disconnectOpen = false;
  channel.disconnectUs = 0;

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
    channel.bumpPeak = sample.counts;
    return;
  }

  if (sample.counts > channel.bumpPeak)
  {
    channel.bumpPeak = sample.counts;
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
    _noteFall(index);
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
  _noteQuiet(index, counts);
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
  channel.disconnectOpen = false;
  channel.disconnectUs = 0;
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
  channel.proven = false;
  channel.seeded = false;
  channel.seedCount = 0;
  channel.seedSum = 0;
  channel.haveSequence = false;
  _resetStreak(index);
}


// ========== Cycle record ==========

/**
 * Starts a new hold record and counts one lifetime cycle.
 *
 * @param index Channel whose hold just committed.
 * @return Nothing.
 */
void SolenoidCurrent::_openCycle(uint8_t index)
{
  Channel& channel = _channel[index];
  channel.phase = module_protocol::kSolenoidCycleLive;
  channel.quietSum = 0;
  channel.rippleSum = 0;
  channel.quietCount = 0;
  channel.minCounts = 0;
  channel.maxCounts = 0;
  channel.dropPeakSum = 0;
  channel.falls = 0;
  channel.liveMs = 0;
  channel.closedMs = 0;
  if (channel.lifeCycles < 0xFFFFFFFFUL)
  {
    channel.lifeCycles = channel.lifeCycles + 1U;
  }
}

/**
 * Freezes the live record, adds its whole seconds to the lifetime
 * total, and arms a totals save. A hold that is not live does
 * nothing.
 *
 * @param index Channel whose hold just opened.
 * @param nowMs Milliseconds from update. Unsigned wrap is valid.
 * @return Nothing.
 */
void SolenoidCurrent::_closeCycle(uint8_t index, uint32_t nowMs)
{
  Channel& channel = _channel[index];
  if (channel.phase != module_protocol::kSolenoidCycleLive)
  {
    return;
  }
  const uint32_t duration = nowMs - channel.holdSinceMs;
  channel.closedMs = duration;
  channel.liveMs = duration;
  channel.phase = module_protocol::kSolenoidCycleClosed;
  addSaturating(&channel.lifeSeconds, duration / 1000UL);
  _armSave();
}

/**
 * Folds one quiet sample into the cycle and the lifetime.
 * The distance is from the baseline before this sample moves it.
 *
 * @param index Channel that leaked a sample.
 * @param counts Latest sample.
 * @return Nothing.
 */
void SolenoidCurrent::_noteQuiet(uint8_t index, uint16_t counts)
{
  Channel& channel = _channel[index];
  const uint16_t baseline = channel.baseline;
  const uint16_t distance = counts > baseline
                                ? static_cast<uint16_t>(counts - baseline)
                                : static_cast<uint16_t>(baseline - counts);
  channel.quietSum += counts;
  channel.rippleSum += distance;
  if (channel.quietCount == 0)
  {
    channel.minCounts = counts;
    channel.maxCounts = counts;
  }
  else
  {
    if (counts < channel.minCounts)
    {
      channel.minCounts = counts;
    }
    if (counts > channel.maxCounts)
    {
      channel.maxCounts = counts;
    }
  }
  channel.quietCount += 1ULL;
  channel.lifeQuietSum += counts;
  channel.lifeQuietCount += 1ULL;
}

/**
 * Counts one confirmed fall and keeps its rise above the frozen
 * baseline. The count stops at 65535, and the average stops with it.
 *
 * @param index Channel that just confirmed a fall.
 * @return Nothing.
 */
void SolenoidCurrent::_noteFall(uint8_t index)
{
  Channel& channel = _channel[index];
  const uint16_t baseline = channel.baseline;
  const uint16_t rise = channel.bumpPeak > baseline
                            ? static_cast<uint16_t>(channel.bumpPeak - baseline)
                            : 0;
  if (channel.falls < kCountCeiling)
  {
    channel.falls = static_cast<uint16_t>(channel.falls + 1U);
    channel.dropPeakSum += rise;
  }
  if (channel.lifeFalls < kCountCeiling)
  {
    channel.lifeFalls = static_cast<uint16_t>(channel.lifeFalls + 1U);
    channel.lifeDropPeakSum += rise;
  }
}


// ========== Fault image ==========

/**
 * Polls the EEPROM port and arms at most one byte. A fault pair
 * that still differs is programmed before a totals byte.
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
    // A close that restarts the save must not advance the new step
    // when the previous slot's byte finishes.
    if (_inFlightTotals)
    {
      if (_saveActive && _inFlightSlot == _saveSlot &&
          _inFlightStep == _saveStep)
      {
        _saveStep = static_cast<uint16_t>(_saveStep + 1U);
        if (_saveStep > kSlotBytes)
        {
          _saveActive = false;
        }
      }
    }
    else if (_inFlightAddress < sizeof(_image))
    {
      _image[_inFlightAddress] = _inFlightValue;
    }
    _inFlight = false;
    _inFlightTotals = false;
  }
  if (_eeprom.busy())
  {
    return;
  }
  uint16_t address = 0;
  uint8_t value = kBlank;
  if (_selectByte(&address, &value))
  {
    if (_eeprom.startWrite(address, value))
    {
      _inFlight = true;
      _inFlightTotals = false;
      _inFlightAddress = address;
      _inFlightValue = value;
    }
    return;
  }
  if (_saveActive)
  {
    _programTotalsByte();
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
  if (inverse == static_cast<uint8_t>(~kNoPower))
  {
    return kNoPower;
  }
  if (inverse == static_cast<uint8_t>(~kPowerLost))
  {
    return kPowerLost;
  }
  return kDropout;
}

/**
 * Reports whether the byte is a solenoid fault reason.
 *
 * @param reason Candidate reason.
 * @return True for dropout, short, under-current, no-power,
 *         or power-lost.
 */
bool SolenoidCurrent::_isFault(uint8_t reason)
{
  return reason == kDropout || reason == kShort || reason == kUnder ||
         reason == kNoPower || reason == kPowerLost;
}


// ========== Totals image ==========

/**
 * Loads the newest valid totals slot into the lifetime fields.
 * The cycle record stays empty. A blank ring leaves the zeros.
 *
 * @return Nothing.
 */
void SolenoidCurrent::_loadTotals()
{
  uint32_t bestSequence = 0;
  bool found = false;
  const uint8_t channels =
      _count < kTotalsChannels ? _count : kTotalsChannels;
  for (uint8_t slot = 0; slot < kSlotCount; ++slot)
  {
    const uint16_t base = static_cast<uint16_t>(
        kTotalsBase + static_cast<uint16_t>(slot) * kSlotBytes);
    if (static_cast<uint32_t>(base) + kSlotBytes > _eeprom.length())
    {
      break;
    }
    if (_eeprom.read(base) != kMagic)
    {
      continue;
    }
    for (uint16_t index = 0; index < kSlotBytes; ++index)
    {
      _saveImage[index] =
          _eeprom.read(static_cast<uint16_t>(base + index));
    }
    const uint8_t crc = module_protocol::crc8Smbus(
        _saveImage + 2, static_cast<size_t>(kSlotBytes - 2));
    if (crc != _saveImage[1])
    {
      continue;
    }
    const uint32_t sequence = readLe32(_saveImage + 2);
    if (found && sequence <= bestSequence)
    {
      continue;
    }
    found = true;
    bestSequence = sequence;
    for (uint8_t channel = 0; channel < channels; ++channel)
    {
      const uint16_t offset = static_cast<uint16_t>(
          6U + static_cast<uint16_t>(channel) * kRecordBytes);
      _applyRecord(channel, _saveImage + offset);
    }
  }
  if (found)
  {
    _nextSequence = bestSequence + 1U;
  }
}

/**
 * Queues one totals slot from the RAM totals. A save already
 * running starts again on the next slot.
 *
 * @return Nothing.
 */
void SolenoidCurrent::_armSave()
{
  _saveSequence = _nextSequence;
  _nextSequence = _nextSequence + 1U;
  _saveSlot = static_cast<uint8_t>((_saveSequence - 1U) % kSlotCount);
  _fillImage(_saveImage, _saveSequence);
  _saveStep = 0;
  _saveActive = true;
}

/**
 * Fills one slot image from the first four channels. Little-endian.
 * The magic is stored, and the CRC covers the bytes after it.
 *
 * @param image 128-byte destination.
 * @param sequence Sequence stored in the slot.
 * @return Nothing.
 */
void SolenoidCurrent::_fillImage(uint8_t* image, uint32_t sequence) const
{
  for (uint16_t index = 0; index < kSlotBytes; ++index)
  {
    image[index] = 0;
  }
  image[0] = kMagic;
  writeLe32(image + 2, sequence);
  const uint8_t channels =
      _count < kTotalsChannels ? _count : kTotalsChannels;
  for (uint8_t channel = 0; channel < channels; ++channel)
  {
    const uint16_t offset = static_cast<uint16_t>(
        6U + static_cast<uint16_t>(channel) * kRecordBytes);
    uint8_t* record = image + offset;
    const Channel& item = _channel[channel];
    writeLe32(record, item.lifeCycles);
    writeLe32(record + 4, item.lifeSeconds);
    writeLe16(record + 8, item.lifeFalls);
    writeLe32(record + 10, item.lifeDropPeakSum);
    writeLe64(record + 14, item.lifeQuietSum);
    writeLe64(record + 22, item.lifeQuietCount);
  }
  image[1] = module_protocol::crc8Smbus(
      image + 2, static_cast<size_t>(kSlotBytes - 2));
}

/**
 * Copies one stored channel record into the lifetime fields.
 *
 * @param index Channel to fill. The caller limits this to the
 *        channels this watcher owns.
 * @param record 30-byte little-endian record.
 * @return Nothing.
 */
void SolenoidCurrent::_applyRecord(uint8_t index, const uint8_t* record)
{
  Channel& channel = _channel[index];
  channel.lifeCycles = readLe32(record);
  channel.lifeSeconds = readLe32(record + 4);
  channel.lifeFalls = readLe16(record + 8);
  channel.lifeDropPeakSum = readLe32(record + 10);
  channel.lifeQuietSum = readLe64(record + 14);
  channel.lifeQuietCount = readLe64(record + 22);
}

/**
 * Arms one changed byte of the queued slot. A matching byte is
 * skipped. The magic is cleared first and written last.
 *
 * @return Nothing.
 */
void SolenoidCurrent::_programTotalsByte()
{
  const uint16_t base = static_cast<uint16_t>(
      kTotalsBase + static_cast<uint16_t>(_saveSlot) * kSlotBytes);
  // Step 0 clears offset 0. Steps 1..126 write offsets 2..127.
  // Step 127 writes the CRC. Step 128 writes the magic.
  while (_saveStep <= kSlotBytes)
  {
    uint16_t offset = 0;
    uint8_t value = 0;
    if (_saveStep == 0)
    {
      offset = 0;
      value = 0;
    }
    else if (_saveStep < kSlotBytes - 1U)
    {
      offset = static_cast<uint16_t>(_saveStep + 1U);
      value = _saveImage[offset];
    }
    else if (_saveStep == kSlotBytes - 1U)
    {
      offset = 1;
      value = _saveImage[1];
    }
    else
    {
      offset = 0;
      value = kMagic;
    }
    const uint16_t address = static_cast<uint16_t>(base + offset);
    if (address >= _eeprom.length())
    {
      _saveActive = false;
      return;
    }
    if (_eeprom.read(address) != value)
    {
      if (_eeprom.startWrite(address, value))
      {
        _inFlight = true;
        _inFlightTotals = true;
        _inFlightAddress = address;
        _inFlightValue = value;
        _inFlightStep = _saveStep;
        _inFlightSlot = _saveSlot;
      }
      return;
    }
    _saveStep = static_cast<uint16_t>(_saveStep + 1U);
  }
  _saveActive = false;
}
