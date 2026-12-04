#pragma once

#include <stdint.h>

/**
 * One conversion from a channel that was being watched. sequence
 * counts conversions since the ADC started, including other
 * channels. The gap flag is set when a conversion was dropped
 * before this one.
 */
struct SolenoidSample
{
  uint8_t index;
  uint16_t counts;
  uint16_t sequence;
  bool gap;
};

/**
 * Current samples for the solenoid channels. The AVR driver is the
 * internal ADC. Desktop tests use a fake. No Arduino types.
 * take() is called with interrupts off.
 */
class ISolenoidSense
{
public:
  virtual ~ISolenoidSense() = default;

  /**
   * Enables the converter. Does not start a conversion.
   *
   * @return Nothing.
   */
  virtual void begin() = 0;

  /**
   * Includes or drops one channel from the rotation. A channel
   * that is not watched is not converted.
   *
   * @param index Zero-based channel.
   * @param on True to convert this channel.
   * @return Nothing.
   */
  virtual void watch(uint8_t index, bool on) = 0;

  /**
   * Pops the oldest sample.
   *
   * @param sample Filled when a sample is waiting.
   * @return True when a sample was copied.
   */
  virtual bool take(SolenoidSample* sample) = 0;
};
