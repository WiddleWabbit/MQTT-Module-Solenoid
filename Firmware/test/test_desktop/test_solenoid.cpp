#include <unity.h>

#include "ModuleProtocol.h"
#include "SolenoidBank.h"
#include "fakes/FakeEeprom.h"
#include "fakes/FakeSolenoidPort.h"
#include "fakes/FakeSolenoidSense.h"

namespace
{

const uint8_t kOn = module_protocol::kSolenoidStateOn;
const uint8_t kOff = module_protocol::kSolenoidStateOff;
const uint8_t kFault = module_protocol::kSolenoidStateFault;

/**
 * Sense settings that do not trip unless a test pushes samples.
 *
 * @return Counts and times for an idle watch.
 */
SolenoidSenseConfig idleSenseConfig()
{
  SolenoidSenseConfig config;
  config.sampleUs = 104;
  config.settleMs = 50;
  config.bumpCounts = 23;
  config.bumpMinMs = 2;
  config.bumpMaxMs = 8;
  config.releaseCounts = 12;
  config.shortCounts = 803;
  config.shortLimitMs = 30;
  config.underCounts = 40;
  config.underLimitMs = 30;
  config.baselineShift = 8;
  config.seedSamples = 8;
  config.disconnectCounts = 0;
  return config;
}

/**
 * One millisecond per sample and no settle, so a test can finish
 * a bump in one bank step.
 *
 * @return Counts and times for an injected waveform.
 */
SolenoidSenseConfig fastSenseConfig()
{
  SolenoidSenseConfig config = idleSenseConfig();
  config.sampleUs = 1000;
  config.settleMs = 0;
  config.seedSamples = 1;
  config.bumpCounts = 20;
  config.releaseCounts = 5;
  config.shortCounts = 400;
  config.underCounts = 10;
  return config;
}

/**
 * One bank and the fake port it drives. Boot is the first update.
 */
struct Rig
{
  FakeSolenoidPort port;
  FakeSolenoidSense sense;
  FakeEeprom eeprom;
  SolenoidConfig config;
  SolenoidSenseConfig senseConfig;
  SolenoidBank bank;

  /**
   * Builds a four-channel bank. capacitors 0 closes the hold only.
   *
   * @param capacitors How many capacitors the pulse uses.
   * @param chargeMs Idle time required before a pulse.
   * @param pulseMs How long the pulse tie stays on.
   * @param silenceMs Window after the last accepted set.
   * @param sense Current thresholds. Null uses idleSenseConfig.
   * @param image EEPROM prefix, or nullptr for a blank image.
   * @param imageLength Bytes to copy from image.
   * @param probeMs Presence window for one channel. 0 finishes in
   *        the update that starts it.
   * @param probeGapMs Pause before the next channel.
   * @param powerGoodMs Wait for power-good after the rail enables.
   * @param powerGoodBlankMs How long a low power-good is ignored
   *        after a pulse opens its switches.
   */
  explicit Rig(uint8_t capacitors = 2, uint32_t chargeMs = 500,
               uint32_t pulseMs = 100, uint32_t silenceMs = 60000,
               const SolenoidSenseConfig* sense = nullptr,
               const uint8_t* image = nullptr,
               uint16_t imageLength = 0,
               uint32_t probeMs = 0,
               uint32_t probeGapMs = 0,
               uint32_t powerGoodMs = 0,
               uint32_t powerGoodBlankMs = 0)
    : eeprom(image, imageLength),
      config{4, capacitors, chargeMs, pulseMs, silenceMs,
             probeMs, probeGapMs, powerGoodMs, powerGoodBlankMs},
      senseConfig(sense == nullptr ? idleSenseConfig() : *sense),
      bank(port, this->sense, eeprom, config, senseConfig)
  {
  }
};

/**
 * Queues one current sample.
 *
 * @param sense Fake that will hand the sample to the bank.
 * @param index Zero-based channel.
 * @param counts ADC counts.
 * @param sequence Conversion counter. Incremented.
 * @return Nothing.
 */
void pushCounts(FakeSolenoidSense& sense, uint8_t index, uint16_t counts,
                uint16_t* sequence)
{
  sense.push(index, counts, *sequence, false);
  *sequence = static_cast<uint16_t>(*sequence + 1U);
}

/**
 * Queues a one-count seed, a 2 ms rise, and the return to the seed.
 *
 * @param sense Fake that will hand the samples to the bank.
 * @param index Zero-based channel.
 * @param sequence Conversion counter. Incremented.
 * @return Nothing.
 */
void pushDropout(FakeSolenoidSense& sense, uint8_t index, uint16_t* sequence)
{
  pushCounts(sense, index, 100, sequence);
  pushCounts(sense, index, 130, sequence);
  pushCounts(sense, index, 130, sequence);
  pushCounts(sense, index, 130, sequence);
  pushCounts(sense, index, 100, sequence);
}

/**
 * Checks one recorded edge.
 *
 * @param port Fake that recorded the edge.
 * @param at Position in the change list.
 * @param kind Which switch moved.
 * @param index Channel or capacitor. 0 for the rail and the tie.
 * @param on New level.
 * @return Nothing.
 */
void expectChange(const FakeSolenoidPort& port, uint8_t at,
                  SolenoidChangeKind kind, uint8_t index, bool on)
{
  TEST_ASSERT_TRUE(at < port.changeCount);
  TEST_ASSERT_TRUE(port.changes[at].kind == kind);
  TEST_ASSERT_EQUAL_UINT8(index, port.changes[at].index);
  TEST_ASSERT_TRUE(port.changes[at].on == on);
}

/**
 * Checks that the pulse switches are off.
 *
 * @param port Fake to read.
 * @return Nothing.
 */
void expectPulseIdle(const FakeSolenoidPort& port)
{
  TEST_ASSERT_FALSE(port.pulseTie);
  TEST_ASSERT_FALSE(port.capacitor[0]);
  TEST_ASSERT_FALSE(port.capacitor[1]);
  TEST_ASSERT_FALSE(port.capacitor[2]);
  for (uint8_t index = 0; index < FakeSolenoidPort::kChannels; ++index)
  {
    TEST_ASSERT_FALSE(port.pulseSelect[index]);
  }
}

/**
 * Checks an Ok view.
 *
 * @param view Result from the bank.
 * @param state Expected wire state.
 * @return Nothing.
 */
void expectOk(SolenoidView view, uint8_t state)
{
  TEST_ASSERT_TRUE(view.access == SolenoidAccess::Ok);
  TEST_ASSERT_EQUAL_UINT8(state, view.state);
}

/**
 * Reports how long a committed hold stays Busy before it is on.
 *
 * @param rig Bank under test.
 * @return Settle plus the under-current window, in milliseconds.
 */
uint32_t proveDelay(const Rig& rig)
{
  return static_cast<uint32_t>(rig.senseConfig.settleMs) +
         rig.senseConfig.underLimitMs;
}

/**
 * Turns one channel on from a fresh rig and returns the time at
 * which the hold is committed. The charge clock starts at 0.
 *
 * @param rig Bank under test.
 * @param index Channel to hold.
 * @return Milliseconds when the pulse has cleaned up.
 */
uint32_t holdChannel(Rig& rig, uint8_t index)
{
  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.bank.setDesired(index, kOn).access ==
                   SolenoidAccess::Busy);
  rig.bank.update(0);
  rig.bank.update(rig.config.chargeMs);
  const uint32_t held = rig.config.chargeMs + rig.config.pulseMs;
  rig.bank.update(held);
  const uint32_t delay = proveDelay(rig);
  if (delay > 0)
  {
    TEST_ASSERT_TRUE(rig.bank.state(index).access == SolenoidAccess::Busy);
    TEST_ASSERT_TRUE(rig.port.hold[index]);
    rig.bank.update(held + delay);
  }
  expectOk(rig.bank.state(index), kOn);
  return held + delay;
}

