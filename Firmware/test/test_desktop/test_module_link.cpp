#include <unity.h>

#include "ModuleLink.h"
#include "ModuleProtocol.h"
#include "SolenoidBank.h"
#include "fakes/FakeEeprom.h"
#include "fakes/FakeModuleSlavePort.h"
#include "fakes/FakeSolenoidPort.h"
#include "fakes/FakeSolenoidSense.h"

namespace
{

constexpr uint16_t kTestType = module_protocol::kTypeSolenoidModule;
constexpr uint16_t kTestFirmwareVersion = 1;

/**
 * Settings for the bank the link tests share. The sequence tests
 * use their own shorter windows.
 *
 * @param channelCount Channels the bank reports.
 * @return That many channels, two capacitors, 500 ms charge, 100 ms
 *         pulse, and a 15 minute silence window.
 */
SolenoidConfig solenoidConfigForLink(uint8_t channelCount = 4)
{
  SolenoidConfig config = {};
  config.channelCount = channelCount;
  config.capacitorCount = 2;
  config.chargeMs = 500;
  config.pulseMs = 100;
  config.commandSilenceMs = 15UL * 60UL * 1000UL;
  config.probeMs = 0;
  config.probeGapMs = 0;
  config.powerGoodMs = 0;
  return config;
}

/**
 * Sense settings that do not trip unless a test pushes samples.
 *
 * @return Counts and times for an idle watch.
 */
SolenoidSenseConfig idleSenseConfig()
{
  SolenoidSenseConfig config;
  config.sampleUs = 104;
  config.settleMs = 0;
  config.bumpCounts = 23;
  config.bumpMinMs = 2;
  config.bumpMaxMs = 8;
  config.releaseCounts = 12;
  config.shortCounts = 803;
  config.shortLimitMs = 30;
  config.underCounts = 40;
  config.underLimitMs = 0;
  config.baselineShift = 8;
  config.seedSamples = 8;
  config.disconnectCounts = 0;
  return config;
}

/**
 * One link, the slave fake, and the bank the link commands.
 */
struct Board
{
  FakeModuleSlavePort port;
  FakeSolenoidPort outputs;
  FakeSolenoidSense sense;
  FakeEeprom eeprom;
  SolenoidBank bank;
  ModuleLink link;

  /**
   * Builds a link with the given identity fields.
   *
   * @param typeId Type id supplied to the link.
   * @param firmwareVersion Firmware version supplied to the link.
   * @param image EEPROM prefix, or nullptr for a blank image.
   * @param imageLength Bytes to copy from image.
   * @param channelCount Channels the bank reports.
   */
  explicit Board(uint16_t typeId = kTestType,
                 uint16_t firmwareVersion = kTestFirmwareVersion,
                 const uint8_t* image = nullptr,
                 uint16_t imageLength = 0,
                 uint8_t channelCount = 4)
    : eeprom(image, imageLength),
      bank(outputs, sense, eeprom, solenoidConfigForLink(channelCount),
           idleSenseConfig()),
      link(port, bank, typeId, firmwareVersion)
  {
  }
};

/**
 * Builds one request frame, including its CRC.
 *
 * @param command Command byte.
 * @param payload Payload bytes, or nullptr when payloadLen is 0.
 * @param payloadLen Payload length.
 * @param out Destination. Must hold payloadLen + 3 bytes.
 * @return On-wire size, including the CRC byte.
 */
size_t buildFrame(uint8_t command, const uint8_t* payload, uint8_t payloadLen,
                  uint8_t* out)
{
  const uint8_t lengthField = static_cast<uint8_t>(2 + payloadLen);
  out[0] = lengthField;
  out[1] = command;
  for (uint8_t index = 0; index < payloadLen; ++index)
  {
    out[2 + index] = payload[index];
  }
  out[lengthField] = module_protocol::crc8Smbus(out, lengthField);
  return static_cast<size_t>(lengthField) + 1U;
}

/**
 * Delivers one CRC-valid command through the fake port.
 *
 * @param port Fake whose handler receives the frame.
 * @param command Command byte.
 * @param payload Payload bytes, or nullptr when payloadLen is 0.
 * @param payloadLen Payload length.
 * @return Nothing.
 */
void writeCommand(FakeModuleSlavePort& port, uint8_t command,
                  const uint8_t* payload, uint8_t payloadLen)
{
  uint8_t frame[module_protocol::kMaxFrameBytes] = {};
  const size_t size = buildFrame(command, payload, payloadLen, frame);
  port.deliver(frame, size);
}

/**
 * Checks a 19-byte padded reply against status and payload.
 *
 * @param port Fake that received setReply.
 * @param status Expected status byte.
 * @param payload Expected payload, or nullptr when payloadLen is 0.
 * @param payloadLen Expected payload length.
 * @return Nothing.
 */
void expectReply(const FakeModuleSlavePort& port, uint8_t status,
                 const uint8_t* payload, uint8_t payloadLen)
{
  uint8_t expected[module_protocol::kMaxFrameBytes];
  for (uint8_t index = 0; index < module_protocol::kMaxFrameBytes; ++index)
  {
    expected[index] = 0xFF;
  }
  const uint8_t lengthField = static_cast<uint8_t>(2 + payloadLen);
  expected[0] = lengthField;
  expected[1] = status;
  for (uint8_t index = 0; index < payloadLen; ++index)
  {
    expected[2 + index] = payload[index];
  }
  expected[lengthField] = module_protocol::crc8Smbus(expected, lengthField);
  TEST_ASSERT_EQUAL(module_protocol::kMaxFrameBytes, port.replyLength);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, port.reply,
                                module_protocol::kMaxFrameBytes);
}

