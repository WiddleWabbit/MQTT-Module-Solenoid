#pragma once

#include <stdint.h>

#include "IEeprom.h"
#include "ISolenoidPort.h"
#include "ISolenoidSense.h"
#include "ModuleProtocol.h"
#include "SolenoidCurrent.h"

/**
 * Product settings for the solenoid bank. main owns the values.
 * channelCount is the count reported to the host. capacitorCount is
 * how many of C_S_1 upward are used. 0 closes the hold switch and
 * does not pulse. chargeMs is how long the bank must sit after boot
 * or after a release before the next pulse. The capacitors charge
 * while they are off the bank. pulseMs is how long the pulse tie
 * stays on. commandSilenceMs is how long the holds stay up after
 * the last accepted set. The motherboard resends that set about
 * once a minute while an output should stay on. probeMs is how
 * long one presence check closes the hold. probeGapMs is the
 * pause before the next channel. powerGoodMs is how long the
 * bank waits for power-good after it enables the rail.
 * powerGoodBlankMs is how long a low power-good is ignored after
 * a pulse opens its switches. A non-zero blank also ignores the
 * pulse. Zero stores a low reading on that pass.
 */
struct SolenoidConfig
{
  uint8_t channelCount;
  uint8_t capacitorCount;
  uint32_t chargeMs;
  uint32_t pulseMs;
  uint32_t commandSilenceMs;
  uint32_t probeMs;
  uint32_t probeGapMs;
  uint32_t powerGoodMs;
  uint32_t powerGoodBlankMs;
};

/**
 * Result of a state read or a set. state is a wire state byte when
 * access is Ok.
 */
enum class SolenoidAccess : uint8_t
{
  Ok,
  Busy,
  Rejected
};

/**
 * One solenoid command result.
 */
struct SolenoidView
{
  SolenoidAccess access;
  uint8_t state;
};

/**
 * Four sprinkler channels. A turn-on waits out the charge time, dumps
 * the selected capacitors into one channel, then leaves the hold
 * switch on. Turn-off drops that hold. One pulse runs at a time.
 * The hold rail turns on once power-good can be read. A missing
 * or lost power-good is stored per channel and the rail is driven
 * off until the last of those reasons is reset. A startup sweep
 * closes each hold briefly and classifies an open coil. A latched
 * current fault opens that channel and keeps it off until reset.
 *
 * count, state, setDesired, reset, readFault, readCycle, and
 * readTotals may run from the TWI interrupt. update runs from the
 * main loop with interrupts off. No Arduino types.
 */
class SolenoidBank
{
public:
  static constexpr uint8_t kCapacitorSlots = 3;

  /**
   * Binds the port and copies the settings. The constructor does
   * not touch the pins, because globals run before the chip is ready.
   *
   * @param port Hold rail and the channel, capacitor, and pulse switches.
   * @param sense Current samples. Started by main, not by the bank.
   * @param eeprom Fault image. Two bytes per channel from address 0.
   * @param config Counts and times. Copied. Counts above the board's
   *        switches are clamped.
   * @param senseConfig Current thresholds. Copied into the watcher.
   */
  SolenoidBank(ISolenoidPort& port, ISolenoidSense& sense, IEeprom& eeprom,
               const SolenoidConfig& config,
               const SolenoidSenseConfig& senseConfig);

  /**
   * Copying would share the port without a second owner.
   *
   * @param other Source bank. Unused.
   */
  SolenoidBank(const SolenoidBank& other) = delete;

  /**
   * Assignment would share the port without a second owner.
   *
   * @param other Source bank. Unused.
   * @return Nothing.
   */
  SolenoidBank& operator=(const SolenoidBank& other) = delete;

  /**
   * Services the hold rail and the presence sweep, drops holds that
   * are no longer wanted, and advances at most one pulse. The first
   * call starts the charge clock and the silence window. A pulse
   * waits until the sweep has classified every channel.
   *
   * @param nowMs Milliseconds from the same clock as the last call.
   *        Unsigned wrap is valid.
   * @return Nothing.
   */
  void update(uint32_t nowMs);

  /**
   * Reports the channel count from the settings.
   *
   * @return Channel count, 0..SolenoidCurrent::kChannelSlots.
   */
  uint8_t count() const;