/**
 * Boots with power-good high and starts channel 0's pulse.
 *
 * @param rig Bank under test. The charge clock starts at 0.
 * @return Milliseconds when the pulse started.
 */
uint32_t startPulse(Rig& rig)
{
  rig.port.powerGood = true;
  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.bank.setDesired(0, kOn).access ==
                   SolenoidAccess::Busy);
  const uint32_t started = rig.config.chargeMs;
  rig.bank.update(started);
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  return started;
}

/**
 * Reads the stored reason for channel 0.
 *
 * @param bank Bank under test.
 * @return Reason byte, or 0 when the channel is clear.
 */
uint8_t faultReason(SolenoidBank& bank)
{
  uint8_t fault[8] = {};
  bank.readFault(fault);
  return fault[0];
}

/**
 * Closes each presence window and its gap. update(origin) has
 * already started channel 0.
 *
 * @param rig Bank under test. probeMs and probeGapMs are the steps.
 * @param origin Time of the update that started the sweep.
 * @return Nothing.
 */
void stepPresence(Rig& rig, uint32_t origin)
{
  uint32_t now = origin;
  for (uint8_t channel = 0; channel < 4; ++channel)
  {
    now += rig.config.probeMs;
    rig.bank.update(now);
    now += rig.config.probeGapMs;
    rig.bank.update(now);
  }
}

}

/**
 * A turn-on waits out the charge time with the capacitors off, then
 * selects them, selects the channel, and fires. The tie drops after
 * the pulse width. The hold stays on. The channel is Busy while the
 * hold pin is already on, and Ok once the pulse switches are off.
 *
 * @return Nothing.
 */
void testTurnOnPulsesThenHolds()
{
  Rig rig;
  rig.bank.update(0);
  rig.port.clearChanges();
  TEST_ASSERT_TRUE(rig.bank.setDesired(0, kOn).access == SolenoidAccess::Busy);

  rig.bank.update(499);
  TEST_ASSERT_EQUAL_UINT8(0, rig.port.changeCount);
  expectPulseIdle(rig.port);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);

  rig.bank.update(500);
  TEST_ASSERT_EQUAL_UINT8(5, rig.port.changeCount);
  expectChange(rig.port, 0, SolenoidChangeKind::Capacitor, 0, true);
  expectChange(rig.port, 1, SolenoidChangeKind::Capacitor, 1, true);
  expectChange(rig.port, 2, SolenoidChangeKind::PulseSelect, 0, true);
  expectChange(rig.port, 3, SolenoidChangeKind::PulseTie, 0, true);
  expectChange(rig.port, 4, SolenoidChangeKind::Hold, 0, true);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);
  TEST_ASSERT_EQUAL_UINT8(4, rig.bank.count());

  rig.port.clearChanges();
  rig.bank.update(599);
  TEST_ASSERT_EQUAL_UINT8(0, rig.port.changeCount);
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.hold[0]);

  rig.bank.update(600);
  TEST_ASSERT_EQUAL_UINT8(4, rig.port.changeCount);
  expectChange(rig.port, 0, SolenoidChangeKind::PulseTie, 0, false);
  expectChange(rig.port, 1, SolenoidChangeKind::PulseSelect, 0, false);
  expectChange(rig.port, 2, SolenoidChangeKind::Capacitor, 0, false);
  expectChange(rig.port, 3, SolenoidChangeKind::Capacitor, 1, false);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);

  rig.bank.update(600 + proveDelay(rig));
  expectOk(rig.bank.state(0), kOn);
  TEST_ASSERT_TRUE(rig.port.holdRail);
}

/**
 * The second channel waits until the first pulse releases the bank,
 * then waits out its own charge time.
 *
 * @return Nothing.
 */
void testSecondChannelWaitsForItsOwnCharge()
{
  Rig rig;
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  rig.bank.setDesired(1, kOn);
  rig.bank.update(500);
  TEST_ASSERT_TRUE(rig.port.pulseSelect[0]);
  TEST_ASSERT_FALSE(rig.port.pulseSelect[1]);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);

  rig.bank.update(600);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);
  rig.bank.update(600 + proveDelay(rig));
  expectOk(rig.bank.state(0), kOn);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  expectPulseIdle(rig.port);

  rig.port.clearChanges();
  rig.bank.update(1099);
  TEST_ASSERT_EQUAL_UINT8(0, rig.port.changeCount);
  TEST_ASSERT_FALSE(rig.port.hold[1]);

  rig.bank.update(1100);
  TEST_ASSERT_TRUE(rig.port.pulseSelect[1]);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  TEST_ASSERT_FALSE(rig.port.pulseSelect[0]);
  TEST_ASSERT_TRUE(rig.port.hold[0]);

  rig.bank.update(1200);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);
  rig.bank.update(1200 + proveDelay(rig));
  expectOk(rig.bank.state(1), kOn);
  expectPulseIdle(rig.port);
}