/**
 * Fills an identity payload from the values passed to the link.
 *
 * @param typeId Type id supplied at construction.
 * @param firmwareVersion Firmware version supplied at construction.
 * @param out Destination. Must hold kIdentityPayloadLen bytes.
 * @return Nothing.
 */
void fillIdentity(uint16_t typeId, uint16_t firmwareVersion, uint8_t* out)
{
  out[0] = static_cast<uint8_t>(typeId >> 8);
  out[1] = static_cast<uint8_t>(typeId & 0xFF);
  out[2] = module_protocol::kProtocolVersion;
  out[3] = static_cast<uint8_t>(firmwareVersion >> 8);
  out[4] = static_cast<uint8_t>(firmwareVersion & 0xFF);
}

}

/**
 * Unity setup hook. Each test builds its own link.
 *
 * @return Nothing.
 */
void setUp()
{
}

/**
 * Unity teardown hook.
 *
 * @return Nothing.
 */
void tearDown()
{
}

/**
 * CRC-8/SMBus of the ASCII bytes 123456789 is 0xF4.
 *
 * @return Nothing.
 */
void testCrc8SmbusCheckValue()
{
  const uint8_t message[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  TEST_ASSERT_EQUAL_HEX8(0xF4, module_protocol::crc8Smbus(message, 9));
}

/**
 * MOD high at boot leaves the slave disabled.
 *
 * @return Nothing.
 */
void testBootWithModHighLeavesSlaveDisabled()
{
  Board board;

  board.link.update(false);

  TEST_ASSERT_FALSE(board.port.enabled);
  TEST_ASSERT_EQUAL(0, board.port.enableCount);
  TEST_ASSERT_EQUAL(0, board.port.disableCount);
  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);
}

/**
 * MOD low enables 0x0A once. MOD high before assignment disables it.
 * A later low enables 0x0A again.
 *
 * @return Nothing.
 */
void testModLowEnablesUnconfiguredAddressAndModHighDisables()
{
  Board board;

  board.link.update(true);
  board.link.update(true);

  TEST_ASSERT_TRUE(board.port.enabled);
  TEST_ASSERT_EQUAL(1, board.port.enableCount);
  TEST_ASSERT_EQUAL(module_protocol::kUnconfiguredAddress,
                    board.port.lastEnabledAddress);
  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);

  board.link.update(false);
  board.link.update(false);

  TEST_ASSERT_FALSE(board.port.enabled);
  TEST_ASSERT_EQUAL(1, board.port.disableCount);
  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);

  board.link.update(true);

  TEST_ASSERT_TRUE(board.port.enabled);
  TEST_ASSERT_EQUAL(2, board.port.enableCount);
  TEST_ASSERT_EQUAL(module_protocol::kUnconfiguredAddress,
                    board.port.lastEnabledAddress);
}

/**
 * PING returns the worked frame 02 00 2A, then 0xFF through byte 19.
 *
 * @return Nothing.
 */
