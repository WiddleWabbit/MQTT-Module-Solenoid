#include <unity.h>

#include "ModuleProtocol.h"
#include "SolenoidCurrent.h"
#include "fakes/FakeEeprom.h"
#include "fakes/FakeSolenoidSense.h"

namespace
{

const uint8_t kDropout = module_protocol::kSolenoidFaultDropout;
const uint8_t kShort = module_protocol::kSolenoidFaultShort;
const uint8_t kUnder = module_protocol::kSolenoidFaultUndercurrent;
const uint8_t kChannels = 4;

/**
 * One millisecond per sample and no settle, so a waveform finishes
 * in one update.
 *
 * @return Counts and times for an injected waveform.
 */
SolenoidSenseConfig fastSenseConfig()
{
  SolenoidSenseConfig config;
  config.sampleUs = 1000;
  config.settleMs = 0;
  config.bumpCounts = 20;
  config.bumpMinMs = 2;
  config.bumpMaxMs = 8;
  config.releaseCounts = 5;
  config.shortCounts = 400;
  config.shortLimitMs = 30;
  config.underCounts = 10;
  config.underLimitMs = 30;
  config.baselineShift = 8;
  config.seedSamples = 1;
  config.disconnectCounts = 0;
  return config;
}

/**
 * One watcher and the fakes it reads. sequence numbers the samples.
 */
struct CurrentRig
{
  FakeSolenoidSense sense;
  FakeEeprom eeprom;
  SolenoidSenseConfig config;
  SolenoidCurrent current;
  uint16_t sequence;

  /**
   * Builds a four-channel watcher.
   *
   * @param senseConfig Thresholds. Null uses fastSenseConfig.
   * @param image EEPROM prefix, or nullptr for a blank image.
   * @param imageLength Bytes to copy from image.
   */
  explicit CurrentRig(const SolenoidSenseConfig* senseConfig = nullptr,
                      const uint8_t* image = nullptr,
                      uint16_t imageLength = 0)
    : eeprom(image, imageLength),
      config(senseConfig == nullptr ? fastSenseConfig() : *senseConfig),
      current(sense, eeprom, kChannels, config),
      sequence(0)
  {
  }

  /**
   * Queues one sample and advances the sequence.
   *
   * @param index Zero-based channel.
   * @param counts ADC counts.
   * @param gap True when a conversion was lost before this one.
   * @return Nothing.
   */
  void push(uint8_t index, uint16_t counts, bool gap = false)
  {
    sense.push(index, counts, sequence, gap);
    sequence = static_cast<uint16_t>(sequence + 1U);
  }

  /**
   * Runs one update.
   *
   * @param nowMs Milliseconds passed to the watcher.
   * @param holding True for each channel whose hold is committed.
   * @return Nothing.
   */
  void step(uint32_t nowMs, const bool* holding)
  {
    current.update(nowMs, holding);
  }
};

/**
 * Queues the same count several times.
 *
 * @param rig Watcher under test.
 * @param index Zero-based channel.
 * @param counts ADC counts.
 * @param times How many samples to queue.
 * @return Nothing.
 */
void pushTimes(CurrentRig& rig, uint8_t index, uint16_t counts, uint8_t times)
{
  for (uint8_t sample = 0; sample < times; ++sample)
  {
    rig.push(index, counts);
  }
}

/**
 * Queues a one-count seed, a 2 ms rise, and the return to the seed.
 *
 * @param rig Watcher under test.
 * @param index Zero-based channel.
 * @return Nothing.
 */
void pushDropout(CurrentRig& rig, uint8_t index)
{
  rig.push(index, 100);
  pushTimes(rig, index, 130, 3);
  rig.push(index, 100);
}

/**
 * Reads a big-endian uint16.
 *
 * @param data Two-byte source.
 * @return Decoded value.
 */
uint16_t readBe16(const uint8_t* data)
{
  return static_cast<uint16_t>(
      (static_cast<uint16_t>(data[0]) << 8) | data[1]);
}

/**
 * Reads a big-endian uint32.
 *
 * @param data Four-byte source.
 * @return Decoded value.
 */
uint32_t readBe32(const uint8_t* data)
{
  return (static_cast<uint32_t>(data[0]) << 24) |
         (static_cast<uint32_t>(data[1]) << 16) |
         (static_cast<uint32_t>(data[2]) << 8) |
         static_cast<uint32_t>(data[3]);
}

/**
 * Converts one ADC count the same way the watcher does.
 *
 * @param counts 10-bit count.
 * @return Nearest milliamp.
 */
uint16_t milliampsForCounts(uint16_t counts)
{
  return static_cast<uint16_t>(
      (static_cast<uint32_t>(counts) * 55UL + 32UL) / 64UL);
}

/**
 * Converts a sum of counts the same way the watcher does.
 *
 * @param sum Sum of counts.
 * @param count How many counts were summed.
 * @return Nearest milliamp.
 */
uint16_t milliampsForMean(uint32_t sum, uint32_t count)
{
  const uint64_t milli =
      (static_cast<uint64_t>(sum) * 55ULL +
       static_cast<uint64_t>(count) * 32ULL) /
      (static_cast<uint64_t>(count) * 64ULL);
  return static_cast<uint16_t>(milli);
}

/**
 * Checks that every byte after the index is zero.
 *
 * @param body 16-byte record.
 * @param index Expected first byte.
 * @return Nothing.
 */
void expectEmptyRecord(const uint8_t* body, uint8_t index)
{
  TEST_ASSERT_EQUAL_UINT8(index, body[0]);
  for (uint8_t offset = 1; offset < 16; ++offset)
  {
    TEST_ASSERT_EQUAL_UINT8(0, body[offset]);
  }
}

const uint16_t kTotalsBase = 8;
const uint16_t kSlotBytes = 128;
const uint8_t kSlotCount = 4;
const uint8_t kMagic = 0xA5;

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
 * Blank EEPROM image with room for the fault pairs and four slots.
 */
struct StoredTotals
{
  uint8_t bytes[kTotalsBase + kSlotCount * kSlotBytes];

