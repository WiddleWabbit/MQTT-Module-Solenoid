#include "AvrSolenoidSense.h"

#if defined(__AVR_ATmega328PB__)

#include <Arduino.h>
#include <avr/interrupt.h>
#include <avr/io.h>

AvrSolenoidSense* AvrSolenoidSense::_instance = nullptr;


// ========== Construction ==========

/**
 * Stores the sense pins. The converter stays off until begin().
 *
 * @param pins SNS_1 upward. MiniCore pin 14 is ADC0.
 * @param count How many pins are used. Above the capacity is
 *        stored as the capacity.
 */
AvrSolenoidSense::AvrSolenoidSense(const uint8_t* pins, uint8_t count)
  : _count(count > kChannelCapacity ? kChannelCapacity : count),
    _head(0),
    _queued(0),
    _gapPending(0),
    _sequence(0),
    _active(0),
    _converting(0),
    _discard(1)
{
  for (uint8_t index = 0; index < kChannelCapacity; ++index)
  {
    _mux[index] = 0;
    _watch[index] = 0;
  }
  for (uint8_t index = 0; index < kQueueLength; ++index)
  {
    _queue[index].index = 0;
    _queue[index].counts = 0;
    _queue[index].sequence = 0;
    _queue[index].gap = 0;
  }
  for (uint8_t index = 0; index < _count; ++index)
  {
    const uint8_t pin = pins == nullptr ? kAdcPinBase : pins[index];
    _mux[index] = pin >= kAdcPinBase
                      ? static_cast<uint8_t>(pin - kAdcPinBase)
                      : pin;
  }
  _instance = this;
}


// ========== Public API ==========

/**
 * Selects the internal 1.1 V reference and enables the ADC.
 *
 * @return Nothing.
 */
void AvrSolenoidSense::begin()
{
  ADMUX = static_cast<uint8_t>((1U << REFS1) | (1U << REFS0));
  ADCSRB = 0;
  ADCSRA = static_cast<uint8_t>((1U << ADEN) | (1U << ADIE) |
                                (1U << ADPS2) | (1U << ADPS1));
}

/**
 * Includes or drops one channel from the rotation.
 *
 * @param index Zero-based channel.
 * @param on True to convert this channel.
 * @return Nothing.
 */
void AvrSolenoidSense::watch(uint8_t index, bool on)
{
  if (index >= _count)
  {
    return;
  }
  _watch[index] = on ? static_cast<uint8_t>(1) : static_cast<uint8_t>(0);
  if (on && _converting == 0)
  {
    _discard = 1;
    _start(index);
  }
}

/**
 * Pops the oldest sample.
 *
 * @param sample Filled when a sample is waiting.
 * @return True when a sample was copied.
 */
bool AvrSolenoidSense::take(SolenoidSample* sample)
{
  if (sample == nullptr || _queued == 0)
  {
    return false;
  }
  const uint8_t index = _queue[_head].index;
  const uint16_t counts = _queue[_head].counts;
  const uint16_t sequence = _queue[_head].sequence;
  const uint8_t gap = _queue[_head].gap;
  _head = static_cast<uint8_t>((_head + 1U) % kQueueLength);
  _queued = static_cast<uint8_t>(_queued - 1U);
  sample->index = index;
  sample->counts = counts;
  sample->sequence = sequence;
  sample->gap = gap != 0;
  return true;
}


// ========== Conversion ==========

/**
 * Stores one result, or remembers that a result was dropped.
 *
 * @param index Channel that was converted.
 * @param counts ADC counts.
 * @return Nothing.
 */
void AvrSolenoidSense::_enqueue(uint8_t index, uint16_t counts)
{
  if (_queued >= kQueueLength)
  {
    _gapPending = 1;
    return;
  }
  const uint8_t tail =
      static_cast<uint8_t>((_head + _queued) % kQueueLength);
  _queue[tail].index = index;
  _queue[tail].counts = counts;
  _queue[tail].sequence = _sequence;
  _queue[tail].gap = _gapPending;
  _gapPending = 0;
  _queued = static_cast<uint8_t>(_queued + 1U);
}

/**
 * Finds the next watched channel after the one just converted.
 *
 * @param after Channel to start after. The search wraps.
 * @return Channel index, or -1 when none are watched.
 */
int8_t AvrSolenoidSense::_nextAfter(uint8_t after) const
{
  if (_count == 0)
  {
    return -1;
  }
  for (uint8_t step = 1; step <= _count; ++step)
  {
    const uint8_t index =
        static_cast<uint8_t>((after + step) % _count);
    if (_watch[index] != 0)
    {
      return static_cast<int8_t>(index);
    }
  }
  return -1;
}

/**
 * Points the mux at one channel and starts a conversion.
 *
 * @param index Watched channel.
 * @return Nothing.
 */
void AvrSolenoidSense::_start(uint8_t index)
{
  _active = index;
  _converting = 1;
  ADMUX = static_cast<uint8_t>((1U << REFS1) | (1U << REFS0) |
                               (_mux[index] & 0x0F));
  ADCSRA = static_cast<uint8_t>(ADCSRA | (1U << ADSC));
}

/**
 * Reads the finished conversion and starts the next channel.
 *
 * @return Nothing.
 */
void AvrSolenoidSense::_onConversion()
{
  const uint16_t counts = ADC;
  const uint8_t index = _active;
  const bool discard = _discard != 0;
  _discard = 0;
  if (!discard)
  {
    _enqueue(index, counts);
  }
  _sequence = static_cast<uint16_t>(_sequence + 1U);
  const int8_t next = _nextAfter(index);
  if (next < 0)
  {
    _converting = 0;
    return;
  }
  _start(static_cast<uint8_t>(next));
}

/**
 * ADC interrupt entry. Forwards to the live driver.
 *
 * @return Nothing.
 */
void solenoidSenseAdcIsr()
{
  if (AvrSolenoidSense::_instance != nullptr)
  {
    AvrSolenoidSense::_instance->_onConversion();
  }
}

ISR(ADC_vect)
{
  solenoidSenseAdcIsr();
}

#endif