  /**
   * Reports one channel. Fault when a current fault is latched.
   * Disconnected when the coil is open. Off when this channel has no
   * stored reason and any channel holds a power fault. Busy until
   * the sweep has classified it, and Busy again until a committed
   * hold has stayed clear through the prove window. Off when it is
   * not wanted. On when that window has passed. Rejected when the
   * index is outside the count.
   *
   * @param index Zero-based channel.
   * @return Access and, when Ok, the wire state.
   */
  SolenoidView state(uint8_t index) const;

  /**
   * Stores on or off for one channel and restarts the silence window.
   * Off is Ok once the channel has been classified, and Ok while a
   * power fault holds the rail off. On is Busy until the hold has
   * been proved, or Ok when that channel is already proved on. On
   * while any channel holds a power fault answers off and does not
   * store the level or restart the window. A faulted channel answers
   * fault. An open coil answers disconnected. Neither stores the
   * level or restarts the window. A bad index or a level other than
   * off or on is Rejected and does not restart the window.
   *
   * @param index Zero-based channel.
   * @param level kSolenoidStateOff or kSolenoidStateOn.
   * @return Access and, when Ok, the wire state.
   */
  SolenoidView setDesired(uint8_t index, uint8_t level);

  /**
   * Clears one channel's fault and open-coil flag and leaves it off.
   * The pin drops on the next update. The silence window stays
   * where it is. A bad index is Rejected. The reply is off. A later
   * rail restart classifies the channel again.
   *
   * @param index Zero-based channel.
   * @return Access and, when Ok, the wire state.
   */
  SolenoidView reset(uint8_t index);

  /**
   * Writes the GET_FAULT payload. One record per channel.
   *
   * @param dest Destination. Not retained.
   * @return Payload length in bytes.
   */
  uint8_t readFault(uint8_t* dest) const;

  /**
   * Writes the GET_SOLENOID_CYCLE payload for one channel.
   *
   * @param index Zero-based channel.
   * @param dest Destination. Not retained.
   * @return Payload length, or 0 when the index is outside the count.
   */
  uint8_t readCycle(uint8_t index, uint8_t* dest) const;

  /**
   * Writes the GET_SOLENOID_TOTALS payload for one channel.
   *
   * @param index Zero-based channel.
   * @param dest Destination. Not retained.
   * @return Payload length, or 0 when the index is outside the count.
   */
  uint8_t readTotals(uint8_t index, uint8_t* dest) const;

  /**
   * Latches a presence sweep. The first reply is Busy. A later
   * call is Ok once that sweep has finished, including a sweep
   * that was already running. A second call while one is waiting
   * does not start another. Ok has an empty payload.
   *
   * @return Busy while the sweep is still owed, otherwise Ok.
   */
  SolenoidAccess requestCheck();

private:
  enum class Phase : uint8_t
  {
    Idle,
    Pulsing
  };

  enum class SweepPhase : uint8_t
  {
    Idle,
    Energized,
    Gap
  };

  /**
   * Starts the clocks on the first call. An accepted set since the
   * previous call restarts silence. Otherwise a finished window
   * clears every desired bit.
   *
   * @param nowMs Milliseconds from update.
   * @return Nothing.
   */
  void _openClock(uint32_t nowMs);

  /**
   * Turns off holds whose desired bit is clear.
   *
   * @return Nothing.
   */
  void _dropReleasedHolds();

  /**
   * Ends the pulse that is running, or starts the lowest channel
   * that is wanted and not yet holding.
   *
   * @param nowMs Milliseconds from update.
   * @return Nothing.
   */
  void _advance(uint32_t nowMs);

  /**
   * Reports whether the bank has been idle long enough to pulse.
   *
   * @param nowMs Milliseconds from update.
   * @return True when no charge wait remains, or when no capacitors
   *         are in use.
   */
  bool _chargeReady(uint32_t nowMs) const;

  /**
   * Finds the lowest channel that is wanted and not holding.
   *
   * @return Channel index, or -1.
   */
  int8_t _nextChannel() const;

  /**
   * Closes the hold, or connects the capacitors and fires the pulse.
   *
   * @param index Channel to turn on.
   * @param nowMs Milliseconds from update.
   * @return Nothing.
   */
  void _beginPulse(uint8_t index, uint32_t nowMs);

  /**
   * Turns the pulse switches off and stamps the release. keepHold
   * leaves the channel hold on when that channel is still wanted.
   *
   * @param nowMs Milliseconds from update. Becomes the release time.
   * @param keepHold True to leave the hold switch on.
   * @return Nothing.
   */
  void _endPulse(uint32_t nowMs, bool keepHold);