  /**
   * Fills the image with 0xFF, which is a blank chip.
   */
  StoredTotals()
  {
    for (uint16_t index = 0; index < sizeof(bytes); ++index)
    {
      bytes[index] = 0xFF;
    }
  }

  /**
   * Points at one slot inside the image.
   *
   * @param slot Zero-based slot.
   * @return First byte of that slot.
   */
  uint8_t* slot(uint8_t slotIndex)
  {
    return bytes + kTotalsBase +
           static_cast<uint16_t>(slotIndex) * kSlotBytes;
  }
};

/**
 * Writes one valid channel-0 slot. The other records stay zero.
 *
 * @param slot 128-byte slot.
 * @param sequence Sequence stored in the slot.
 * @param cycles Holds committed.
 * @param seconds Closed seconds.
 * @param falls Confirmed falls.
 * @param dropPeakSum Sum of rises, in counts.
 * @param quietSum Sum of quiet samples, in counts.
 * @param quietCount How many quiet samples were summed.
 * @return Nothing.
 */
void writeTotalsSlot(uint8_t* slot, uint32_t sequence, uint32_t cycles,
                     uint32_t seconds, uint16_t falls,
                     uint32_t dropPeakSum, uint64_t quietSum,
                     uint64_t quietCount)
{
  for (uint16_t index = 0; index < kSlotBytes; ++index)
  {
    slot[index] = 0;
  }
  slot[0] = kMagic;
  writeLe32(slot + 2, sequence);
  writeLe32(slot + 6, cycles);
  writeLe32(slot + 10, seconds);
  writeLe16(slot + 14, falls);
  writeLe32(slot + 16, dropPeakSum);
  writeLe64(slot + 20, quietSum);
  writeLe64(slot + 28, quietCount);
  slot[1] = module_protocol::crc8Smbus(slot + 2, kSlotBytes - 2);
}

/**
 * Checks one totals record.
 *
 * @param current Watcher to read.
 * @param index Zero-based channel.
 * @param cycles Expected holds.
 * @param seconds Expected seconds.
 * @param falls Expected falls.
 * @param dropPeakMa Expected average drop peak.
 * @param holdMa Expected average hold current.
 * @return Nothing.
 */
void expectTotals(SolenoidCurrent& current, uint8_t index, uint32_t cycles,
                  uint32_t seconds, uint16_t falls, uint16_t dropPeakMa,
                  uint16_t holdMa)
{
  uint8_t body[16] = {};
  TEST_ASSERT_EQUAL_UINT8(16, current.readTotals(index, body));
  TEST_ASSERT_EQUAL_UINT8(index, body[0]);
  TEST_ASSERT_EQUAL_UINT8(0, body[1]);
  TEST_ASSERT_EQUAL_UINT32(cycles, readBe32(body + 2));
  TEST_ASSERT_EQUAL_UINT32(seconds, readBe32(body + 6));
  TEST_ASSERT_EQUAL_UINT16(falls, readBe16(body + 10));
  TEST_ASSERT_EQUAL_UINT16(dropPeakMa, readBe16(body + 12));
  TEST_ASSERT_EQUAL_UINT16(holdMa, readBe16(body + 14));
}

/**
 * Polls until a totals save stops arming bytes.
 *
 * @param rig Watcher under test.
 * @param nowMs Milliseconds passed to each idle update.
 * @return Nothing.
 */
void drainStore(CurrentRig& rig, uint32_t nowMs)
{
  bool idle[kChannels] = {};
  uint8_t previous = rig.eeprom.startCount;
  for (uint16_t pass = 0; pass < 400; ++pass)
  {
    rig.step(nowMs, idle);
    if (!rig.eeprom.writing && rig.eeprom.startCount == previous)
    {
      return;
    }
    previous = rig.eeprom.startCount;
  }
  TEST_FAIL_MESSAGE("EEPROM save did not finish");
}

}


/**
 * A flat hold seeds the baseline and does not fault or program.
 *
 * @return Nothing.
 */
void testFlatHoldDoesNotFault()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 100, 20);

  rig.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startCount);
  TEST_ASSERT_TRUE(rig.sense.watched[0]);
  TEST_ASSERT_FALSE(rig.sense.watched[1]);
  TEST_ASSERT_FALSE(rig.sense.began);
  uint8_t fault[8] = {};
  TEST_ASSERT_EQUAL_UINT8(8, rig.current.readFault(fault));
  const uint8_t expected[] = {0, 0, 0, 1, 0, 2, 0, 3};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, fault, 8);
}

/**
 * A 2 ms rise that returns latches dropout. A later rise stays dropout.
 *
 * @return Nothing.
 */
void testDropoutLatchesAndSticks()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  pushDropout(rig, 0);

  rig.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.current.reason(0));
  TEST_ASSERT_TRUE(rig.sense.watched[0]);
  pushDropout(rig, 0);
  rig.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.current.reason(0));
  TEST_ASSERT_FALSE(rig.sense.watched[0]);
}

/**
 * A rise that is still high at 8 ms is cancelled, not latched.
 *
 * @return Nothing.
 */
void testRiseThatStaysHighIsNotDropout()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 130, 9);
  rig.push(0, 100);

  rig.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
}

/**
 * A rise that falls back before 2 ms does not latch.
 *
 * @return Nothing.
 */
void testShortRiseDoesNotLatch()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  rig.push(0, 130);
  rig.push(0, 100);

  rig.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
}

/**
 * A return on the sample that reaches 8 ms still counts as dropout.
 *
 * @return Nothing.
 */
void testReturnAtEightMillisecondsLatches()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 130, 8);
  rig.push(0, 100);

  rig.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.current.reason(0));
}

/**
 * Ten short samples do not latch. Thirty-one do.
 *
 * @return Nothing.
 */
