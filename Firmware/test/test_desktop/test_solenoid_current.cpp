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
 * Ten low samples do not latch. Thirty-one do.
 *
 * @return Nothing.
 */
void testUnderNeedsThirtyMilliseconds()
{
  bool held[kChannels] = {true, false, false, false};

  CurrentRig brief;
  pushTimes(brief, 0, 0, 10);
  brief.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(0, brief.current.reason(0));

  CurrentRig heldUnder;
  pushTimes(heldUnder, 0, 0, 31);
  heldUnder.step(0, held);
  TEST_ASSERT_EQUAL_UINT8(kUnder, heldUnder.current.reason(0));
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
 * chip stays faulted until both bytes are blank.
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
  TEST_ASSERT_FALSE(rig.eeprom.writing);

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
  TEST_ASSERT_FALSE(rig.eeprom.writing);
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
}