void testPingReplyMatchesWorkedFrame()
{
  Board board;
  board.link.update(true);

  writeCommand(board.port, module_protocol::kCmdPing, nullptr, 0);

  expectReply(board.port, module_protocol::kStatusOk, nullptr, 0);
  const uint8_t worked[] = {0x02, 0x00, 0x2A};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(worked, board.port.reply, 3);
  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);
}

/**
 * GET_IDENTITY for this solenoid, protocol 1, and firmware 1 is the
 * worked frame 07 00 01 00 01 00 01 1D.
 *
 * @return Nothing.
 */
void testIdentityReportsSolenoidModule()
{
  Board board;
  board.link.update(true);

  writeCommand(board.port, module_protocol::kCmdGetIdentity, nullptr, 0);

  const uint8_t worked[] = {
    0x07, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x1D};
  TEST_ASSERT_EQUAL_HEX8(0x1D, module_protocol::crc8Smbus(worked, 7));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(worked, board.port.reply, 8);
  expectReply(board.port, module_protocol::kStatusOk, worked + 2,
              module_protocol::kIdentityPayloadLen);
}

/**
 * A type and firmware version other than the product defaults are
 * what GET_IDENTITY returns.
 *
 * @return Nothing.
 */
void testSuppliedFirmwareVersion()
{
  const uint16_t typeId = 0x00AB;
  const uint16_t firmwareVersion = 0x1234;
  Board board(typeId, firmwareVersion);
  board.link.update(true);

  writeCommand(board.port, module_protocol::kCmdGetIdentity, nullptr, 0);

  uint8_t identity[module_protocol::kIdentityPayloadLen];
  fillIdentity(typeId, firmwareVersion, identity);
  expectReply(board.port, module_protocol::kStatusOk, identity,
              module_protocol::kIdentityPayloadLen);
}

/**
 * SET_ADDRESS commits only while listening, and MOD high keeps it.
 * A write before the slave is enabled does not commit. The slot-1
 * request is 03 03 10 F2.
 *
 * @return Nothing.
 */
void testSetAddressCommitsAndSurvivesModHigh()
{
  Board board;
  const uint8_t assigned = 0x10;
  const uint8_t later = 0x11;
  uint8_t request[4] = {};
  const size_t requestSize =
      buildFrame(module_protocol::kCmdSetAddress, &assigned, 1, request);
  const uint8_t worked[] = {0x03, 0x03, 0x10, 0xF2};
  TEST_ASSERT_EQUAL(4, requestSize);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(worked, request, 4);

  writeCommand(board.port, module_protocol::kCmdSetAddress, &assigned, 1);
  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);

  board.link.update(true);
  writeCommand(board.port, module_protocol::kCmdSetAddress, &assigned, 1);

  TEST_ASSERT_EQUAL(1, board.port.setAddressCount);
  TEST_ASSERT_EQUAL(assigned, board.port.lastSetAddress);
  TEST_ASSERT_EQUAL(0, board.port.setReplyCount);
  TEST_ASSERT_TRUE(board.port.enabled);

  board.link.update(false);

  TEST_ASSERT_TRUE(board.port.enabled);
  TEST_ASSERT_EQUAL(0, board.port.disableCount);
  TEST_ASSERT_EQUAL(assigned, board.port.lastSetAddress);

  writeCommand(board.port, module_protocol::kCmdSetAddress, &later, 1);
  TEST_ASSERT_EQUAL(assigned, board.port.lastSetAddress);
  TEST_ASSERT_EQUAL(1, board.port.setAddressCount);

  writeCommand(board.port, module_protocol::kCmdPing, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, nullptr, 0);
}

/**
 * 0x6F is the top assignable address and commits with no reply.
 *
 * @return Nothing.
 */
void testSetAddressAcceptsTopOfRange()
{
  Board board;
  board.link.update(true);
  const uint8_t top = module_protocol::kMaxAssignedAddress;

  writeCommand(board.port, module_protocol::kCmdSetAddress, &top, 1);

  TEST_ASSERT_EQUAL(1, board.port.setAddressCount);
  TEST_ASSERT_EQUAL(top, board.port.lastSetAddress);
  TEST_ASSERT_EQUAL(0, board.port.setReplyCount);
  TEST_ASSERT_TRUE(board.port.enabled);
}

/**
 * A bad CRC or an address outside 0x10..0x6F leaves the slave at 0x0A.
 *
 * @return Nothing.
 */
