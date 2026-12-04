#pragma once

#include <stdint.h>

#include "ISolenoidSense.h"

/**
 * Internal ADC on the ATmega328PB. One conversion is about 104 µs
 * at 8 MHz with the prescaler at 64. The reference is the internal
 * 1.1 V. The mux is set before each start, so the sample belongs
 * to the channel selected for that conversion.
 *
 * Pins are MiniCore numbers. SNS_1 is pin 14, which is ADC0.
 * begin() enables the converter and does not start it. watch and
 * take run with interrupts off.
 */
class AvrSolenoidSense : public ISolenoidSense
{
public:
  static constexpr uint8_t kChannelCapacity = 4;

  /**
   * Stores the sense pins. The converter stays off until begin().
   *
   * @param pins SNS_1 upward. MiniCore pin 14 is ADC0.
   * @param count How many pins are used. Above the capacity is
   *        stored as the capacity.
   */
  AvrSolenoidSense(const uint8_t* pins, uint8_t count);

  /**
   * Copying would share the converter.
   *
   * @param other Source. Unused.
   */
  AvrSolenoidSense(const AvrSolenoidSense& other) = delete;

  /**
   * Assignment would share the converter.
   *
   * @param other Source. Unused.
   * @return Nothing.
   */
  AvrSolenoidSense& operator=(const AvrSolenoidSense& other) = delete;

  /**
   * Selects the internal 1.1 V reference and enables the ADC.
   *
   * @return Nothing.
   */
  void begin() override;

  /**
   * Includes or drops one channel from the rotation.
   *
   * @param index Zero-based channel.
   * @param on True to convert this channel.
   * @return Nothing.
   */
  void watch(uint8_t index, bool on) override;

  /**
   * Pops the oldest sample.
   *
   * @param sample Filled when a sample is waiting.
   * @return True when a sample was copied.
   */
  bool take(SolenoidSample* sample) override;

private:
  static constexpr uint8_t kQueueLength = 32;
  static constexpr uint8_t kAdcPinBase = 14;

  struct Slot
  {
    uint8_t index;
    uint16_t counts;
    uint16_t sequence;
    uint8_t gap;
  };

  /**
   * Stores one result, or remembers that a result was dropped.
   *
   * @param index Channel that was converted.
   * @param counts ADC counts.
   * @return Nothing.
   */
  void _enqueue(uint8_t index, uint16_t counts);

  /**
   * Finds the next watched channel after the one just converted.
   *
   * @param after Channel to start after. The search wraps.
   * @return Channel index, or -1 when none are watched.
   */
  int8_t _nextAfter(uint8_t after) const;

  /**
   * Points the mux at one channel and starts a conversion.
   *
   * @param index Watched channel.
   * @return Nothing.
   */
  void _start(uint8_t index);

  /**
   * Reads the finished conversion and starts the next channel.
   *
   * @return Nothing.
   */
  void _onConversion();

  /**
   * ADC interrupt entry. Forwards to the live driver.
   *
   * @return Nothing.
   */
  friend void solenoidSenseAdcIsr();

  static AvrSolenoidSense* _instance;

  uint8_t _count;
  uint8_t _mux[kChannelCapacity];
  volatile uint8_t _watch[kChannelCapacity];
  volatile Slot _queue[kQueueLength];
  volatile uint8_t _head;
  volatile uint8_t _queued;
  volatile uint8_t _gapPending;
  volatile uint16_t _sequence;
  volatile uint8_t _active;
  volatile uint8_t _converting;
  volatile uint8_t _discard;
};
