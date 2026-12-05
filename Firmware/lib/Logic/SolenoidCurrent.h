#pragma once

#include <stdint.h>

#include "IEeprom.h"
#include "ISolenoidSense.h"
#include "ModuleProtocol.h"

/**
 * Thresholds and timings for the current watches. main owns the
 * values. sampleUs is one conversion, shared across the channels
 * that are watched. The bump, release, short, and under fields are
 * ADC counts. settleMs starts when a channel begins holding.
 * bumpMinMs is how long a rise must stay up. bumpMaxMs is how long
 * the rise has to fall back, measured from the start of the rise.
 * baselineShift is the slow leak, a right shift. seedSamples is
 * the average that becomes the baseline. disconnectCounts is the
 * open-coil band, at or below. It is not a stored fault.
 */
struct SolenoidSenseConfig
{
  uint16_t sampleUs;
  uint16_t settleMs;
  uint16_t bumpCounts;
  uint16_t bumpMinMs;
  uint16_t bumpMaxMs;
  uint16_t releaseCounts;
  uint16_t shortCounts;
  uint16_t shortLimitMs;
  uint16_t underCounts;
  uint16_t underLimitMs;
  uint8_t baselineShift;
  uint8_t seedSamples;
  uint16_t disconnectCounts;
};

/**
 * Watches hold current on each channel. After the settle, a rise
 * above the baseline that falls back is a dropout. A reading that
 * stays at the short level, or in the under band, latches that
 * fault instead. At or below the disconnect level is an open coil:
 * the hold opens and the reason stays clear. The first confirmed
 * reason wins. A sample in both low bands is an open coil.
 *
 * The reason is kept in EEPROM, two bytes per channel from address
 * 0. A blank pair is no fault. Any other pair is a fault. reset
 * clears the RAM reason. The stored pair clears on later updates,
 * one byte at a time. A reset or a power loss before that pair is
 * blank boots faulted again.
 *
 * Each channel also keeps the hold that is running, or the one that
 * just finished, and the totals across power cycles. reset leaves
 * both. A power cycle clears the hold record and reloads the totals.
 * An open hold is not stored. The averages start once the baseline
 * exists, and they skip an open rise.
 *
 * update runs from the bank with interrupts off. reason, reset,
 * readFault, readCycle, and readTotals may run from the TWI
 * interrupt. No Arduino types.
 */
class SolenoidCurrent
{
public:
  // Sense inputs and the totals image. A larger count is clamped.
  static constexpr uint8_t kChannelSlots = 4;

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
  SolenoidCurrent(ISolenoidSense& sense, IEeprom& eeprom,
                  uint8_t channelCount, const SolenoidSenseConfig& config);

  /**
   * Copying would share the ports without a second owner.
   *
   * @param other Source. Unused.
   */
  SolenoidCurrent(const SolenoidCurrent& other) = delete;

  /**
   * Assignment would share the ports without a second owner.
   *
   * @param other Source. Unused.
   * @return Nothing.
   */
  SolenoidCurrent& operator=(const SolenoidCurrent& other) = delete;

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
  void update(uint32_t nowMs, const bool* holding);

  /**
   * Reports the latched reason. 0 is no fault.
   *
   * @param index Zero-based channel.
   * @return Reason byte, or 0 when the index is outside the count.
   */
  uint8_t reason(uint8_t index) const;

  /**
   * Reports whether the channel is an open coil. A latched fault
   * is not an open coil. The flag survives the hold opening.
   * reset clears it. It is not stored.
   *
   * @param index Zero-based channel.
   * @return True when the channel is disconnected.
   */
  bool disconnected(uint8_t index) const;

  /**
   * Reports whether the hold has stayed clear through the settle
   * and the under-current window.
   *
   * @param index Zero-based channel.
   * @return True when the channel may be reported on.
   */
  bool proven(uint8_t index) const;

  /**
   * Sets or clears the open-coil flag. A channel that already
   * holds a reason is left unchanged. This does not write EEPROM.
   *
   * @param index Zero-based channel.
   * @param absent True when the coil reads as missing.
   * @return Nothing.
   */
  void setDisconnected(uint8_t index, bool absent);

  /**
   * Latches a reason when the channel is still clear. The first
   * reason wins. An index outside the count does nothing.
   *
   * @param index Zero-based channel.
   * @param fault Reason byte.
   * @return Nothing.
   */
  void latchIfClear(uint8_t index, uint8_t fault);

  /**
   * Clears the RAM reason and the open-coil flag for one channel.
   * The stored pair clears on later updates. An index outside the
   * count does nothing.
   *
   * @param index Zero-based channel.
   * @return Nothing.
   */
  void reset(uint8_t index);