void testShortNeedsThirtyMilliseconds()
{
  bool held[kChannels] = {true, false, false, false};

  CurrentRig brief;
  pushTimes(brief, 0, 500, 10);
  brief.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(0, brief.current.reason(0));

  CurrentRig heldShort;
  pushTimes(heldShort, 0, 500, 31);
  heldShort.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(kShort, heldShort.current.reason(0));
}

/**
 * Ten samples between the floors do not latch. Thirty-one do.
 * Counts of zero are the open-coil band, so this uses 5.
 *
 * @return Nothing.
 */
void testUnderNeedsThirtyMilliseconds()
{
  bool held[kChannels] = {true, false, false, false};

  CurrentRig brief;
  pushTimes(brief, 0, 5, 10);
  brief.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(0, brief.current.reason(0));
  TEST_ASSERT_FALSE(brief.current.disconnected(0));

  CurrentRig heldUnder;
  pushTimes(heldUnder, 0, 5, 31);
  heldUnder.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(kUnder, heldUnder.current.reason(0));
  TEST_ASSERT_FALSE(heldUnder.current.disconnected(0));
}

/**
 * Samples during the settle, and samples while the hold is off,
 * are dropped. The watch arms on the settle sample.
 *
 * @return Nothing.
 */
void testSamplesBeforeSettleAndWhileIdleAreIgnored()
{
  SolenoidSenseConfig config = fastSenseConfig();
  config.settleMs = 50;
  CurrentRig rig(&config);
  bool held[kChannels] = {true, false, false, false};
  bool idle[kChannels] = {};

  pushTimes(rig, 0, 500, 31);
  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
  TEST_ASSERT_FALSE(rig.sense.watched[0]);

  pushTimes(rig, 0, 500, 31);
  rig.step(0, held);
  rig.step(49, held);
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
  TEST_ASSERT_FALSE(rig.sense.watched[0]);

  pushTimes(rig, 0, 500, 31);
  rig.step(50, held);
  TEST_ASSERT_EQUAL_UINT8(kShort, rig.current.reason(0));
  TEST_ASSERT_TRUE(rig.sense.watched[0]);
}

/**
 * A dropout on channel 2 leaves channel 0 clear.
 *
 * @return Nothing.
 */
void testDropoutOnOneChannelLeavesTheOtherClear()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, true, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 100, 4);
  pushDropout(rig, 2);

  rig.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.current.reason(2));
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(1));
}

/**
 * A gap cancels the open rise. The following return does not latch.
 *
 * @return Nothing.
 */
void testGapCancelsAnOpenBump()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  rig.push(0, 130);
  rig.push(0, 130);
  rig.push(0, 130, true);
  rig.push(0, 100);

  rig.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
}

/**
 * Four seed samples average. One count under the rise does not open
 * it. A 2 ms rise from that average latches when it returns.
 *
 * @return Nothing.
 */
void testSeedAverageSetsTheBaseline()
{
  SolenoidSenseConfig config = fastSenseConfig();
  config.seedSamples = 4;
  CurrentRig rig(&config);
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 80);
  rig.push(0, 80);
  rig.push(0, 80);
  rig.push(0, 120);
  rig.push(0, 109);
  pushTimes(rig, 0, 110, 3);
  rig.push(0, 90);

  rig.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.current.reason(0));
}

/**
 * Time is the sequence step times one conversion. A step of four
 * conversions confirms a two-sample rise. A step of one does not.
 *
 * @return Nothing.
 */
void testSequenceDeltaIsTheTimeBase()
{
  bool held[kChannels] = {true, false, false, false};

  CurrentRig wide;
  wide.sense.push(0, 100, 0, false);
  wide.sense.push(0, 130, 4, false);
  wide.sense.push(0, 130, 8, false);
  wide.sense.push(0, 100, 12, false);
  wide.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(kDropout, wide.current.reason(0));

  CurrentRig narrow;
  narrow.sense.push(0, 100, 0, false);
  narrow.sense.push(0, 130, 1, false);
  narrow.sense.push(0, 130, 2, false);
  narrow.sense.push(0, 100, 3, false);
  narrow.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(0, narrow.current.reason(0));
}

/**
 * A blank image boots clear and is not programmed.
 *
 * @return Nothing.
 */
void testBlankImageBootsClear()
{
  CurrentRig rig;
  bool idle[kChannels] = {};

  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(5));
}

/**
 * A matched dropout pair boots faulted and is not rewritten.
 *
 * @return Nothing.
 */
void testStoredDropoutBootsFaulted()
{
  const uint8_t image[] = {kDropout, static_cast<uint8_t>(~kDropout)};
  CurrentRig rig(nullptr, image, 2);
  bool idle[kChannels] = {};

  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.current.reason(0));
  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startCount);
}

/**
 * A matched short pair boots short and is not rewritten.
 *
 * @return Nothing.
 */
void testStoredShortIsNotRewritten()
{
  const uint8_t image[] = {kShort, static_cast<uint8_t>(~kShort)};
  CurrentRig rig(nullptr, image, 2);
  bool idle[kChannels] = {};

  TEST_ASSERT_EQUAL_UINT8(kShort, rig.current.reason(0));
  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startCount);
}

/**
 * A complement written before the reason byte boots as dropout.
 * The next update repairs the reason byte.
 *
 * @return Nothing.
 */
void testTornComplementBootsDropout()
{
  const uint8_t image[] = {0xFF, static_cast<uint8_t>(~kDropout)};
  CurrentRig rig(nullptr, image, 2);
  bool idle[kChannels] = {};

  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.current.reason(0));
  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(1, rig.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT16(0, rig.eeprom.started[0]);
  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.eeprom.startedValue[0]);
}

/**
 * A reason byte written before its complement stays that reason.
 *
 * @return Nothing.
 */