void testSetAddressRejectsBadCrcAndIllegalAddresses()
{
  Board board;
  board.link.update(true);

  uint8_t frame[8] = {};
  const uint8_t assigned = 0x10;
  const size_t size = buildFrame(module_protocol::kCmdSetAddress, &assigned, 1,
                                 frame);
  frame[size - 1] ^= 0xFF;
  board.port.deliver(frame, size);

  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);
  TEST_ASSERT_EQUAL(module_protocol::kUnconfiguredAddress,
                    board.port.lastEnabledAddress);
  expectReply(board.port, module_protocol::kStatusBadCrc, nullptr, 0);

  const uint8_t repliesBeforeIllegal = board.port.setReplyCount;
  const uint8_t illegal[] = {0x00, 0x0A, 0x70};
  for (uint8_t index = 0; index < 3; ++index)
  {
    writeCommand(board.port, module_protocol::kCmdSetAddress, &illegal[index],
                 1);
  }
  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);
  TEST_ASSERT_EQUAL(repliesBeforeIllegal, board.port.setReplyCount);
  TEST_ASSERT_TRUE(board.port.enabled);
  TEST_ASSERT_EQUAL(module_protocol::kUnconfiguredAddress,
                    board.port.lastEnabledAddress);

  writeCommand(board.port, module_protocol::kCmdPing, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, nullptr, 0);
}

/**
 * Commands this board does not implement are unknown. A short frame,
 * a mismatched length, a bad CRC, a PING with a payload, and an empty
 * SET_ADDRESS are rejected. Echo stays unknown.
 *
 * @return Nothing.
 */
void testUnknownCommandAndMalformedFrames()
{
  Board board;
  board.link.update(true);

  const uint8_t echoByte = 0x5A;
  writeCommand(board.port, module_protocol::kCmdEcho, &echoByte, 1);
  expectReply(board.port, module_protocol::kStatusUnknownCmd, nullptr, 0);
  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);

  board.port.deliver(nullptr, 0);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  const uint8_t truncated[] = {0x02, 0x01};
  board.port.deliver(truncated, sizeof(truncated));
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  uint8_t ping[8] = {};
  const size_t pingSize = buildFrame(module_protocol::kCmdPing, nullptr, 0,
                                     ping);
  ping[pingSize] = 0x00;
  board.port.deliver(ping, pingSize + 1U);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  ping[2] ^= 0xFF;
  board.port.deliver(ping, pingSize);
  expectReply(board.port, module_protocol::kStatusBadCrc, nullptr, 0);

  const uint8_t extra = 0x01;
  writeCommand(board.port, module_protocol::kCmdPing, &extra, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  writeCommand(board.port, module_protocol::kCmdSetAddress, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);
  TEST_ASSERT_EQUAL(0, board.port.setAddressCount);
  TEST_ASSERT_EQUAL(module_protocol::kUnconfiguredAddress,
                    board.port.lastEnabledAddress);
}

/**
 * MOD low, PING, SET_ADDRESS 0x10, MOD high, PING, then GET_IDENTITY.
 *
 * @return Nothing.
 */
void testEnumerationSequence()
{
  Board board;
  const uint8_t assigned = 0x10;

  board.link.update(true);
  writeCommand(board.port, module_protocol::kCmdPing, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, nullptr, 0);

  writeCommand(board.port, module_protocol::kCmdSetAddress, &assigned, 1);
  board.link.update(false);

  TEST_ASSERT_EQUAL(assigned, board.port.lastSetAddress);
  TEST_ASSERT_TRUE(board.port.enabled);
  TEST_ASSERT_EQUAL(0, board.port.disableCount);
  TEST_ASSERT_EQUAL(1, board.port.enableCount);

  writeCommand(board.port, module_protocol::kCmdPing, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, nullptr, 0);

  writeCommand(board.port, module_protocol::kCmdGetIdentity, nullptr, 0);
  const uint8_t worked[] = {
    0x07, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x1D};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(worked, board.port.reply, 8);
}

/**
 * Count, state, and set use the bank. A bad index or level does not
 * change the channel that is already turning on.
 *
 * @return Nothing.
 */