  /**
   * Writes the GET_FAULT payload. One record per channel, reason
   * then index. dest holds two bytes per channel.
   *
   * @param dest Destination. Not retained. Ignored when null.
   * @return Payload length in bytes.
   */
  uint8_t readFault(uint8_t* dest) const;

  /**
   * Writes the GET_SOLENOID_CYCLE payload for one channel. The
   * record is empty until the first hold. It is live while that
   * hold is committed, then frozen until the next hold commits.
   *
   * @param index Zero-based channel.
   * @param dest Destination. Not retained. Ignored when null.
   * @return Payload length, or 0 when dest is null or the index
   *         is outside the count.
   */
  uint8_t readCycle(uint8_t index, uint8_t* dest) const;

  /**
   * Writes the GET_SOLENOID_TOTALS payload for one channel. Counts
   * holds, seconds, and falls kept across a power cycle, plus the
   * average drop peak and the average hold current. A live hold's
   * seconds are added for this read only.
   *
   * @param index Zero-based channel.
   * @param dest Destination. Not retained. Ignored when null.
   * @return Payload length, or 0 when dest is null or the index
   *         is outside the count.
   */
  uint8_t readTotals(uint8_t index, uint8_t* dest) const;

  /**
   * Reports the channel count.
   *
   * @return Channel count.
   */
  uint8_t count() const;

private:
  static constexpr uint8_t kBytesPerChannel = 2;
  static constexpr uint8_t kBlank = 0xFF;
  static constexpr uint16_t kTotalsBase = 8;
  static constexpr uint16_t kSlotBytes = 128;
  static constexpr uint8_t kSlotCount = 4;
  static constexpr uint8_t kTotalsChannels = kChannelSlots;
  static constexpr uint8_t kRecordBytes = 30;
  static constexpr uint8_t kMagic = 0xA5;

  static_assert(kTotalsBase == 4 * kBytesPerChannel,
                "totals ring starts after four fault pairs");
  static_assert(6 + 4 * kRecordBytes + 2 == kSlotBytes,
                "four records and the pad fill a slot");
  static_assert(kTotalsBase + kSlotCount * kSlotBytes <= 1024,
                "totals ring fits the ATmega328PB EEPROM");

  struct Channel
  {
    uint8_t reason;
    bool held;
    uint32_t holdSinceMs;
    bool seeded;
    uint8_t seedCount;
    uint32_t seedSum;
    uint16_t baseline;
    bool frozen;
    bool haveSequence;
    uint16_t lastSequence;
    bool bumpOpen;
    bool riseConfirmed;
    uint32_t bumpUs;
    bool shortOpen;
    uint32_t shortUs;
    bool underOpen;
    uint32_t underUs;
    bool disconnectOpen;
    uint32_t disconnectUs;
    bool absent;
    bool proven;
    uint8_t phase;
    uint64_t quietSum;
    uint64_t rippleSum;
    uint64_t quietCount;
    uint16_t minCounts;
    uint16_t maxCounts;
    uint32_t dropPeakSum;
    uint16_t falls;
    uint32_t liveMs;
    uint32_t closedMs;
    uint16_t bumpPeak;
    uint32_t lifeCycles;
    uint32_t lifeSeconds;
    uint16_t lifeFalls;
    uint32_t lifeDropPeakSum;
    uint64_t lifeQuietSum;
    uint64_t lifeQuietCount;
  };

  /**
   * Judges one sample for a channel that is armed.
   *
   * @param index Channel the sample belongs to.
   * @param sample Counts, sequence, and gap flag.
   * @return Nothing.
   */
  void _onSample(uint8_t index, const SolenoidSample& sample);

  /**
   * Latches a reason when the channel is still clear.
   *
   * @param index Channel to latch.
   * @param fault Reason byte.
   * @return Nothing.
   */
  void _latch(uint8_t index, uint8_t fault);

  /**
   * Moves the baseline a fraction of the way toward the sample.
   *
   * @param index Channel whose baseline moves.
   * @param counts Latest sample.
   * @return Nothing.
   */
  void _leak(uint8_t index, uint16_t counts);

  /**
   * Forgets an open bump, short, or under streak.
   *
   * @param index Channel to reset.
   * @return Nothing.
   */
  void _resetStreak(uint8_t index);

  /**
   * Forgets settle progress as well as the streak. The latched
   * reason stays.
   *
   * @param index Channel that is no longer holding.
   * @return Nothing.
   */
  void _resetHold(uint8_t index);

