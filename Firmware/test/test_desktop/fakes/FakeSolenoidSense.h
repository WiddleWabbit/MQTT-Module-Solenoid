#pragma once

#include <stdint.h>

#include "ISolenoidSense.h"

/**
 * Queues samples the test pushes. watch records which channels
 * the logic asked to convert.
 */
class FakeSolenoidSense : public ISolenoidSense
{
public:
  static constexpr uint8_t kCapacity = 16;
  static constexpr uint8_t kQueueLength = 32;

  bool watched[kCapacity] = {};
  bool began = false;

  /**
   * Records that begin was called.
   *
   * @return Nothing.
   */
  void begin() override
  {
    began = true;
  }

  /**
   * Records one channel's watch flag.
   *
   * @param index Zero-based channel.
   * @param on True when the logic wants samples.
   * @return Nothing.
   */
  void watch(uint8_t index, bool on) override
  {
    if (index >= kCapacity)
    {
      return;
    }
    watched[index] = on;
  }

  /**
   * Pops the oldest pushed sample.
   *
   * @param sample Filled when a sample is waiting.
   * @return True when a sample was copied.
   */
  bool take(SolenoidSample* sample) override
  {
    if (sample == nullptr || _count == 0)
    {
      return false;
    }
    *sample = _queue[_head];
    _head = static_cast<uint8_t>((_head + 1U) % kQueueLength);
    _count = static_cast<uint8_t>(_count - 1U);
    return true;
  }

  /**
   * Queues one sample for the next take.
   *
   * @param index Zero-based channel.
   * @param counts ADC counts.
   * @param sequence Conversion counter.
   * @param gap True when a conversion was lost before this one.
   * @return Nothing.
   */
  void push(uint8_t index, uint16_t counts, uint16_t sequence,
            bool gap = false)
  {
    if (_count >= kQueueLength)
    {
      return;
    }
    const uint8_t tail =
        static_cast<uint8_t>((_head + _count) % kQueueLength);
    _queue[tail].index = index;
    _queue[tail].counts = counts;
    _queue[tail].sequence = sequence;
    _queue[tail].gap = gap;
    _count = static_cast<uint8_t>(_count + 1U);
  }

private:
  SolenoidSample _queue[kQueueLength] = {};
  uint8_t _head = 0;
  uint8_t _count = 0;
};