/**
 * A command that arrives after the bank has already been charging
 * selects the capacitors on that step.
 *
 * @return Nothing.
 */
void testChargeAlreadyElapsedFiresWithoutAnotherWait()
{
  Rig rig;
  rig.bank.update(0);
  rig.bank.update(500);
  rig.port.clearChanges();
  rig.bank.setDesired(0, kOn);
  rig.bank.update(500);
  expectChange(rig.port, 0, SolenoidChangeKind::Capacitor, 0, true);
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
}

/**
 * A later on for a channel that is already holding does not pulse.
 *
 * @return Nothing.
 */
void testSetOnWhileHoldingDoesNotPulse()
{
  Rig rig;
  holdChannel(rig, 0);
  rig.port.clearChanges();
  expectOk(rig.bank.setDesired(0, kOn), kOn);
  rig.bank.update(700);
  TEST_ASSERT_EQUAL_UINT8(0, rig.port.changeCount);
  expectPulseIdle(rig.port);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
}

/**
 * Off during a pulse replies off, then the next update releases the
 * bank and the hold and stamps that release. The next turn-on waits
 * the charge time from the stamp.
 *
 * @return Nothing.
 */
void testSetOffMidPulseReleasesAndStamps()
{
  Rig rig;
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  rig.bank.update(500);
  TEST_ASSERT_TRUE(rig.port.pulseTie);

  expectOk(rig.bank.setDesired(0, kOff), kOff);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_TRUE(rig.port.pulseTie);

  rig.port.clearChanges();
  rig.bank.update(500);
  TEST_ASSERT_EQUAL_UINT8(5, rig.port.changeCount);
  expectChange(rig.port, 0, SolenoidChangeKind::PulseTie, 0, false);
  expectChange(rig.port, 1, SolenoidChangeKind::PulseSelect, 0, false);
  expectChange(rig.port, 2, SolenoidChangeKind::Capacitor, 0, false);
  expectChange(rig.port, 3, SolenoidChangeKind::Capacitor, 1, false);
  expectChange(rig.port, 4, SolenoidChangeKind::Hold, 0, false);

  rig.bank.setDesired(1, kOn);
  rig.port.clearChanges();
  rig.bank.update(999);
  TEST_ASSERT_EQUAL_UINT8(0, rig.port.changeCount);
  rig.bank.update(1000);
  TEST_ASSERT_TRUE(rig.port.pulseSelect[1]);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * Off for a channel that is holding, while another channel is
 * pulsing, drops only that hold.
 *
 * @return Nothing.
 */
void testSetOffOfHoldingChannelDuringAnotherPulse()
{
  Rig rig;
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  rig.bank.update(500);
  rig.bank.update(600);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);
  rig.bank.update(600 + proveDelay(rig));
  expectOk(rig.bank.state(0), kOn);

  rig.bank.setDesired(1, kOn);
  rig.bank.update(1100);
  TEST_ASSERT_TRUE(rig.port.pulseSelect[1]);
  TEST_ASSERT_TRUE(rig.port.hold[0]);

  expectOk(rig.bank.setDesired(0, kOff), kOff);
  rig.port.clearChanges();
  rig.bank.update(1100);
  TEST_ASSERT_EQUAL_UINT8(1, rig.port.changeCount);
  expectChange(rig.port, 0, SolenoidChangeKind::Hold, 0, false);
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  TEST_ASSERT_TRUE(rig.port.pulseSelect[1]);

  rig.bank.update(1200);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);
  rig.bank.update(1200 + proveDelay(rig));
  expectOk(rig.bank.state(1), kOn);
  expectOk(rig.bank.state(0), kOff);
  expectPulseIdle(rig.port);
}

/**
 * No capacitors closes the hold on the next update and leaves the
 * pulse switches off.
 *
 * @return Nothing.
 */
void testNoCapacitorsCloseHoldOnly()
{
  Rig rig(0);
  rig.bank.update(0);
  rig.port.clearChanges();
  TEST_ASSERT_TRUE(rig.bank.setDesired(0, kOn).access == SolenoidAccess::Busy);
  rig.bank.update(0);
  TEST_ASSERT_EQUAL_UINT8(1, rig.port.changeCount);
  expectChange(rig.port, 0, SolenoidChangeKind::Hold, 0, true);
  expectPulseIdle(rig.port);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);
  rig.bank.update(proveDelay(rig));
  expectOk(rig.bank.state(0), kOn);
}

/**
 * Two capacitors never drive the third switch.
 *
 * @return Nothing.
 */
void testThirdCapacitorStaysOff()
{
  Rig rig;
  holdChannel(rig, 0);
  TEST_ASSERT_FALSE(rig.port.capacitor[2]);
  for (uint8_t index = 0; index < rig.port.changeCount; ++index)
  {
    if (rig.port.changes[index].kind == SolenoidChangeKind::Capacitor)
    {
      TEST_ASSERT_TRUE(rig.port.changes[index].index != 2);
    }
  }
}

/**
 * A rejected set does not move the silence deadline.
 *
 * @return Nothing.
 */