  /**
   * Builds the view for one in-range or rejected index.
   *
   * @param index Zero-based channel.
   * @return Access and, when Ok, the wire state.
   */
  SolenoidView _view(uint8_t index) const;

  /**
   * Clears the desired bit on every faulted or open channel.
   *
   * @return Nothing.
   */
  void _applyFaults();

  /**
   * Enables the rail, waits out power-good, and runs the sweep.
   * A power-good fault drives the rail low and opens holds.
   *
   * @param nowMs Milliseconds from update.
   * @return Nothing.
   */
  void _servicePowerAndSweep(uint32_t nowMs);

  /**
   * Steps the presence sweep. A zero probe and gap finish every
   * channel in this call. A channel that already holds a reason
   * is not energized.
   *
   * @param nowMs Milliseconds from update.
   * @return Nothing.
   */
  void _advanceSweep(uint32_t nowMs);

  /**
   * Starts a sweep at channel 0.
   *
   * @return Nothing.
   */
  void _beginSweep();

  /**
   * Marks the sweep finished. A check that was waiting becomes ready.
   *
   * @return Nothing.
   */
  void _finishSweep();

  /**
   * Drains samples for the probe channel. A short sample is remembered.
   *
   * @return True when any sample was at or above the short level.
   */
  bool _consumeProbeSamples();

  /**
   * Opens the probe switch and records short, disconnected, or present.
   * A window with no sample is present.
   *
   * @param asShort True when a short sample aborted the window.
   * @return Nothing.
   */
  void _closeProbe(bool asShort);

  /**
   * Turns the probe switch off when a sweep is energizing one channel.
   *
   * @return Nothing.
   */
  void _cancelProbePin();

  /**
   * Latches one power-good reason on every channel that is still clear.
   *
   * @param fault kSolenoidFaultNoPower or kSolenoidFaultPowerLost.
   * @return Nothing.
   */
  void _latchPower(uint8_t fault);

  /**
   * Drives the rail low, opens the pulse path and every hold, and
   * completes a waiting check. The stored reason is left as it is.
   *
   * @param nowMs Milliseconds from update. Becomes the release time
   *        when a pulse is still running.
   * @return Nothing.
   */
  void _failPower(uint32_t nowMs);

  /**
   * Reports whether a low power-good is the pulse lifting the rail.
   * A non-zero blank ignores the pulse and the recovery after it.
   * Zero does not.
   *
   * @param nowMs Milliseconds from update.
   * @return True when a low reading must not latch.
   */
  bool _powerGoodIgnored(uint32_t nowMs) const;

  /**
   * Reports whether any channel holds a power-good reason.
   *
   * @return True when the rail must stay off.
   */
  bool _anyPowerFault() const;

  /**
   * Reports whether no channel is wanted, holding, or pulsing.
   *
   * @return True when a command sweep may close holds.
   */
  bool _outputsIdle() const;

  /**
   * Turns the probe channel's converter on after the watcher has
   * applied the hold mask.
   *
   * @return Nothing.
   */
  void _armProbeWatch();

  ISolenoidPort& _port;
  ISolenoidSense& _sense;
  SolenoidCurrent _current;
  uint8_t _channelCount;
  uint8_t _capacitorCount;
  uint32_t _chargeMs;
  uint32_t _pulseMs;
  uint32_t _silenceMs;
  uint32_t _probeMs;
  uint32_t _probeGapMs;
  uint32_t _powerGoodMs;
  uint32_t _powerGoodBlankMs;
  uint16_t _disconnectCounts;
  uint16_t _shortCounts;
  uint8_t _active;
  uint8_t _sweepIndex;
  uint32_t _pulseStartedMs;
  uint32_t _lastReleaseMs;
  uint32_t _silenceAnchor;
  uint32_t _railSinceMs;
  uint32_t _pgBlankAnchor;
  uint32_t _sweepSinceMs;
  uint16_t _probeLastCounts;
  Phase _phase;
  SweepPhase _sweepPhase;
  bool _booted;
  bool _silenceRestarted;
  bool _railOn;
  bool _pgSeen;
  bool _pgBlankArmed;
  bool _sweepActive;
  bool _sweepDone;
  bool _checkWanted;
  bool _checkReady;
  bool _probeSawSample;
  bool _probeSawShort;
  bool _desired[SolenoidCurrent::kChannelSlots];
  bool _holding[SolenoidCurrent::kChannelSlots];
  bool _seen[SolenoidCurrent::kChannelSlots];
};