void testTornReasonStaysShort()
{
  const uint8_t image[] = {kShort, 0xFF};
  CurrentRig rig(nullptr, image, 2);
  bool idle[kChannels] = {};

  TEST_ASSERT_EQUAL_UINT8(kShort, rig.current.reason(0));
  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT16(1, rig.eeprom.started[0]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~kShort),
                          rig.eeprom.startedValue[0]);
}

/**
 * A pair that matches nothing boots as dropout.
 *
 * @return Nothing.
 */
void testGarbageImageBootsDropout()
{
  const uint8_t image[] = {0x00, 0x00};
  CurrentRig rig(nullptr, image, 2);

  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.current.reason(0));
}

/**
 * A half-finished clear whose complement is still under-current
 * boots as under-current.
 *
 * @return Nothing.
 */
void testHalfClearedImageBootsUnder()
{
  const uint8_t image[] = {0xFF, static_cast<uint8_t>(~kUnder)};
  CurrentRig rig(nullptr, image, 2);

  TEST_ASSERT_EQUAL_UINT8(kUnder, rig.current.reason(0));
}

/**
 * The first programmed byte is the complement. Channel 2 uses the
 * third pair.
 *
 * @return Nothing.
 */
void testFaultWritesTheComplementFirst()
{
  bool held[kChannels] = {true, false, false, false};
  CurrentRig first;
  first.eeprom.hold = true;
  pushDropout(first, 0);
  first.step(0, held);

  TEST_ASSERT_EQUAL_UINT8(kDropout, first.current.reason(0));
  TEST_ASSERT_EQUAL_UINT8(1, first.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT16(1, first.eeprom.started[0]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~kDropout),
                          first.eeprom.startedValue[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, first.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, first.eeprom.bytes[1]);

  bool channelTwo[kChannels] = {false, false, true, false};
  CurrentRig second;
  second.eeprom.hold = true;
  pushDropout(second, 2);
  second.step(0, channelTwo);
  TEST_ASSERT_EQUAL_UINT16(5, second.eeprom.started[0]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~kDropout),
                          second.eeprom.startedValue[0]);
}

/**
 * reset clears the RAM reason at once. The stored pair goes blank
 * over the following updates, reason byte first. A reader of the
 * chip stays faulted until both bytes are blank. The close starts
 * a totals save, and that save waits while the pair still differs.
 *
 * @return Nothing.
 */
void testResetClearsRamThenTheImage()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  bool idle[kChannels] = {};
  pushDropout(rig, 0);
  rig.step(0, held);
  rig.step(0, idle);
  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~kDropout), rig.eeprom.bytes[1]);
  TEST_ASSERT_TRUE(rig.eeprom.writing);
  TEST_ASSERT_EQUAL_UINT16(kTotalsBase, rig.eeprom.pendingAddress);
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.pendingValue);

  rig.current.reset(0);
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.eeprom.bytes[0]);

  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT16(0, rig.eeprom.pendingAddress);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.pendingValue);
  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.eeprom.bytes[0]);
  {
    SolenoidCurrent again(rig.sense, rig.eeprom, kChannels, rig.config);
    TEST_ASSERT_EQUAL_UINT8(kDropout, again.reason(0));
  }

  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~kDropout), rig.eeprom.bytes[1]);
  {
    SolenoidCurrent again(rig.sense, rig.eeprom, kChannels, rig.config);
    TEST_ASSERT_EQUAL_UINT8(kDropout, again.reason(0));
  }

  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[1]);
  TEST_ASSERT_TRUE(rig.eeprom.writing);
  TEST_ASSERT_TRUE(rig.eeprom.pendingAddress >= kTotalsBase);
  {
    SolenoidCurrent again(rig.sense, rig.eeprom, kChannels, rig.config);
    TEST_ASSERT_EQUAL_UINT8(0, again.reason(0));
  }
}

/**
 * A short that completes before a later waveform keeps the short.
 *
 * @return Nothing.
 */
void testShortWinsOverALaterBump()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  pushTimes(rig, 0, 500, 31);
  pushDropout(rig, 0);

  rig.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(kShort, rig.current.reason(0));

  pushDropout(rig, 0);
  rig.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(kShort, rig.current.reason(0));
  TEST_ASSERT_FALSE(rig.sense.watched[0]);
}

/**
 * A channel that has never held reads an empty cycle and empty totals.
 * An index past the count, or a null destination, is rejected.
 *
 * @return Nothing.
 */
void testCycleIsEmptyUntilAHold()
{
  CurrentRig rig;
  uint8_t cycle[16];
  uint8_t totals[16];
  TEST_ASSERT_EQUAL_UINT8(16, rig.current.readCycle(0, cycle));
  TEST_ASSERT_EQUAL_UINT8(16, rig.current.readTotals(2, totals));
  expectEmptyRecord(cycle, 0);
  expectEmptyRecord(totals, 2);
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.readCycle(4, cycle));
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.readCycle(0, nullptr));
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.readTotals(4, totals));
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.readTotals(0, nullptr));
}

/**
 * Quiet samples after the seed set the hold average, the band, and
 * the lifetime cycle count. Ripple and falls stay at 0.
 *
 * @return Nothing.
 */
void testFlatHoldAveragesTheQuietSamples()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 100, 4);
  rig.step(0, held);

  uint8_t cycle[16] = {};
  TEST_ASSERT_EQUAL_UINT8(16, rig.current.readCycle(0, cycle));
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleLive, cycle[1]);
  const uint16_t hold = milliampsForCounts(100);
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(cycle + 2));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 4));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 6));
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(cycle + 8));
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(cycle + 10));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 12));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 14));

  uint8_t totals[16] = {};
  TEST_ASSERT_EQUAL_UINT8(16, rig.current.readTotals(0, totals));
  TEST_ASSERT_EQUAL_UINT32(1, readBe32(totals + 2));
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(totals + 14));
}

/**
 * Samples during the settle stay out of the average. After the
 * settle, the quiet samples set the average and the ripple.
 *
 * @return Nothing.
 */