  /**
   * Starts a new hold record and counts one lifetime cycle.
   *
   * @param index Channel whose hold just committed.
   * @return Nothing.
   */
  void _openCycle(uint8_t index);

  /**
   * Freezes the live record, adds its whole seconds to the lifetime
   * total, and arms a totals save. A hold that is not live does
   * nothing.
   *
   * @param index Channel whose hold just opened.
   * @param nowMs Milliseconds from update. Unsigned wrap is valid.
   * @return Nothing.
   */
  void _closeCycle(uint8_t index, uint32_t nowMs);

  /**
   * Folds one quiet sample into the cycle and the lifetime.
   * The distance is from the baseline before this sample moves it.
   *
   * @param index Channel that leaked a sample.
   * @param counts Latest sample.
   * @return Nothing.
   */
  void _noteQuiet(uint8_t index, uint16_t counts);

  /**
   * Counts one confirmed fall and keeps its rise above the frozen
   * baseline. The count stops at 65535, and the average stops with it.
   *
   * @param index Channel that just confirmed a fall.
   * @return Nothing.
   */
  void _noteFall(uint8_t index);

  /**
   * Polls the EEPROM port and arms at most one byte. A fault pair
   * that still differs is programmed before a totals byte.
   *
   * @return Nothing.
   */
  void _serviceStore();

  /**
   * Chooses the next image byte that differs from the latched
   * reason. A fault writes the complement first. A clear writes
   * the reason byte back to 0xFF first.
   *
   * @param address Set to the byte address when a write is required.
   * @param value Set to the byte to program.
   * @return True when a byte should be programmed.
   */
  bool _selectByte(uint16_t* address, uint8_t* value) const;

  /**
   * Loads the newest valid totals slot into the lifetime fields.
   * The cycle record stays empty. A blank ring leaves the zeros.
   *
   * @return Nothing.
   */
  void _loadTotals();

  /**
   * Queues one totals slot from the RAM totals. A save already
   * running starts again on the next slot.
   *
   * @return Nothing.
   */
  void _armSave();

  /**
   * Fills one slot image from the first four channels. Little-endian.
   * The magic is stored, and the CRC covers the bytes after it.
   *
   * @param image 128-byte destination.
   * @param sequence Sequence stored in the slot.
   * @return Nothing.
   */
  void _fillImage(uint8_t* image, uint32_t sequence) const;

  /**
   * Copies one stored channel record into the lifetime fields.
   *
   * @param index Channel to fill. The caller limits this to the
   *        channels this watcher owns.
   * @param record 30-byte little-endian record.
   * @return Nothing.
   */
  void _applyRecord(uint8_t index, const uint8_t* record);

  /**
   * Arms one changed byte of the queued slot. A matching byte is
   * skipped. The magic is cleared first and written last.
   *
   * @return Nothing.
   */
  void _programTotalsByte();

  /**
   * Turns a stored pair into a RAM reason. A blank pair is clear.
   * A known reason byte is kept. A complement that matches a known
   * reason is kept. Anything else is dropout.
   *
   * @param reason Stored reason byte.
   * @param inverse Stored complement.
   * @return RAM reason, or 0 when the pair is blank.
   */
  static uint8_t _interpret(uint8_t reason, uint8_t inverse);

  /**
   * Reports whether the byte is a solenoid fault reason.
   *
   * @param reason Candidate reason.
   * @return True for dropout, short, under-current, no-power,
   *         or power-lost.
   */
  static bool _isFault(uint8_t reason);

  ISolenoidSense& _sense;
  IEeprom& _eeprom;
  uint8_t _count;
  uint16_t _sampleUs;
  uint16_t _settleMs;
  uint16_t _bumpCounts;
  uint32_t _bumpMinUs;
  uint32_t _bumpMaxUs;
  uint16_t _releaseCounts;
  uint16_t _shortCounts;
  uint32_t _shortLimitUs;
  uint16_t _underCounts;
  uint32_t _underLimitUs;
  uint16_t _disconnectCounts;
  uint8_t _shift;
  uint8_t _seedSamples;
  bool _inFlight;
  uint16_t _inFlightAddress;
  uint8_t _inFlightValue;
  bool _inFlightTotals;
  uint16_t _inFlightStep;
  uint8_t _inFlightSlot;
  bool _saveActive;
  uint8_t _saveSlot;
  uint16_t _saveStep;
  uint32_t _saveSequence;
  uint32_t _nextSequence;
  uint8_t _saveImage[kSlotBytes];
  uint8_t _image[kChannelSlots * kBytesPerChannel];
  Channel _channel[kChannelSlots];
};