void testSolenoidFramesAndRejects()
{
  Board board;
  board.link.update(true);

  const uint8_t count[] = {4};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCount, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, count, 1);

  const uint8_t index = 0;
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &index, 1);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);

  const uint8_t setOn[] = {0, module_protocol::kSolenoidStateOn};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, setOn, 2);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);

  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &index, 1);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);

  const uint8_t extra = 0x00;
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCount, &extra, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  const uint8_t two[] = {0, 0};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, two, 2);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  const uint8_t missing = 4;
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &missing, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  writeCommand(board.port, module_protocol::kCmdSetSolenoid, &index, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  const uint8_t badLevel[] = {0, 2};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, badLevel, 2);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  const uint8_t badIndex[] = {4, module_protocol::kSolenoidStateOn};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, badIndex, 2);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &index, 1);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);
}

/**
 * Count stays available during a pulse. A quiet channel reports off.
 * After the pulse the channel reports on, and set off reports off
 * before the hold pin drops.
 *
 * @return Nothing.
 */
void testSolenoidCountWhilePulsing()
{
  Board board;
  board.bank.update(0);

  const uint8_t setOn[] = {0, module_protocol::kSolenoidStateOn};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, setOn, 2);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);

  board.bank.update(0);
  board.bank.update(500);
  TEST_ASSERT_TRUE(board.outputs.pulseTie);
  TEST_ASSERT_TRUE(board.outputs.hold[0]);
  TEST_ASSERT_FALSE(board.outputs.pulseSelect[1]);

  const uint8_t count[] = {4};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCount, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, count, 1);

  const uint8_t index = 0;
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &index, 1);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);

  const uint8_t quiet = 1;
  const uint8_t quietOff[] = {1, module_protocol::kSolenoidStateOff};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &quiet, 1);
  expectReply(board.port, module_protocol::kStatusOk, quietOff, 2);

  board.bank.update(600);
  TEST_ASSERT_FALSE(board.outputs.pulseTie);
  TEST_ASSERT_TRUE(board.outputs.hold[0]);
  const uint8_t on[] = {0, module_protocol::kSolenoidStateOn};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, on, 2);

  const uint8_t setOff[] = {0, module_protocol::kSolenoidStateOff};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, setOff, 2);
  const uint8_t off[] = {0, module_protocol::kSolenoidStateOff};
  expectReply(board.port, module_protocol::kStatusOk, off, 2);
  TEST_ASSERT_TRUE(board.outputs.hold[0]);

  board.bank.update(600);
  TEST_ASSERT_FALSE(board.outputs.hold[0]);
}

/**
 * A clear bank lists one empty record per channel.
 *
 * @return Nothing.
 */
void testGetFaultWhenClear()
{
  Board board;
  board.link.update(true);

  const uint8_t fault[] = {0, 0, 0, 1, 0, 2, 0, 3};
  writeCommand(board.port, module_protocol::kCmdGetFault, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, fault, 8);
}

/**
 * A stored dropout is reported, a turn-on stays off, and reset
 * clears the RAM reason. A bad reset is refused.
 *
 * @return Nothing.
 */
void testFaultFramesAndReset()
{
  const uint8_t image[] = {
    0xFF, 0xFF,
    module_protocol::kSolenoidFaultDropout,
    static_cast<uint8_t>(~module_protocol::kSolenoidFaultDropout)
  };
  Board board(kTestType, kTestFirmwareVersion, image, 4);
  board.link.update(true);

  const uint8_t fault[] = {
    0, 0,
    module_protocol::kSolenoidFaultDropout, 1,
    0, 2,
    0, 3
  };
  writeCommand(board.port, module_protocol::kCmdGetFault, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, fault, 8);

  const uint8_t index = 1;
  const uint8_t faulted[] = {1, module_protocol::kSolenoidStateFault};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, faulted, 2);

  const uint8_t setOn[] = {1, module_protocol::kSolenoidStateOn};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, setOn, 2);
  expectReply(board.port, module_protocol::kStatusOk, faulted, 2);
  TEST_ASSERT_FALSE(board.outputs.hold[1]);

  const uint8_t setOff[] = {1, module_protocol::kSolenoidStateOff};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, setOff, 2);
  expectReply(board.port, module_protocol::kStatusOk, faulted, 2);

  const uint8_t off[] = {1, module_protocol::kSolenoidStateOff};
  writeCommand(board.port, module_protocol::kCmdResetSolenoid, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, off, 2);

  const uint8_t cleared[] = {0, 0, 0, 1, 0, 2, 0, 3};
  writeCommand(board.port, module_protocol::kCmdGetFault, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, cleared, 8);

  const uint8_t missing = 4;
  writeCommand(board.port, module_protocol::kCmdResetSolenoid, &missing, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  writeCommand(board.port, module_protocol::kCmdResetSolenoid, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  const uint8_t two[] = {1, 0};
  writeCommand(board.port, module_protocol::kCmdResetSolenoid, two, 2);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);
}