void testSettleSamplesStayOutOfTheAverage()
{
  SolenoidSenseConfig config = fastSenseConfig();
  config.settleMs = 50;
  CurrentRig rig(&config);
  bool held[kChannels] = {true, false, false, false};
  pushTimes(rig, 0, 200, 6);
  rig.step(0, held);
  rig.step(49, held);

  uint8_t early[16] = {};
  rig.current.readCycle(0, early);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleLive, early[1]);
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(early + 2));

  rig.push(0, 100);
  rig.push(0, 90);
  rig.push(0, 110);
  rig.step(50, held);

  uint8_t cycle[16] = {};
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(100), readBe16(cycle + 2));
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(10), readBe16(cycle + 4));
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(90), readBe16(cycle + 8));
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(110), readBe16(cycle + 10));
}

/**
 * Samples that sit the same distance either side of the baseline
 * report that distance as the ripple. The baseline does not move.
 *
 * @return Nothing.
 */
void testRippleIsTheMeanDistanceFromTheBaseline()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  rig.push(0, 110);
  rig.push(0, 90);
  rig.push(0, 110);
  rig.push(0, 90);
  rig.step(0, held);

  uint8_t cycle[16] = {};
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(100), readBe16(cycle + 2));
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(10), readBe16(cycle + 4));
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(90), readBe16(cycle + 8));
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(110), readBe16(cycle + 10));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 12));
}

/**
 * A rise that falls back before 2 ms stays out of the fall count
 * and the drop peak. The return sample is the hold average.
 *
 * @return Nothing.
 */
void testShortRiseStaysOutOfTheDropPeak()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  rig.push(0, 130);
  rig.push(0, 100);
  rig.step(0, held);

  uint8_t cycle[16] = {};
  rig.current.readCycle(0, cycle);
  const uint16_t hold = milliampsForCounts(100);
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(cycle + 2));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 6));
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(cycle + 10));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 12));
}

/**
 * A rise that is still high at 8 ms is not a fall. The drop peak
 * stays 0.
 *
 * @return Nothing.
 */
void testRiseThatStaysHighLeavesTheDropPeakAtZero()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 130, 9);
  rig.push(0, 100);
  rig.step(0, held);

  uint8_t cycle[16] = {};
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 6));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 12));
}

/**
 * One confirmed fall records its rise above the frozen baseline.
 * The other channel stays empty. Releasing the hold freezes the
 * record. reset leaves it. The next hold clears it and keeps the
 * lifetime fall. A later waveform while faulted does not add a
 * second fall, and another channel does not move this total.
 *
 * @return Nothing.
 */
void testConfirmedFallFeedsTheDropPeakAndTheTotals()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 100, 4);
  pushDropout(rig, 0);
  rig.step(0, held);

  const uint16_t hold = milliampsForCounts(100);
  const uint16_t peak = milliampsForCounts(30);
  uint8_t cycle[16] = {};
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleLive, cycle[1]);
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(cycle + 2));
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(cycle + 6));
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(cycle + 10));
  TEST_ASSERT_EQUAL_UINT16(peak, readBe16(cycle + 12));

  uint8_t other[16] = {};
  rig.current.readCycle(1, other);
  expectEmptyRecord(other, 1);
  rig.current.readTotals(1, other);
  expectEmptyRecord(other, 1);

  pushDropout(rig, 0);
  rig.step(0, held);
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(cycle + 6));

  bool off[kChannels] = {false, false, false, false};
  rig.step(0, off);
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleClosed, cycle[1]);
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(cycle + 6));
  TEST_ASSERT_EQUAL_UINT16(peak, readBe16(cycle + 12));

  uint8_t totals[16] = {};
  rig.current.readTotals(0, totals);
  TEST_ASSERT_EQUAL_UINT32(1, readBe32(totals + 2));
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(totals + 10));
  TEST_ASSERT_EQUAL_UINT16(peak, readBe16(totals + 12));
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(totals + 14));

  rig.current.reset(0);
  TEST_ASSERT_EQUAL_UINT8(0, rig.current.reason(0));
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleClosed, cycle[1]);
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(cycle + 6));
  rig.current.readTotals(0, totals);
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(totals + 10));

  rig.step(0, held);
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleLive, cycle[1]);
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 2));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 6));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 12));
  rig.current.readTotals(0, totals);
  TEST_ASSERT_EQUAL_UINT32(2, readBe32(totals + 2));
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(totals + 10));
  TEST_ASSERT_EQUAL_UINT16(peak, readBe16(totals + 12));
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(totals + 14));

  rig.step(0, off);
  bool otherHeld[kChannels] = {false, true, false, false};
  rig.push(1, 80);
  pushTimes(rig, 1, 80, 3);
  rig.step(0, otherHeld);
  rig.current.readTotals(0, totals);
  TEST_ASSERT_EQUAL_UINT32(2, readBe32(totals + 2));
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(totals + 10));
  TEST_ASSERT_EQUAL_UINT16(peak, readBe16(totals + 12));
  TEST_ASSERT_EQUAL_UINT16(hold, readBe16(totals + 14));
  rig.current.readTotals(1, totals);
  TEST_ASSERT_EQUAL_UINT32(1, readBe32(totals + 2));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(totals + 10));
}

/**
 * A short leaves the fall count at 0, puts the high current into
 * the average, and freezes that record when the hold opens.
 *
 * @return Nothing.
 */
void testShortRaisesTheAverageAndFreezes()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  pushTimes(rig, 0, 500, 31);
  rig.step(0, held);
  bool off[kChannels] = {false, false, false, false};
  rig.step(0, off);

  uint8_t cycle[16] = {};
  rig.current.readCycle(0, cycle);
  TEST_ASSERT_EQUAL_UINT8(kShort, rig.current.reason(0));
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleClosed, cycle[1]);
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(500), readBe16(cycle + 2));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 6));
  TEST_ASSERT_EQUAL_UINT16(0, readBe16(cycle + 12));
}