void testRejectedSetDoesNotRestartSilence()
{
  Rig rig(2, 500, 100, 1000);
  holdChannel(rig, 0);
  TEST_ASSERT_TRUE(rig.bank.setDesired(0, 2).access == SolenoidAccess::Rejected);
  TEST_ASSERT_TRUE(rig.bank.setDesired(4, kOn).access == SolenoidAccess::Rejected);
  rig.bank.update(999);
  expectOk(rig.bank.state(0), kOn);
  rig.bank.update(1000);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * A state read does not move the silence deadline.
 *
 * @return Nothing.
 */
void testReadDoesNotRestartSilence()
{
  Rig rig(2, 500, 100, 1000);
  holdChannel(rig, 0);
  expectOk(rig.bank.state(0), kOn);
  rig.bank.update(999);
  expectOk(rig.bank.state(0), kOn);
  rig.bank.update(1000);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * An accepted set moves the silence deadline, including on for a
 * channel that is already holding.
 *
 * @return Nothing.
 */
void testAcceptedSetRestartsSilence()
{
  Rig rig(2, 500, 100, 1000);
  holdChannel(rig, 0);
  expectOk(rig.bank.setDesired(0, kOn), kOn);
  rig.bank.update(700);
  rig.bank.update(1000);
  expectOk(rig.bank.state(0), kOn);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  rig.bank.update(1699);
  expectOk(rig.bank.state(0), kOn);
  rig.bank.update(1700);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * Silence during a pulse releases the bank and the hold.
 *
 * @return Nothing.
 */
void testSilenceAbortsAPulse()
{
  Rig rig(2, 500, 5000, 800);
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  rig.bank.update(0);
  rig.bank.update(500);
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.hold[0]);

  rig.bank.update(800);
  expectPulseIdle(rig.port);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectOk(rig.bank.state(0), kOff);
}

/**
 * The charge wait and the silence window both use unsigned time.
 *
 * @return Nothing.
 */
void testTimesWrap()
{
  const uint32_t boot = 0xFFFFFE00UL;
  Rig rig(2, 0x200, 0x10, 0x300);
  rig.bank.update(boot);
  rig.bank.setDesired(0, kOn);
  rig.bank.update(boot);
  rig.bank.update(0xFFFFFFFFUL);
  expectPulseIdle(rig.port);
  TEST_ASSERT_FALSE(rig.port.hold[0]);

  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.hold[0]);

  rig.bank.update(0x0F);
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  rig.bank.update(0x10);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);
  expectPulseIdle(rig.port);
  rig.bank.update(0x10 + proveDelay(rig));
  expectOk(rig.bank.state(0), kOn);
  expectPulseIdle(rig.port);

  rig.bank.update(0xFF);
  expectOk(rig.bank.state(0), kOn);
  rig.bank.update(0x100);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * Off for the channel that is pulsing lets the queued channel run
 * after the charge time, and the first channel stays off.
 *
 * @return Nothing.
 */
void testOffOfTheActiveChannelLetsTheNextRun()
{
  Rig rig;
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  rig.bank.setDesired(1, kOn);
  rig.bank.update(500);
  TEST_ASSERT_TRUE(rig.port.pulseSelect[0]);

  expectOk(rig.bank.setDesired(0, kOff), kOff);
  rig.bank.update(500);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectPulseIdle(rig.port);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);

  rig.bank.update(999);
  TEST_ASSERT_FALSE(rig.port.pulseSelect[1]);
  rig.bank.update(1000);
  TEST_ASSERT_TRUE(rig.port.pulseSelect[1]);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  rig.bank.update(1100);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);
  rig.bank.update(1100 + proveDelay(rig));
  expectOk(rig.bank.state(1), kOn);
  expectOk(rig.bank.state(0), kOff);
}

/**
 * With no command, the rail comes on and every channel stays off
 * across the silence window.
 *
 * @return Nothing.
 */
void testBootSilenceLeavesHoldsOff()
{
  Rig rig(2, 500, 100, 1000);
  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  expectPulseIdle(rig.port);
  for (uint8_t index = 0; index < 4; ++index)
  {
    TEST_ASSERT_FALSE(rig.port.hold[index]);
    expectOk(rig.bank.state(index), kOff);
  }
  rig.bank.update(1000);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * A channel that is already holding keeps reporting on while a
 * later channel is still pulsing.
 *
 * @return Nothing.
 */
void testQuietChannelReportsItsHoldDuringAPulse()
{
  Rig rig;
  rig.bank.update(0);
  rig.bank.setDesired(1, kOn);
  rig.bank.update(500);
  rig.bank.update(600);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);
  rig.bank.update(600 + proveDelay(rig));
  expectOk(rig.bank.state(1), kOn);

  rig.bank.setDesired(0, kOn);
  rig.bank.update(1100);
  TEST_ASSERT_TRUE(rig.port.pulseSelect[0]);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);
  expectOk(rig.bank.state(1), kOn);
  expectOk(rig.bank.state(2), kOff);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  TEST_ASSERT_EQUAL_UINT8(4, rig.bank.count());
}

/**
 * A dropout on the step that closes the hold opens that hold again
 * and reports fault.
 *
 * @return Nothing.
 */
void testFaultDropsTheHold()
{
  SolenoidSenseConfig sense = fastSenseConfig();
  Rig rig(0, 500, 100, 60000, &sense);
  rig.bank.update(0);
  rig.port.clearChanges();
  TEST_ASSERT_TRUE(rig.bank.setDesired(0, kOn).access == SolenoidAccess::Busy);
  uint16_t sequence = 0;
  pushDropout(rig.sense, 0, &sequence);

  rig.bank.update(0);
  expectOk(rig.bank.state(0), kFault);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_EQUAL_UINT8(2, rig.port.changeCount);
  expectChange(rig.port, 0, SolenoidChangeKind::Hold, 0, true);
  expectChange(rig.port, 1, SolenoidChangeKind::Hold, 0, false);
}

/**
 * A turn-on of a faulted channel does not pulse and does not move
 * the silence deadline of a healthy channel.
 *
 * @return Nothing.
 */
void testSetOnWhileFaultedDoesNotPulseOrRestartSilence()
{
  SolenoidSenseConfig sense = fastSenseConfig();
  Rig rig(0, 500, 100, 1000, &sense);
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  rig.bank.setDesired(1, kOn);
  uint16_t sequence = 0;
  pushDropout(rig.sense, 0, &sequence);
  rig.bank.update(0);
  expectOk(rig.bank.state(0), kFault);
  TEST_ASSERT_FALSE(rig.port.hold[0]);

  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);
  rig.bank.update(proveDelay(rig));
  expectOk(rig.bank.state(1), kOn);
  expectPulseIdle(rig.port);

  expectOk(rig.bank.setDesired(0, kOn), kFault);
  rig.bank.update(999);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  rig.bank.update(1000);
  expectOk(rig.bank.state(1), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[1]);
  expectOk(rig.bank.state(0), kFault);
}

/**
 * Turn-off does not clear a fault.
 *
 * @return Nothing.
 */