/**
 * GET_FAULT rejects a payload. A count above the four slots is
 * stored as four, so the fault list still fits.
 *
 * @return Nothing.
 */
void testGetFaultRejectsPayloadAndOversize()
{
  Board board;
  board.link.update(true);

  const uint8_t extra = 0x00;
  writeCommand(board.port, module_protocol::kCmdGetFault, &extra, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  Board wide(kTestType, kTestFirmwareVersion, nullptr, 0, 16);
  wide.link.update(true);
  TEST_ASSERT_EQUAL_UINT8(SolenoidCurrent::kChannelSlots, wide.bank.count());
  const uint8_t fault[] = {0, 0, 0, 1, 0, 2, 0, 3};
  writeCommand(wide.port, module_protocol::kCmdGetFault, nullptr, 0);
  expectReply(wide.port, module_protocol::kStatusOk, fault, 8);
}

/**
 * An empty cycle and an empty totals record answer Ok. A missing
 * index, an extra byte, or a bad index is BadLength for both reads.
 *
 * @return Nothing.
 */
void testCycleAndTotalsFrames()
{
  Board board;
  board.link.update(true);

  const uint8_t index = 0;
  uint8_t none[16] = {};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCycle, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, none, 16);
  writeCommand(board.port, module_protocol::kCmdGetSolenoidTotals, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, none, 16);

  const uint8_t extra[] = {0, 1};
  const uint8_t missing = 4;
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCycle, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCycle, extra, 2);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCycle, &missing, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);
  writeCommand(board.port, module_protocol::kCmdGetSolenoidTotals, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);
  writeCommand(board.port, module_protocol::kCmdGetSolenoidTotals, extra, 2);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);
  writeCommand(board.port, module_protocol::kCmdGetSolenoidTotals, &missing, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);
}

/**
 * Both reads answer during a pulse. They do not move the silence
 * deadline: the hold still opens when that original window ends.
 *
 * @return Nothing.
 */
void testCycleReadDuringPulseDoesNotRestartSilence()
{
  Board board;
  board.link.update(true);
  board.bank.update(0);

  const uint8_t setOn[] = {0, module_protocol::kSolenoidStateOn};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, setOn, 2);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);
  board.bank.update(0);
  board.bank.update(500);
  TEST_ASSERT_TRUE(board.outputs.pulseTie);

  const uint8_t index = 0;
  uint8_t none[16] = {};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCycle, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, none, 16);
  writeCommand(board.port, module_protocol::kCmdGetSolenoidTotals, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, none, 16);
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &index, 1);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);

  board.bank.update(600);
  TEST_ASSERT_TRUE(board.outputs.hold[0]);
  uint8_t live[16] = {};
  live[1] = module_protocol::kSolenoidCycleLive;
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCycle, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, live, 16);
  uint8_t totals[16] = {};
  totals[5] = 1;
  writeCommand(board.port, module_protocol::kCmdGetSolenoidTotals, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, totals, 16);

  board.bank.update(899999);
  TEST_ASSERT_TRUE(board.outputs.hold[0]);
  board.bank.update(900000);
  TEST_ASSERT_FALSE(board.outputs.hold[0]);

  uint8_t closed[16] = {};
  closed[1] = module_protocol::kSolenoidCycleClosed;
  closed[14] = 0x03;
  closed[15] = 0x83;
  writeCommand(board.port, module_protocol::kCmdGetSolenoidCycle, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, closed, 16);
}

/**
 * CHECK_SOLENOIDS with an empty payload is Busy until the sweep
 * finishes, then Ok with an empty payload. A payload is BadLength.
 *
 * @return Nothing.
 */