/**
 * Quiet samples below the rise threshold weight the hold average
 * by sample count. Two low samples and one high sample land between
 * the two levels.
 *
 * @return Nothing.
 */
void testLifetimeHoldAverageWeightsEveryQuietSample()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  rig.push(0, 90);
  rig.push(0, 90);
  rig.push(0, 110);
  rig.step(0, held);

  const uint16_t average = milliampsForMean(290, 3);
  uint8_t cycle[16] = {};
  uint8_t totals[16] = {};
  rig.current.readCycle(0, cycle);
  rig.current.readTotals(0, totals);
  TEST_ASSERT_EQUAL_UINT16(average, readBe16(cycle + 2));
  TEST_ASSERT_EQUAL_UINT16(average, readBe16(totals + 14));
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(90), readBe16(cycle + 8));
  TEST_ASSERT_EQUAL_UINT16(milliampsForCounts(110), readBe16(cycle + 10));
}

/**
 * A live hold reports the seconds so far. Closing freezes them and
 * adds them to the lifetime once. The next live hold adds only its
 * own seconds on top.
 *
 * @return Nothing.
 */
void testCycleSecondsFreezeAndTotalsAddTheLiveHold()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  bool off[kChannels] = {false, false, false, false};
  rig.step(0, held);
  rig.step(1500, held);

  uint8_t cycle[16] = {};
  uint8_t totals[16] = {};
  rig.current.readCycle(0, cycle);
  rig.current.readTotals(0, totals);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleLive, cycle[1]);
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(cycle + 14));
  TEST_ASSERT_EQUAL_UINT32(1, readBe32(totals + 2));
  TEST_ASSERT_EQUAL_UINT32(1, readBe32(totals + 6));

  rig.step(2500, off);
  rig.current.readCycle(0, cycle);
  rig.current.readTotals(0, totals);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidCycleClosed, cycle[1]);
  TEST_ASSERT_EQUAL_UINT16(2, readBe16(cycle + 14));
  TEST_ASSERT_EQUAL_UINT32(2, readBe32(totals + 6));

  rig.step(2500, held);
  rig.step(3500, held);
  rig.current.readCycle(0, cycle);
  rig.current.readTotals(0, totals);
  TEST_ASSERT_EQUAL_UINT16(1, readBe16(cycle + 14));
  TEST_ASSERT_EQUAL_UINT32(2, readBe32(totals + 2));
  TEST_ASSERT_EQUAL_UINT32(3, readBe32(totals + 6));
}

/**
 * A blank chip boots with zero totals and does not program.
 *
 * @return Nothing.
 */
void testBlankTotalsBootAtZero()
{
  CurrentRig rig;
  bool idle[kChannels] = {};

  expectTotals(rig.current, 0, 0, 0, 0, 0, 0);
  uint8_t cycle[16] = {};
  TEST_ASSERT_EQUAL_UINT8(16, rig.current.readCycle(0, cycle));
  expectEmptyRecord(cycle, 0);
  rig.step(0, idle);
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startCount);
  for (uint8_t index = 0; index < kTotalsBase; ++index)
  {
    TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[index]);
  }
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[kTotalsBase]);
}

/**
 * A closed hold is restored by a new watcher. The cycle record is
 * not. One more quiet sample keeps the weighted average going.
 *
 * @return Nothing.
 */
void testClosedHoldRestoresTotals()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  bool off[kChannels] = {};
  rig.push(0, 100);
  rig.push(0, 100);
  rig.push(0, 100);
  rig.push(0, 110);
  pushDropout(rig, 0);
  rig.step(0, held);
  rig.step(2500, off);
  drainStore(rig, 2500);

  const uint16_t hold = milliampsForMean(410, 4);
  const uint16_t peak = milliampsForCounts(30);
  expectTotals(rig.current, 0, 1, 2, 1, peak, hold);
  TEST_ASSERT_EQUAL_UINT8(kMagic, rig.eeprom.bytes[kTotalsBase]);
  TEST_ASSERT_EQUAL_UINT8(kDropout, rig.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~kDropout),
                          rig.eeprom.bytes[1]);

  SolenoidCurrent again(rig.sense, rig.eeprom, kChannels, rig.config);
  uint8_t cycle[16] = {};
  TEST_ASSERT_EQUAL_UINT8(16, again.readCycle(0, cycle));
  expectEmptyRecord(cycle, 0);
  expectTotals(again, 0, 1, 2, 1, peak, hold);
  expectTotals(again, 1, 0, 0, 0, 0, 0);
  TEST_ASSERT_EQUAL_UINT8(kDropout, again.reason(0));

  again.reset(0);
  rig.push(0, 110);
  rig.push(0, 110);
  again.update(0, held);
  expectTotals(again, 0, 2, 2, 1, peak, milliampsForMean(520, 5));
}

/**
 * A bad CRC and a cleared magic are skipped. The older slot loads.
 *
 * @return Nothing.
 */
void testBadSlotIsSkipped()
{
  StoredTotals image;
  writeTotalsSlot(image.slot(0), 1, 3, 9, 1, 30, 100, 1);
  writeTotalsSlot(image.slot(1), 8, 99, 1, 0, 0, 0, 0);
  image.slot(1)[0] = 0;
  writeTotalsSlot(image.slot(2), 9, 77, 1, 0, 0, 0, 0);
  image.slot(2)[1] = static_cast<uint8_t>(image.slot(2)[1] ^ 0xFF);

  CurrentRig rig(nullptr, image.bytes, sizeof(image.bytes));
  uint8_t cycle[16] = {};
  TEST_ASSERT_EQUAL_UINT8(16, rig.current.readCycle(0, cycle));
  expectEmptyRecord(cycle, 0);
  expectTotals(rig.current, 0, 3, 9, 1, milliampsForCounts(30),
               milliampsForCounts(100));
}

/**
 * The highest sequence is the one that loads. The next save uses
 * the following slot.
 *
 * @return Nothing.
 */