void testSetOffWhileFaultedStaysFault()
{
  SolenoidSenseConfig sense = fastSenseConfig();
  Rig rig(0, 500, 100, 60000, &sense);
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  uint16_t sequence = 0;
  pushDropout(rig.sense, 0, &sequence);
  rig.bank.update(0);
  expectOk(rig.bank.setDesired(0, kOff), kFault);
  expectOk(rig.bank.state(0), kFault);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * Reset leaves the channel off. The next turn-on closes the hold.
 *
 * @return Nothing.
 */
void testResetThenSetOnPulses()
{
  SolenoidSenseConfig sense = fastSenseConfig();
  Rig rig(0, 500, 100, 60000, &sense);
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  uint16_t sequence = 0;
  pushDropout(rig.sense, 0, &sequence);
  rig.bank.update(0);
  expectOk(rig.bank.state(0), kFault);

  expectOk(rig.bank.reset(0), kOff);
  TEST_ASSERT_TRUE(rig.bank.setDesired(0, kOn).access == SolenoidAccess::Busy);
  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);
  rig.bank.update(proveDelay(rig));
  expectOk(rig.bank.state(0), kOn);
}

/**
 * A reason already stored at boot is not pulsed. Another channel
 * still closes its hold.
 *
 * @return Nothing.
 */
void testStoredFaultIsNotPulsed()
{
  const uint8_t image[] = {
    module_protocol::kSolenoidFaultDropout,
    static_cast<uint8_t>(~module_protocol::kSolenoidFaultDropout)
  };
  Rig rig(0, 500, 100, 60000, nullptr, image, 2);
  rig.bank.update(0);
  expectOk(rig.bank.setDesired(0, kOn), kFault);
  TEST_ASSERT_TRUE(rig.bank.setDesired(1, kOn).access == SolenoidAccess::Busy);
  rig.bank.update(0);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);
  rig.bank.update(proveDelay(rig));
  expectOk(rig.bank.state(1), kOn);
  expectPulseIdle(rig.port);
}

/**
 * Sense settings for a presence probe. 12 counts is the open-coil
 * line and 803 counts is the short line.
 *
 * @return Thresholds copied from the idle watch, with those two
 *         levels set.
 */
SolenoidSenseConfig probeSense()
{
  SolenoidSenseConfig sense = idleSenseConfig();
  sense.disconnectCounts = 12;
  sense.shortCounts = 803;
  return sense;
}

/**
 * A committed hold stays Busy until the prove window has passed.
 *
 * @return Nothing.
 */
void testOnWaitsOutTheProveWindow()
{
  Rig rig(0);
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);

  const uint32_t prove = proveDelay(rig);
  rig.bank.update(prove - 1U);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);
  rig.bank.update(prove);
  expectOk(rig.bank.state(0), kOn);
}

/**
 * The startup probe leaves a coil that draws current off, and it
 * does not fire the pulse switches.
 *
 * @return Nothing.
 */
void testProbePresentCoilEndsOff()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.sense.watched[0]);
  TEST_ASSERT_FALSE(rig.port.pulseSelect[0]);
  TEST_ASSERT_FALSE(rig.port.pulseTie);

  uint16_t sequence = 0;
  pushCounts(rig.sense, 0, 200, &sequence);
  rig.bank.update(20);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_TRUE(rig.bank.state(1).access == SolenoidAccess::Busy);
  expectPulseIdle(rig.port);
}

/**
 * A missing sample at the end of the window is present.
 *
 * @return Nothing.
 */
void testProbeWithoutASampleIsPresent()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.bank.update(0);
  rig.bank.update(20);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * An open coil is disconnected, the reason stays clear, and the
 * stored pair stays blank. It is still disconnected after the
 * silence window.
 *
 * @return Nothing.
 */
void testProbeOpenCoilIsDisconnected()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.bank.update(0);
  uint16_t sequence = 0;
  pushCounts(rig.sense, 0, 12, &sequence);
  rig.bank.update(20);

  expectOk(rig.bank.state(0), module_protocol::kSolenoidStateDisconnected);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(0, fault[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[1]);
  TEST_ASSERT_FALSE(rig.port.hold[0]);

  rig.bank.update(15UL * 60UL * 1000UL);
  expectOk(rig.bank.state(0), module_protocol::kSolenoidStateDisconnected);
}

/**
 * A current between the two floors is present, not under-current.
 *
 * @return Nothing.
 */
void testProbeMidBandIsPresent()
{
  SolenoidSenseConfig sense = probeSense();
  sense.underCounts = 116;
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.bank.update(0);
  uint16_t sequence = 0;
  pushCounts(rig.sense, 0, 50, &sequence);
  rig.bank.update(20);
  expectOk(rig.bank.state(0), kOff);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(0, fault[0]);
}

/**
 * A short sample opens the hold on that pass and latches short.
 *
 * @return Nothing.
 */
void testProbeShortOpensEarly()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.bank.update(0);
  uint16_t sequence = 0;
  pushCounts(rig.sense, 0, 803, &sequence);
  rig.bank.update(5);

  expectOk(rig.bank.state(0), kFault);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultShort, fault[0]);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_FALSE(rig.port.hold[1]);
  TEST_ASSERT_TRUE(rig.port.holdRail);
}

/**
 * A turn-on during the sweep is kept, and the pulse waits until
 * the sweep has finished and the charge time has elapsed.
 *
 * @return Nothing.
 */
void testSetDuringSweepPulsesAfterIt()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.bank.update(0);
  TEST_ASSERT_TRUE(rig.bank.setDesired(0, kOn).access == SolenoidAccess::Busy);

  stepPresence(rig, 0);
  TEST_ASSERT_FALSE(rig.port.pulseTie);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.bank.state(0).access == SolenoidAccess::Busy);

  rig.bank.update(499);
  TEST_ASSERT_FALSE(rig.port.pulseTie);
  rig.bank.update(500);
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
}

/**
 * A stored fault is not energized. The next clear channel is.
 *
 * @return Nothing.
 */
void testProbeSkipsALatchedFault()
{
  SolenoidSenseConfig sense = probeSense();
  const uint8_t image[] = {
    module_protocol::kSolenoidFaultDropout,
    static_cast<uint8_t>(~module_protocol::kSolenoidFaultDropout)
  };
  Rig rig(2, 500, 100, 60000, &sense, image, 2, 20, 5, 1000);
  rig.bank.update(0);
  expectOk(rig.bank.state(0), kFault);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultDropout, fault[0]);
}

/**
 * Power-good still low at 999 ms leaves the channels clear. At
 * 1 s they latch no-power, the rail is driven low, and the pair
 * is stored. They are not disconnected.
 *
 * @return Nothing.
 */
