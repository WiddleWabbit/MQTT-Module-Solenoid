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
 * the average that becomes the baseline.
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
};

/**
 * Watches hold current on each channel. After the settle, a rise
 * above the baseline that falls back is a dropout. A reading that
 * stays at the short level, or at or below the under level, latches
 * that fault instead. The first reason wins.
 *
 * The reason is kept in EEPROM, two bytes per channel from address
 * 0. A blank pair is no fault. Any other pair is a fault. reset
 * clears the RAM reason. The stored pair clears on later updates,
 * one byte at a time. A reset or a power loss before that pair is
 * blank boots faulted again.
 *
 * update runs from the bank with interrupts off. reason, reset, and
 * readFault may run from the TWI interrupt. No Arduino types.
 */
class SolenoidCurrent
{
public:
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
   * Clears the RAM reason for one channel. The stored pair clears
   * on later updates. An index outside the count does nothing.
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
   * Reports the channel count.
   *
   * @return Channel count.
   */
  uint8_t count() const;

private:
  static constexpr uint8_t kBytesPerChannel = 2;
  static constexpr uint8_t kBlank = 0xFF;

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
   * Polls the EEPROM port and arms at most one byte.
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
   * @return True for dropout, short, or under-current.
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
  uint8_t _shift;
  uint8_t _seedSamples;
  bool _inFlight;
  uint16_t _inFlightAddress;
  uint8_t _inFlightValue;
  uint8_t _image[module_protocol::kMaxSolenoidsPerModule * kBytesPerChannel];
  Channel _channel[module_protocol::kMaxSolenoidsPerModule];
};