void testHigherSequenceWins()
{
  StoredTotals image;
  writeTotalsSlot(image.slot(0), 1, 1, 1, 0, 0, 0, 0);
  writeTotalsSlot(image.slot(2), 5, 7, 11, 0, 0, 0, 0);
  writeTotalsSlot(image.slot(3), 4, 6, 2, 0, 0, 0, 0);

  CurrentRig rig(nullptr, image.bytes, sizeof(image.bytes));
  expectTotals(rig.current, 0, 7, 11, 0, 0, 0);

  bool held[kChannels] = {true, false, false, false};
  bool off[kChannels] = {};
  rig.step(0, held);
  const uint8_t before = rig.eeprom.startCount;
  rig.step(0, off);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before + 1U),
                          rig.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT16(
      static_cast<uint16_t>(kTotalsBase + kSlotBytes),
      rig.eeprom.started[0]);
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startedValue[0]);
}

/**
 * A second close while a save is running starts the next slot.
 * The finished image matches the later totals.
 *
 * @return Nothing.
 */
void testSecondCloseRestartsTheSave()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  bool off[kChannels] = {};
  rig.step(0, held);
  rig.step(1000, off);
  TEST_ASSERT_EQUAL_UINT8(1, rig.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT16(kTotalsBase, rig.eeprom.started[0]);

  rig.step(1000, held);
  rig.step(4000, off);
  drainStore(rig, 4000);

  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.bytes[kTotalsBase]);
  TEST_ASSERT_EQUAL_UINT8(
      kMagic, rig.eeprom.bytes[kTotalsBase + kSlotBytes]);

  SolenoidCurrent again(rig.sense, rig.eeprom, kChannels, rig.config);
  expectTotals(again, 0, 2, 4, 0, 0, 0);
  uint8_t cycle[16] = {};
  TEST_ASSERT_EQUAL_UINT8(16, again.readCycle(0, cycle));
  expectEmptyRecord(cycle, 0);
}

/**
 * A fault that latches during a totals save takes the next byte.
 * The complement is still written first.
 *
 * @return Nothing.
 */
void testFaultBytePrecedesTotals()
{
  CurrentRig rig;
  bool both[kChannels] = {true, true, false, false};
  bool onlyOne[kChannels] = {false, true, false, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 100, 2);
  rig.push(1, 100);
  rig.step(0, both);
  rig.step(1000, onlyOne);

  TEST_ASSERT_EQUAL_UINT8(1, rig.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT16(kTotalsBase, rig.eeprom.started[0]);
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startedValue[0]);

  pushDropout(rig, 1);
  rig.step(1000, onlyOne);
  TEST_ASSERT_EQUAL_UINT8(2, rig.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT16(3, rig.eeprom.started[1]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~kDropout),
                          rig.eeprom.startedValue[1]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[2]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[3]);
}

/**
 * A hold that is still committed does not arm a save.
 *
 * @return Nothing.
 */
void testOpenHoldDoesNotSave()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  rig.push(0, 100);
  pushTimes(rig, 0, 100, 4);
  rig.step(0, held);
  rig.step(5000, held);

  expectTotals(rig.current, 0, 1, 5, 0, 0, milliampsForCounts(100));
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[kTotalsBase]);
}

/**
 * reset leaves the stored totals for the next boot.
 *
 * @return Nothing.
 */
void testResetLeavesStoredTotals()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  bool off[kChannels] = {};
  rig.push(0, 100);
  pushTimes(rig, 0, 100, 2);
  rig.step(0, held);
  rig.step(2500, off);
  drainStore(rig, 2500);

  const uint16_t hold = milliampsForCounts(100);
  rig.current.reset(0);
  expectTotals(rig.current, 0, 1, 2, 0, 0, hold);

  SolenoidCurrent again(rig.sense, rig.eeprom, kChannels, rig.config);
  expectTotals(again, 0, 1, 2, 0, 0, hold);
  uint8_t cycle[16] = {};
  TEST_ASSERT_EQUAL_UINT8(16, again.readCycle(0, cycle));
  expectEmptyRecord(cycle, 0);
  TEST_ASSERT_EQUAL_UINT8(0, again.reason(0));
}

/**
 * The close arms one byte, and the next pass arms one more.
 *
 * @return Nothing.
 */
void testOnePassArmsOneByte()
{
  CurrentRig rig;
  bool held[kChannels] = {true, false, false, false};
  bool off[kChannels] = {};
  rig.step(0, held);
  const uint8_t before = rig.eeprom.startCount;
  rig.step(0, off);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before + 1U),
                          rig.eeprom.startCount);
  TEST_ASSERT_EQUAL_UINT16(kTotalsBase, rig.eeprom.started[0]);
  TEST_ASSERT_EQUAL_UINT8(0, rig.eeprom.startedValue[0]);
  TEST_ASSERT_TRUE(rig.eeprom.writing);

  rig.step(0, off);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before + 2U),
                          rig.eeprom.startCount);
  TEST_ASSERT_TRUE(rig.eeprom.writing);
}

/**
 * Thirty-one counts at or below the open-coil line set disconnected.
 * The reason and the stored pair stay clear. Opening the hold keeps
 * the flag. reset clears it. Ten samples do not set it.
 *
 * @return Nothing.
 */