void testNoPowerAfterOneSecond()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.port.powerGood = false;
  rig.bank.update(0);
  rig.bank.update(999);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  for (uint8_t index = 0; index < 4; ++index)
  {
    TEST_ASSERT_FALSE(rig.port.hold[index]);
    TEST_ASSERT_TRUE(rig.bank.state(index).access == SolenoidAccess::Busy);
  }

  rig.bank.update(1000);
  TEST_ASSERT_FALSE(rig.port.holdRail);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  for (uint8_t index = 0; index < 4; ++index)
  {
    expectOk(rig.bank.state(index), kFault);
    TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultNoPower,
                            fault[index * 2U]);
    TEST_ASSERT_FALSE(rig.port.hold[index]);
  }

  for (uint8_t step = 0; step < 16; ++step)
  {
    rig.bank.update(1001U + step);
  }
  const uint8_t stored = module_protocol::kSolenoidFaultNoPower;
  for (uint8_t index = 0; index < 4; ++index)
  {
    TEST_ASSERT_EQUAL_UINT8(stored, rig.eeprom.bytes[index * 2U]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~stored),
                            rig.eeprom.bytes[index * 2U + 1U]);
    expectOk(rig.bank.state(index), kFault);
  }
}

/**
 * Power-good rising starts the probe. A later fall is power-lost
 * on that pass, and the low current is not an open coil.
 *
 * @return Nothing.
 */
void testPowerGoodRiseThenFall()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.port.powerGood = false;
  rig.bank.update(0);
  rig.bank.update(499);
  TEST_ASSERT_FALSE(rig.port.hold[0]);

  rig.port.powerGood = true;
  rig.bank.update(500);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.port.holdRail);

  rig.port.powerGood = false;
  rig.bank.update(501);
  TEST_ASSERT_FALSE(rig.port.holdRail);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  for (uint8_t index = 0; index < 4; ++index)
  {
    expectOk(rig.bank.state(index), kFault);
    TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultPowerLost,
                            fault[index * 2U]);
  }
}

/**
 * Power-good low for the whole pulse, and high again inside the
 * blank, leaves the channel clear. The pulse finishes and the hold
 * stays. The rail stays on.
 *
 * @return Nothing.
 */
void testPulsePowerGoodDipRecovers()
{
  Rig rig(2, 500, 100, 60000, nullptr, nullptr, 0, 0, 0, 1000, 20);
  const uint32_t started = startPulse(rig);
  rig.port.powerGood = false;
  rig.bank.update(started + rig.config.pulseMs - 1U);
  TEST_ASSERT_EQUAL_UINT8(0, faultReason(rig.bank));
  TEST_ASSERT_TRUE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  TEST_ASSERT_TRUE(rig.port.hold[0]);

  const uint32_t ended = started + rig.config.pulseMs;
  rig.bank.update(ended);
  TEST_ASSERT_FALSE(rig.port.pulseTie);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  TEST_ASSERT_EQUAL_UINT8(0, faultReason(rig.bank));

  rig.port.powerGood = true;
  rig.bank.update(ended + rig.config.powerGoodBlankMs - 1U);
  TEST_ASSERT_EQUAL_UINT8(0, faultReason(rig.bank));
  TEST_ASSERT_TRUE(rig.port.holdRail);
  TEST_ASSERT_TRUE(rig.port.hold[0]);

  rig.bank.update(ended + rig.config.powerGoodBlankMs + proveDelay(rig));
  expectOk(rig.bank.state(0), kOn);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  expectPulseIdle(rig.port);
}

/**
 * Power-good that stays low through the blank stores power-lost.
 * The rail is driven low and the hold opens.
 *
 * @return Nothing.
 */
void testPulsePowerGoodDipThatStaysLow()
{
  Rig rig(2, 500, 100, 60000, nullptr, nullptr, 0, 0, 0, 1000, 20);
  const uint32_t started = startPulse(rig);
  rig.port.powerGood = false;
  const uint32_t ended = started + rig.config.pulseMs;
  rig.bank.update(ended);
  TEST_ASSERT_EQUAL_UINT8(0, faultReason(rig.bank));
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  expectPulseIdle(rig.port);

  rig.bank.update(ended + rig.config.powerGoodBlankMs - 1U);
  TEST_ASSERT_EQUAL_UINT8(0, faultReason(rig.bank));
  TEST_ASSERT_TRUE(rig.port.holdRail);

  rig.bank.update(ended + rig.config.powerGoodBlankMs);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultPowerLost,
                          faultReason(rig.bank));
  TEST_ASSERT_FALSE(rig.port.holdRail);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectPulseIdle(rig.port);
  expectOk(rig.bank.state(0), kFault);
}

/**
 * A blank of 0 stores power-lost during the pulse. The capacitors,
 * the tie, the pulse switch, and the hold open on that pass, and
 * they stay open.
 *
 * @return Nothing.
 */
void testPowerFaultDuringPulseOpensThePulse()
{
  Rig rig(2, 500, 100, 60000, nullptr, nullptr, 0, 0, 0, 1000, 0);
  const uint32_t started = startPulse(rig);
  rig.port.powerGood = false;
  rig.bank.update(started + 1U);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultPowerLost,
                          faultReason(rig.bank));
  TEST_ASSERT_FALSE(rig.port.holdRail);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectPulseIdle(rig.port);
  expectOk(rig.bank.state(0), kFault);

  rig.bank.update(started + 50U);
  TEST_ASSERT_FALSE(rig.port.holdRail);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectPulseIdle(rig.port);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultPowerLost,
                          faultReason(rig.bank));
}

/**
 * A power-good fall while holding, after the blank, stores
 * power-lost on that pass. The hold opens and the rail goes low.
 *
 * @return Nothing.
 */
void testHoldingPowerGoodFallAfterTheBlank()
{
  Rig rig(2, 500, 100, 60000, nullptr, nullptr, 0, 0, 0, 1000, 20);
  const uint32_t started = startPulse(rig);
  const uint32_t ended = started + rig.config.pulseMs;
  rig.bank.update(ended);
  const uint32_t quiet = ended + rig.config.powerGoodBlankMs + proveDelay(rig);
  rig.bank.update(quiet);
  expectOk(rig.bank.state(0), kOn);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  TEST_ASSERT_EQUAL_UINT8(0, faultReason(rig.bank));

  rig.port.powerGood = false;
  rig.bank.update(quiet + 1U);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultPowerLost,
                          faultReason(rig.bank));
  TEST_ASSERT_FALSE(rig.port.holdRail);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectOk(rig.bank.state(0), kFault);
}