void testCheckSolenoidsFrame()
{
  Board board;
  board.link.update(true);

  writeCommand(board.port, module_protocol::kCmdCheckSolenoids, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusBusy, nullptr, 0);

  const uint8_t extra = 0;
  writeCommand(board.port, module_protocol::kCmdCheckSolenoids, &extra, 1);
  expectReply(board.port, module_protocol::kStatusBadLength, nullptr, 0);

  board.bank.update(0);
  writeCommand(board.port, module_protocol::kCmdCheckSolenoids, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, nullptr, 0);

  const uint8_t index = 0;
  const uint8_t off[] = {0, module_protocol::kSolenoidStateOff};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &index, 1);
  expectReply(board.port, module_protocol::kStatusOk, off, 2);
}

/**
 * A blank channel answers off on the wire while other channels still
 * store power-lost. Turn-on answers off and leaves the hold open.
 * The fault list still shows none for the blank channel.
 *
 * @return Nothing.
 */
void testClearChannelStateWhilePowerFaultRemains()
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
  Board board(kTestType, kTestFirmwareVersion, image, 8);
  board.link.update(true);

  const uint8_t clear = 0;
  const uint8_t off[] = {0, module_protocol::kSolenoidStateOff};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &clear, 1);
  expectReply(board.port, module_protocol::kStatusOk, off, 2);

  const uint8_t faulted = 1;
  const uint8_t fault[] = {1, module_protocol::kSolenoidStateFault};
  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &faulted, 1);
  expectReply(board.port, module_protocol::kStatusOk, fault, 2);

  const uint8_t setOn[] = {0, module_protocol::kSolenoidStateOn};
  writeCommand(board.port, module_protocol::kCmdSetSolenoid, setOn, 2);
  expectReply(board.port, module_protocol::kStatusOk, off, 2);
  board.bank.update(0);
  TEST_ASSERT_FALSE(board.outputs.holdRail);
  TEST_ASSERT_FALSE(board.outputs.hold[0]);

  writeCommand(board.port, module_protocol::kCmdGetSolenoidState, &clear, 1);
  expectReply(board.port, module_protocol::kStatusOk, off, 2);

  const uint8_t reasons[] = {0, 0, stored, 1, stored, 2, stored, 3};
  writeCommand(board.port, module_protocol::kCmdGetFault, nullptr, 0);
  expectReply(board.port, module_protocol::kStatusOk, reasons, 8);
  TEST_ASSERT_EQUAL_UINT8(0xFF, board.eeprom.bytes[0]);
  TEST_ASSERT_EQUAL_UINT8(0xFF, board.eeprom.bytes[1]);
}

/**
 * Runs the solenoid-bank cases. Defined in test_solenoid.cpp.
 *
 * @return Nothing.
 */
void runSolenoidTests();

/**
 * Runs the current-watcher cases. Defined in test_solenoid_current.cpp.
 *
 * @return Nothing.
 */
void runSolenoidCurrentTests();

/**
 * Desktop test entry. Runs the link cases, the bank cases, and the
 * current-watcher cases.
 *
 * @return Unity result.
 */
int main()
{
  UNITY_BEGIN();
  RUN_TEST(testCrc8SmbusCheckValue);
  RUN_TEST(testBootWithModHighLeavesSlaveDisabled);
  RUN_TEST(testModLowEnablesUnconfiguredAddressAndModHighDisables);
  RUN_TEST(testPingReplyMatchesWorkedFrame);
  RUN_TEST(testIdentityReportsSolenoidModule);
  RUN_TEST(testSuppliedFirmwareVersion);
  RUN_TEST(testSetAddressCommitsAndSurvivesModHigh);
  RUN_TEST(testSetAddressAcceptsTopOfRange);
  RUN_TEST(testSetAddressRejectsBadCrcAndIllegalAddresses);
  RUN_TEST(testUnknownCommandAndMalformedFrames);
  RUN_TEST(testEnumerationSequence);
  RUN_TEST(testSolenoidFramesAndRejects);
  RUN_TEST(testSolenoidCountWhilePulsing);
  RUN_TEST(testGetFaultWhenClear);
  RUN_TEST(testFaultFramesAndReset);
  RUN_TEST(testGetFaultRejectsPayloadAndOversize);
  RUN_TEST(testCycleAndTotalsFrames);
  RUN_TEST(testCycleReadDuringPulseDoesNotRestartSilence);
  RUN_TEST(testCheckSolenoidsFrame);
  RUN_TEST(testClearChannelStateWhilePowerFaultRemains);
  runSolenoidTests();
  runSolenoidCurrentTests();
  return UNITY_END();
}