void testDisconnectNeedsThirtyMilliseconds()
{
  SolenoidSenseConfig config = fastSenseConfig();
  config.disconnectCounts = 12;
  config.underCounts = 116;
  bool held[kChannels] = {true, false, false, false};
  bool idle[kChannels] = {};

  CurrentRig brief(&config);
  pushTimes(brief, 0, 0, 10);
  brief.step(0, held);
  TEST_ASSERT_FALSE(brief.current.disconnected(0));
  TEST_ASSERT_EQUAL_UINT8(0, brief.current.reason(0));

  CurrentRig open(&config);
  pushTimes(open, 0, 0, 31);
  open.step(0, held);
  TEST_ASSERT_TRUE(open.current.disconnected(0));
  TEST_ASSERT_EQUAL_UINT8(0, open.current.reason(0));
  TEST_ASSERT_EQUAL_UINT8(0xFF, open.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, open.eeprom.bytes[1]);
  TEST_ASSERT_EQUAL_UINT8(0, open.eeprom.startCount);

  open.step(40, idle);
  TEST_ASSERT_TRUE(open.current.disconnected(0));
  open.current.reset(0);
  TEST_ASSERT_FALSE(open.current.disconnected(0));
  TEST_ASSERT_EQUAL_UINT8(0, open.current.reason(0));
}

/**
 * Zeros then a mid-band level latch under-current. A mid-band level
 * then zeros is an open coil, and the under streak does not win.
 *
 * @return Nothing.
 */
void testDisconnectAndUnderKeepTheirOwnBands()
{
  SolenoidSenseConfig config = fastSenseConfig();
  config.disconnectCounts = 12;
  config.underCounts = 116;
  bool held[kChannels] = {true, false, false, false};

  CurrentRig underBand(&config);
  pushTimes(underBand, 0, 0, 10);
  underBand.step(0, held);
  pushTimes(underBand, 0, 50, 31);
  underBand.step(30, held);
  TEST_ASSERT_EQUAL_UINT8(kUnder, underBand.current.reason(0));
  TEST_ASSERT_FALSE(underBand.current.disconnected(0));

  CurrentRig openBand(&config);
  pushTimes(openBand, 0, 50, 20);
  openBand.step(0, held);
  pushTimes(openBand, 0, 0, 31);
  openBand.step(30, held);
  TEST_ASSERT_TRUE(openBand.current.disconnected(0));
  TEST_ASSERT_EQUAL_UINT8(0, openBand.current.reason(0));
  TEST_ASSERT_EQUAL_UINT8(0xFF, openBand.eeprom.bytes[0]);
}

/**
 * A stored no-power pair boots as no-power. A complement-only
 * power-lost pair boots as power-lost.
 *
 * @return Nothing.
 */
void testStoredPowerReasonsBootAsThemselves()
{
  const uint8_t noPower[] = {
    module_protocol::kSolenoidFaultNoPower,
    static_cast<uint8_t>(~module_protocol::kSolenoidFaultNoPower)
  };
  CurrentRig powered(nullptr, noPower, 2);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultNoPower,
                          powered.current.reason(0));

  const uint8_t lost[] = {
    0xFF,
    static_cast<uint8_t>(~module_protocol::kSolenoidFaultPowerLost)
  };
  CurrentRig dropped(nullptr, lost, 2);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultPowerLost,
                          dropped.current.reason(0));
}

/**
 * Runs the current-watcher cases.
 *
 * @return Nothing.
 */
void runSolenoidCurrentTests()
{
  RUN_TEST(testFlatHoldDoesNotFault);
  RUN_TEST(testDropoutLatchesAndSticks);
  RUN_TEST(testRiseThatStaysHighIsNotDropout);
  RUN_TEST(testShortRiseDoesNotLatch);
  RUN_TEST(testReturnAtEightMillisecondsLatches);
  RUN_TEST(testShortNeedsThirtyMilliseconds);
  RUN_TEST(testUnderNeedsThirtyMilliseconds);
  RUN_TEST(testDisconnectNeedsThirtyMilliseconds);
  RUN_TEST(testDisconnectAndUnderKeepTheirOwnBands);
  RUN_TEST(testStoredPowerReasonsBootAsThemselves);
  RUN_TEST(testSamplesBeforeSettleAndWhileIdleAreIgnored);
  RUN_TEST(testDropoutOnOneChannelLeavesTheOtherClear);
  RUN_TEST(testGapCancelsAnOpenBump);
  RUN_TEST(testSeedAverageSetsTheBaseline);
  RUN_TEST(testSequenceDeltaIsTheTimeBase);
  RUN_TEST(testBlankImageBootsClear);
  RUN_TEST(testStoredDropoutBootsFaulted);
  RUN_TEST(testStoredShortIsNotRewritten);
  RUN_TEST(testTornComplementBootsDropout);
  RUN_TEST(testTornReasonStaysShort);
  RUN_TEST(testGarbageImageBootsDropout);
  RUN_TEST(testHalfClearedImageBootsUnder);
  RUN_TEST(testFaultWritesTheComplementFirst);
  RUN_TEST(testResetClearsRamThenTheImage);
  RUN_TEST(testShortWinsOverALaterBump);
  RUN_TEST(testCycleIsEmptyUntilAHold);
  RUN_TEST(testFlatHoldAveragesTheQuietSamples);
  RUN_TEST(testSettleSamplesStayOutOfTheAverage);
  RUN_TEST(testRippleIsTheMeanDistanceFromTheBaseline);
  RUN_TEST(testShortRiseStaysOutOfTheDropPeak);
  RUN_TEST(testRiseThatStaysHighLeavesTheDropPeakAtZero);
  RUN_TEST(testConfirmedFallFeedsTheDropPeakAndTheTotals);
  RUN_TEST(testShortRaisesTheAverageAndFreezes);
  RUN_TEST(testLifetimeHoldAverageWeightsEveryQuietSample);
  RUN_TEST(testCycleSecondsFreezeAndTotalsAddTheLiveHold);
  RUN_TEST(testBlankTotalsBootAtZero);
  RUN_TEST(testClosedHoldRestoresTotals);
  RUN_TEST(testBadSlotIsSkipped);
  RUN_TEST(testHigherSequenceWins);
  RUN_TEST(testSecondCloseRestartsTheSave);
  RUN_TEST(testFaultBytePrecedesTotals);
  RUN_TEST(testOpenHoldDoesNotSave);
  RUN_TEST(testResetLeavesStoredTotals);
  RUN_TEST(testOnePassArmsOneByte);
}