/**
 * A power-good fault restored from EEPROM leaves the rail off and
 * reports fault before a sweep.
 *
 * @return Nothing.
 */
void testStoredPowerFaultLeavesTheRailOff()
{
  uint8_t image[8];
  const uint8_t stored = module_protocol::kSolenoidFaultNoPower;
  for (uint8_t index = 0; index < 4; ++index)
  {
    image[index * 2U] = stored;
    image[index * 2U + 1U] = static_cast<uint8_t>(~stored);
  }
  Rig rig(2, 500, 100, 60000, nullptr, image, 8, 20, 5, 1000);
  expectOk(rig.bank.state(0), kFault);
  rig.bank.update(0);
  TEST_ASSERT_FALSE(rig.port.holdRail);
  for (uint8_t index = 0; index < 4; ++index)
  {
    expectOk(rig.bank.state(index), kFault);
    TEST_ASSERT_FALSE(rig.port.hold[index]);
  }
}

/**
 * Reset of one power fault leaves the rail off. Reset of the last
 * one turns it on. While the rail is held off, a low power-good
 * pin does not change the reason. A fresh enable that never sees
 * power-good is no-power again. A rise and a fall is power-lost.
 *
 * @return Nothing.
 */
void testPowerFaultResetRestoresTheRail()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.port.powerGood = false;
  rig.bank.update(0);
  rig.bank.update(1000);
  TEST_ASSERT_FALSE(rig.port.holdRail);

  expectOk(rig.bank.reset(0), kOff);
  rig.bank.update(1000);
  TEST_ASSERT_FALSE(rig.port.holdRail);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(0, fault[0]);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultNoPower, fault[2]);

  for (uint8_t index = 1; index < 4; ++index)
  {
    expectOk(rig.bank.reset(index), kOff);
  }
  rig.bank.update(1000);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  rig.bank.readFault(fault);
  for (uint8_t index = 0; index < 4; ++index)
  {
    TEST_ASSERT_EQUAL_UINT8(0, fault[index * 2U]);
  }

  rig.bank.update(1999);
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(0, fault[0]);
  rig.bank.update(2000);
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultNoPower, fault[0]);
  TEST_ASSERT_FALSE(rig.port.holdRail);

  for (uint8_t index = 0; index < 4; ++index)
  {
    rig.bank.reset(index);
  }
  rig.port.powerGood = true;
  rig.bank.update(2000);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  rig.port.powerGood = false;
  rig.bank.update(2001);
  TEST_ASSERT_FALSE(rig.port.holdRail);
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultPowerLost, fault[0]);
  rig.bank.update(3000);
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultPowerLost, fault[0]);
}

/**
 * A check waits while a hold is on, then runs once every output is
 * off. A second request during that sweep does not restart it.
 * A later check clears an open coil when current is present.
 *
 * @return Nothing.
 */
void testCheckWaitsAndCanClearDisconnected()
{
  SolenoidSenseConfig sense = probeSense();
  sense.settleMs = 0;
  sense.underLimitMs = 0;
  Rig rig(0, 500, 100, 60000, &sense);

  uint16_t sequence = 0;
  pushCounts(rig.sense, 0, 0, &sequence);
  rig.bank.update(0);
  expectOk(rig.bank.state(0), module_protocol::kSolenoidStateDisconnected);

  rig.bank.setDesired(1, kOn);
  rig.bank.update(0);
  expectOk(rig.bank.state(1), kOn);
  TEST_ASSERT_TRUE(rig.bank.requestCheck() == SolenoidAccess::Busy);
  rig.bank.update(1);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  TEST_ASSERT_TRUE(rig.bank.requestCheck() == SolenoidAccess::Busy);

  expectOk(rig.bank.setDesired(1, kOff), kOff);
  rig.bank.update(1);
  TEST_ASSERT_FALSE(rig.port.hold[1]);
  pushCounts(rig.sense, 0, 200, &sequence);
  rig.bank.update(2);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_TRUE(rig.bank.requestCheck() == SolenoidAccess::Ok);
}

/**
 * A second check while a sweep is already moving does not start
 * again at channel 0.
 *
 * @return Nothing.
 */
void testSecondCheckDoesNotRestart()
{
  SolenoidSenseConfig sense = probeSense();
  Rig rig(2, 500, 100, 60000, &sense, nullptr, 0, 20, 5, 1000);
  rig.bank.update(0);
  stepPresence(rig, 0);

  TEST_ASSERT_TRUE(rig.bank.requestCheck() == SolenoidAccess::Busy);
  rig.bank.update(100);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.bank.requestCheck() == SolenoidAccess::Busy);

  rig.bank.update(120);
  rig.bank.update(125);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  TEST_ASSERT_TRUE(rig.bank.requestCheck() == SolenoidAccess::Busy);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
}

/**
 * Zeros for 30 ms open the coil without a stored reason. A level
 * between the floors latches under-current. Set while disconnected
 * does not pulse and does not move another channel's silence.
 *
 * @return Nothing.
 */
void testHoldDisconnectAndUnderBands()
{
  SolenoidSenseConfig sense = fastSenseConfig();
  sense.disconnectCounts = 12;
  sense.underCounts = 116;
  sense.settleMs = 0;
  sense.underLimitMs = 30;
  sense.sampleUs = 1000;
  Rig rig(0, 500, 100, 1000, &sense);
  rig.bank.update(0);
  rig.bank.setDesired(0, kOn);
  rig.bank.setDesired(1, kOn);

  uint16_t sequence = 0;
  for (uint8_t sample = 0; sample < 31; ++sample)
  {
    pushCounts(rig.sense, 0, 0, &sequence);
  }
  rig.bank.update(0);
  expectOk(rig.bank.state(0), module_protocol::kSolenoidStateDisconnected);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[1]);

  rig.bank.update(0);
  rig.bank.update(30);
  expectOk(rig.bank.state(1), kOn);

  expectOk(rig.bank.setDesired(0, kOn),
           module_protocol::kSolenoidStateDisconnected);
  TEST_ASSERT_FALSE(rig.port.pulseSelect[0]);
  rig.bank.update(999);
  TEST_ASSERT_TRUE(rig.port.hold[1]);
  rig.bank.update(1000);
  TEST_ASSERT_FALSE(rig.port.hold[1]);
  expectOk(rig.bank.state(0), module_protocol::kSolenoidStateDisconnected);

  expectOk(rig.bank.reset(0), kOff);
  rig.bank.setDesired(0, kOn);
  sequence = 0;
  for (uint8_t sample = 0; sample < 31; ++sample)
  {
    pushCounts(rig.sense, 0, 50, &sequence);
  }
  rig.bank.update(1000);
  expectOk(rig.bank.state(0), kFault);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(module_protocol::kSolenoidFaultUndercurrent,
                          fault[0]);
}

/**
 * A blank channel answers off while other channels still hold a
 * stored power fault. Turn-on does not stick and does not move the
 * silence window of a hold that starts after the last fault is
 * cleared. EEPROM stays as loaded.
 *
 * @return Nothing.
 */
void testClearChannelAnswersOffWhilePowerFaultRemains()
{
  uint8_t image[8];
  image[0] = 0xFF;
  image[1] = 0xFF;
  const uint8_t stored = module_protocol::kSolenoidFaultPowerLost;
  for (uint8_t index = 1; index < 4; ++index)
  {
    image[index * 2U] = stored;
    image[index * 2U + 1U] = static_cast<uint8_t>(~stored);
  }
  Rig rig(0, 500, 100, 1000, nullptr, image, 8, 0, 0, 1000);

  expectOk(rig.bank.state(0), kOff);
  uint8_t fault[8] = {};
  rig.bank.readFault(fault);
  TEST_ASSERT_EQUAL_UINT8(0, fault[0]);
  for (uint8_t index = 1; index < 4; ++index)
  {
    expectOk(rig.bank.state(index), kFault);
    TEST_ASSERT_EQUAL_UINT8(stored, fault[index * 2U]);
  }

  rig.bank.update(0);
  rig.bank.update(5000);
  expectOk(rig.bank.state(0), kOff);
  expectOk(rig.bank.state(1), kFault);
  TEST_ASSERT_FALSE(rig.port.holdRail);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectPulseIdle(rig.port);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[1]);
  TEST_ASSERT_EQUAL_UINT8(stored, rig.eeprom.bytes[2]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(~stored), rig.eeprom.bytes[3]);

  expectOk(rig.bank.setDesired(0, kOn), kOff);
  expectOk(rig.bank.setDesired(0, kOff), kOff);
  rig.bank.update(5000);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, rig.eeprom.bytes[0]);

  for (uint8_t index = 1; index < 4; ++index)
  {
    expectOk(rig.bank.reset(index), kOff);
  }
  rig.bank.update(5000);
  TEST_ASSERT_TRUE(rig.port.holdRail);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
  expectPulseIdle(rig.port);

  rig.bank.setDesired(0, kOn);
  rig.bank.update(5000);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  rig.bank.update(5999);
  TEST_ASSERT_TRUE(rig.port.hold[0]);
  rig.bank.update(6000);
  expectOk(rig.bank.state(0), kOff);
  TEST_ASSERT_FALSE(rig.port.hold[0]);
}

/**
 * Runs the solenoid-bank cases.
 *
 * @return Nothing.
 */
void runSolenoidTests()
{
  RUN_TEST(testTurnOnPulsesThenHolds);
  RUN_TEST(testSecondChannelWaitsForItsOwnCharge);
  RUN_TEST(testChargeAlreadyElapsedFiresWithoutAnotherWait);
  RUN_TEST(testSetOnWhileHoldingDoesNotPulse);
  RUN_TEST(testSetOffMidPulseReleasesAndStamps);
  RUN_TEST(testSetOffOfHoldingChannelDuringAnotherPulse);
  RUN_TEST(testNoCapacitorsCloseHoldOnly);
  RUN_TEST(testThirdCapacitorStaysOff);
  RUN_TEST(testRejectedSetDoesNotRestartSilence);
  RUN_TEST(testReadDoesNotRestartSilence);
  RUN_TEST(testAcceptedSetRestartsSilence);
  RUN_TEST(testSilenceAbortsAPulse);
  RUN_TEST(testTimesWrap);
  RUN_TEST(testOffOfTheActiveChannelLetsTheNextRun);
  RUN_TEST(testBootSilenceLeavesHoldsOff);
  RUN_TEST(testQuietChannelReportsItsHoldDuringAPulse);
  RUN_TEST(testFaultDropsTheHold);
  RUN_TEST(testSetOnWhileFaultedDoesNotPulseOrRestartSilence);
  RUN_TEST(testSetOffWhileFaultedStaysFault);
  RUN_TEST(testResetThenSetOnPulses);
  RUN_TEST(testStoredFaultIsNotPulsed);
  RUN_TEST(testOnWaitsOutTheProveWindow);
  RUN_TEST(testProbePresentCoilEndsOff);
  RUN_TEST(testProbeWithoutASampleIsPresent);
  RUN_TEST(testProbeOpenCoilIsDisconnected);
  RUN_TEST(testProbeMidBandIsPresent);
  RUN_TEST(testProbeShortOpensEarly);
  RUN_TEST(testSetDuringSweepPulsesAfterIt);
  RUN_TEST(testProbeSkipsALatchedFault);
  RUN_TEST(testNoPowerAfterOneSecond);
  RUN_TEST(testPowerGoodRiseThenFall);
  RUN_TEST(testPulsePowerGoodDipRecovers);
  RUN_TEST(testPulsePowerGoodDipThatStaysLow);
  RUN_TEST(testPowerFaultDuringPulseOpensThePulse);
  RUN_TEST(testHoldingPowerGoodFallAfterTheBlank);
  RUN_TEST(testStoredPowerFaultLeavesTheRailOff);
  RUN_TEST(testPowerFaultResetRestoresTheRail);
  RUN_TEST(testCheckWaitsAndCanClearDisconnected);
  RUN_TEST(testSecondCheckDoesNotRestart);
  RUN_TEST(testHoldDisconnectAndUnderBands);
  RUN_TEST(testClearChannelAnswersOffWhilePowerFaultRemains);
}
