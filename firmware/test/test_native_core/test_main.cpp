#include <unity.h>

#include <ArduinoJson.h>

#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "action_dispatcher.h"
#include "app_config.h"
#include "ble_framing.h"
#include "command_builder.h"
#include "file_codec.h"
#include "hid_executor.h"
#include "mode_controller.h"
#include "sak_constants.h"
#include "script_catalog.h"

namespace {

std::string loadVectorsJson() {
  const char* candidates[] = {
      "../tests/vectors/ble_framing_vectors.json",
      "tests/vectors/ble_framing_vectors.json",
  };
  for (const char* path : candidates) {
    std::ifstream ifs(path, std::ios::binary);
    if (ifs.is_open()) {
      std::ostringstream oss;
      oss << ifs.rdbuf();
      return oss.str();
    }
  }
  TEST_FAIL_MESSAGE("Could not locate tests/vectors/ble_framing_vectors.json");
  return "";
}

const JsonDocument& getVectorsDoc() {
  static JsonDocument doc;
  static bool loaded = false;
  if (!loaded) {
    const std::string raw = loadVectorsJson();
    const DeserializationError err = deserializeJson(doc, raw);
    TEST_ASSERT_FALSE_MESSAGE(err.operator bool(), err.c_str());
    loaded = true;
  }
  return doc;
}

uint8_t hexNibble(char ch) {
  if (ch >= '0' && ch <= '9') return static_cast<uint8_t>(ch - '0');
  const char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (lower >= 'a' && lower <= 'f') return static_cast<uint8_t>(10 + (lower - 'a'));
  TEST_FAIL_MESSAGE("Invalid hex character in vector");
  return 0;
}

std::vector<uint8_t> hexToBytes(const std::string& hex) {
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, static_cast<uint32_t>(hex.size() % 2), "Hex string must have even length");
  std::vector<uint8_t> out;
  out.reserve(hex.size() / 2);
  for (size_t i = 0; i < hex.size(); i += 2) {
    out.push_back(static_cast<uint8_t>((hexNibble(hex[i]) << 4) | hexNibble(hex[i + 1])));
  }
  return out;
}

std::string bytesToHex(const std::vector<uint8_t>& bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    out.push_back(kHex[(b >> 4) & 0x0F]);
    out.push_back(kHex[b & 0x0F]);
  }
  return out;
}

FrameErrorCode parseExpectedError(const std::string& code) {
  if (code == "FRAME_MALFORMED") return FrameErrorCode::Malformed;
  if (code == "FRAME_SEQ_ERROR") return FrameErrorCode::SeqError;
  if (code == "FRAME_TOO_LARGE") return FrameErrorCode::TooLarge;
  if (code == "FRAME_TIMEOUT") return FrameErrorCode::Timeout;
  if (code == "NONE" || code.empty()) return FrameErrorCode::None;
  TEST_FAIL_MESSAGE(("Unknown expected error code: " + code).c_str());
  return FrameErrorCode::None;
}

JsonObjectConst findFramingCase(const char* name) {
  const JsonArrayConst arr = getVectorsDoc()["framingCases"].as<JsonArrayConst>();
  for (JsonObjectConst obj : arr) {
    if (std::string(obj["name"].as<const char*>()) == name) {
      return obj;
    }
  }
  TEST_FAIL_MESSAGE((std::string("Missing framingCase vector: ") + name).c_str());
  return JsonObjectConst();
}

JsonObjectConst findDecoderStepCase(const char* name) {
  const JsonArrayConst arr = getVectorsDoc()["decoderStepCases"].as<JsonArrayConst>();
  for (JsonObjectConst obj : arr) {
    if (std::string(obj["name"].as<const char*>()) == name) {
      return obj;
    }
  }
  TEST_FAIL_MESSAGE((std::string("Missing decoderStepCase vector: ") + name).c_str());
  return JsonObjectConst();
}

void runFramingRoundTripVector(const char* caseName) {
  const JsonObjectConst tc = findFramingCase(caseName);
  const uint8_t msgId = tc["msgId"].as<uint8_t>();
  const size_t chunkMaxBytes = tc["chunkMaxBytes"].as<size_t>();
  const size_t maxWireBytes = tc["maxWireBytes"].as<size_t>();
  const std::string payload = tc["payload"].as<std::string>();

  const auto frames = encodeBleFrames(msgId, payload, chunkMaxBytes, maxWireBytes);
  TEST_ASSERT_FALSE_MESSAGE(frames.empty(), "Expected non-empty encoded frames");

  if (!tc["expectedFramesHex"].isNull()) {
    const JsonArrayConst expectedHex = tc["expectedFramesHex"].as<JsonArrayConst>();
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(expectedHex.size()), static_cast<uint32_t>(frames.size()));
    for (size_t i = 0; i < frames.size(); ++i) {
      TEST_ASSERT_LESS_OR_EQUAL_UINT32(static_cast<uint32_t>(chunkMaxBytes), static_cast<uint32_t>(frames[i].size()));
      TEST_ASSERT_EQUAL_STRING(expectedHex[i].as<const char*>(), bytesToHex(frames[i]).c_str());
    }
  }

  if (!tc["expectedChunkCount"].isNull()) {
    TEST_ASSERT_EQUAL_UINT32(tc["expectedChunkCount"].as<uint32_t>(), static_cast<uint32_t>(frames.size()));
  }

  BleFrameDecoder decoder(maxWireBytes, BLE_REASSEMBLY_TIMEOUT_MS);
  std::string decoded;
  FrameErrorCode err = FrameErrorCode::None;
  for (size_t i = 0; i < frames.size(); ++i) {
    const FrameFeedStatus st = decoder.feed(frames[i].data(), frames[i].size(), 1000 + static_cast<uint32_t>(i * 10), decoded, err);
    if (i + 1 < frames.size()) {
      TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Incomplete), static_cast<int>(st));
      TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::None), static_cast<int>(err));
    } else {
      TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Complete), static_cast<int>(st));
      TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::None), static_cast<int>(err));
    }
  }
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(payload.size()), static_cast<uint32_t>(decoded.size()));
  TEST_ASSERT_EQUAL_STRING(payload.c_str(), decoded.c_str());
}

void runDecoderStepVector(const char* caseName) {
  const JsonObjectConst tc = findDecoderStepCase(caseName);
  const size_t maxWireBytes = tc["maxWireBytes"].as<size_t>();
  const uint32_t timeoutMs = tc["timeoutMs"].as<uint32_t>();

  BleFrameDecoder decoder(maxWireBytes, timeoutMs);
  const JsonArrayConst steps = tc["steps"].as<JsonArrayConst>();
  for (JsonObjectConst step : steps) {
    const std::string action = step["action"].as<std::string>();
    if (action == "feed") {
      const uint32_t nowMs = step["nowMs"].as<uint32_t>();
      const std::vector<uint8_t> frame = hexToBytes(step["frameHex"].as<std::string>());
      std::string outMsg;
      FrameErrorCode outErr = FrameErrorCode::None;
      const FrameFeedStatus st = decoder.feed(frame.data(), frame.size(), nowMs, outMsg, outErr);
      const std::string expectStatus = step["expectStatus"].as<std::string>();
      if (expectStatus == "incomplete") {
        TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Incomplete), static_cast<int>(st));
        TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::None), static_cast<int>(outErr));
      } else if (expectStatus == "complete") {
        TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Complete), static_cast<int>(st));
        TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::None), static_cast<int>(outErr));
        TEST_ASSERT_EQUAL_STRING(step["expectPayload"].as<const char*>(), outMsg.c_str());
      } else if (expectStatus == "error") {
        TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Error), static_cast<int>(st));
        const FrameErrorCode expectedErr = parseExpectedError(step["expectError"].as<std::string>());
        TEST_ASSERT_EQUAL_INT(static_cast<int>(expectedErr), static_cast<int>(outErr));
      } else {
        TEST_FAIL_MESSAGE(("Unknown expectStatus: " + expectStatus).c_str());
      }
    } else if (action == "checkTimeout") {
      const uint32_t nowMs = step["nowMs"].as<uint32_t>();
      FrameErrorCode outErr = FrameErrorCode::None;
      const bool timedOut = decoder.checkTimeout(nowMs, outErr);
      const bool expectTimedOut = step["expectTimedOut"].as<bool>();
      TEST_ASSERT_EQUAL(expectTimedOut, timedOut);
      if (expectTimedOut) {
        const FrameErrorCode expectedErr = parseExpectedError(step["expectError"].as<std::string>());
        TEST_ASSERT_EQUAL_INT(static_cast<int>(expectedErr), static_cast<int>(outErr));
      } else {
        TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::None), static_cast<int>(outErr));
      }
    } else if (action == "reset") {
      decoder.reset();
    } else {
      TEST_FAIL_MESSAGE(("Unknown step action: " + action).c_str());
    }
  }
}

class RecordingHidSink : public HidSink {
 public:
  bool isReady() const override { return ready; }
  void writeChar(char c) override { typed.push_back(c); }
  void sendEnter() override { ++enterCount; }
  void sendCombo(uint8_t m1, uint8_t m2, uint8_t key, uint8_t m3 = 0) override {
    combos.push_back({m1, m2, m3, key});
  }
  void releaseAll() override { ++releaseAllCount; }

  struct ComboCall {
    uint8_t m1;
    uint8_t m2;
    uint8_t m3;
    uint8_t key;
  };

  bool ready = true;
  std::string typed;
  uint32_t enterCount = 0;
  uint32_t releaseAllCount = 0;
  std::vector<ComboCall> combos;
};

ActionRequest makeTestLabelRequest(const std::string& label,
                                   uint32_t sessionId = 1,
                                   bool appendEnter = false,
                                   bool allowMultiline = false) {
  ActionRequest req{};
  req.actionId = "type_test_label";
  req.sessionId = sessionId;
  req.origin = TransportOrigin::BleSingleSession;
  req.params.push_back({"label", label});
  req.appendEnter = appendEnter;
  req.allowMultiline = allowMultiline;
  return req;
}

bool pumpMainLoopCommand(SessionCommandQueue& queue,
                         uint32_t activeSessionId,
                         ActionDispatcher& dispatcher,
                         uint32_t nowMs,
                         bool buttonHeld,
                         std::string& outRunId,
                         std::string& outErr) {
  QueuedCommand cmd{};
  if (!queue.popIfActive(activeSessionId, cmd)) {
    return false;
  }
  if (cmd.sessionId != activeSessionId) {
    return false;
  }
  JsonDocument doc;
  const DeserializationError parseErr = deserializeJson(doc, cmd.json);
  TEST_ASSERT_FALSE_MESSAGE(parseErr.operator bool(), parseErr.c_str());
  const std::string cmdName = doc["cmd"] | "";
  if (cmdName == "submit_action") {
    ActionRequest req{};
    req.actionId = doc["params"]["actionId"] | "";
    req.sessionId = cmd.sessionId;
    req.origin = TransportOrigin::BleSingleSession;
    req.params.push_back({"label", doc["params"]["label"] | ""});
    req.appendEnter = doc["params"]["appendEnter"] | false;
    req.allowMultiline = doc["params"]["allowMultiline"] | false;
    return dispatcher.submitAction(req, nowMs, buttonHeld, outRunId, outErr);
  }
  return false;
}

}  // namespace

void setUp(void) {}
void tearDown(void) {}

void test_vector_single_chunk_20b(void) {
  runFramingRoundTripVector("single_chunk_20b");
}

void test_vector_multi_chunk_20b_escaped_json(void) {
  runFramingRoundTripVector("multi_chunk_20b_escaped_json");
}

void test_vector_exact_wire_limit_ok(void) {
  runFramingRoundTripVector("exact_wire_limit_ok");
}

void test_vector_multi_chunk_180b_negotiated_m2(void) {
  runFramingRoundTripVector("multi_chunk_180b_negotiated_m2");
}

void test_vector_wire_limit_exceeded(void) {
  const JsonObjectConst tc = findFramingCase("wire_limit_exceeded");
  const uint8_t msgId = tc["msgId"].as<uint8_t>();
  const size_t chunkMaxBytes = tc["chunkMaxBytes"].as<size_t>();
  const size_t maxWireBytes = tc["maxWireBytes"].as<size_t>();
  const std::string payload = tc["payload"].as<std::string>();

  // Encoder rejects payload exceeding maxWireBytes
  const auto rejected = encodeBleFrames(msgId, payload, chunkMaxBytes, maxWireBytes);
  TEST_ASSERT_TRUE(rejected.empty());

  // Produce oversized chunks with higher limit and feed into decoder bounded at maxWireBytes
  const auto chunks = encodeBleFrames(msgId, payload, chunkMaxBytes, maxWireBytes * 2);
  TEST_ASSERT_EQUAL_UINT32(257, static_cast<uint32_t>(chunks.size()));

  BleFrameDecoder decoder(maxWireBytes, BLE_REASSEMBLY_TIMEOUT_MS);
  std::string outMsg;
  FrameErrorCode outErr = FrameErrorCode::None;
  for (size_t i = 0; i < 256; ++i) {
    const FrameFeedStatus st = decoder.feed(chunks[i].data(), chunks[i].size(), 1000 + static_cast<uint32_t>(i), outMsg, outErr);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Incomplete), static_cast<int>(st));
  }
  const FrameFeedStatus lastStatus = decoder.feed(chunks[256].data(), chunks[256].size(), 2000, outMsg, outErr);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Error), static_cast<int>(lastStatus));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(parseExpectedError(tc["expectDecoderError"].as<std::string>())), static_cast<int>(outErr));

  // Verify decoder cleanly recovered after TooLarge error
  const auto okChunks = encodeBleFrames(12, "{\"ok\":true}", BLE_BASELINE_CHUNK_BYTES, maxWireBytes);
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(okChunks.size()));
  const FrameFeedStatus recoverySt = decoder.feed(okChunks[0].data(), okChunks[0].size(), 2100, outMsg, outErr);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Complete), static_cast<int>(recoverySt));
  TEST_ASSERT_EQUAL_STRING("{\"ok\":true}", outMsg.c_str());
}

void test_vector_missing_chunk_seq_gap(void) {
  runDecoderStepVector("missing_chunk_seq_gap");
}

void test_vector_out_of_order_chunk(void) {
  runDecoderStepVector("out_of_order_chunk");
}

void test_vector_malformed_short_frame(void) {
  runDecoderStepVector("malformed_short_frame");
}

void test_vector_timeout_after_5000ms(void) {
  runDecoderStepVector("timeout_after_5000ms");
}

void test_vector_disconnect_resets_state(void) {
  runDecoderStepVector("disconnect_resets_state");
}

void test_ble_framing_start_mid_message_and_mismatched_msgid(void) {
  BleFrameDecoder decoder(MAX_WIRE_MESSAGE_BYTES_M1, BLE_REASSEMBLY_TIMEOUT_MS);
  std::string outMsg;
  FrameErrorCode outErr = FrameErrorCode::None;

  // Continuation without START on idle decoder -> Malformed
  const uint8_t contIdle[] = {0x01, 0x00, 0x00, 0x00, 'a'};
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Error),
                        static_cast<int>(decoder.feed(contIdle, sizeof(contIdle), 100, outMsg, outErr)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::Malformed), static_cast<int>(outErr));

  // START with nonzero seq -> SeqError
  const uint8_t startBadSeq[] = {0x01, 0x01, 0x01, 0x00, 'a'};
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Error),
                        static_cast<int>(decoder.feed(startBadSeq, sizeof(startBadSeq), 110, outMsg, outErr)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::SeqError), static_cast<int>(outErr));

  // START followed by START mid-message -> Malformed
  const uint8_t startOk[] = {0x02, 0x01, 0x00, 0x00, '{', '"', 'a'};
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Incomplete),
                        static_cast<int>(decoder.feed(startOk, sizeof(startOk), 200, outMsg, outErr)));
  const uint8_t startMid[] = {0x03, 0x03, 0x00, 0x00, '{', '}'};
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Error),
                        static_cast<int>(decoder.feed(startMid, sizeof(startMid), 210, outMsg, outErr)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::Malformed), static_cast<int>(outErr));

  // START followed by mismatched msgId at seq=1 -> SeqError
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Incomplete),
                        static_cast<int>(decoder.feed(startOk, sizeof(startOk), 300, outMsg, outErr)));
  const uint8_t wrongMsgId[] = {0x99, 0x02, 0x01, 0x00, '"', '}'};
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Error),
                        static_cast<int>(decoder.feed(wrongMsgId, sizeof(wrongMsgId), 310, outMsg, outErr)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::SeqError), static_cast<int>(outErr));

  // Encoder guards: chunkMaxBytes <= header size rejected; empty payload fits in 1 frame
  TEST_ASSERT_TRUE(encodeBleFrames(1, "hi", 4, MAX_WIRE_MESSAGE_BYTES_M1).empty());
  const auto emptyFrames = encodeBleFrames(7, "", BLE_BASELINE_CHUNK_BYTES, MAX_WIRE_MESSAGE_BYTES_M1);
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(emptyFrames.size()));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Complete),
                        static_cast<int>(decoder.feed(emptyFrames[0].data(), emptyFrames[0].size(), 400, outMsg, outErr)));
  TEST_ASSERT_EQUAL_STRING("", outMsg.c_str());
}

void test_app_config_defaults_and_clamping(void) {
  const AppConfig def = defaultAppConfig();
  TEST_ASSERT_EQUAL_STRING("ScriptKnife", def.deviceName.c_str());
  TEST_ASSERT_EQUAL_STRING("TDONGLE", def.volumeLabel.c_str());
  TEST_ASSERT_EQUAL_UINT16(8, def.keyDelayMs);
  TEST_ASSERT_EQUAL_UINT16(600, def.shellDelayMs);
  TEST_ASSERT_EQUAL_UINT16(1500, def.uacDelayMs);
  TEST_ASSERT_EQUAL_UINT16(800, def.cmdReadyDelayMs);
  TEST_ASSERT_EQUAL_UINT16(30, def.lineDelayMs);
  TEST_ASSERT_TRUE(def.requireConfirmTap);

  // Negative and below-min clamping, plus empty string fallbacks
  AppConfig low{};
  std::string err;
  const std::string lowJson = R"({
    "deviceName": "   ",
    "volumeLabel": "",
    "keyDelayMs": -5,
    "shellDelayMs": 10,
    "uacDelayMs": 100,
    "cmdReadyDelayMs": 0,
    "lineDelayMs": -10,
    "requireConfirmTap": false
  })";
  TEST_ASSERT_TRUE(parseAppConfigJson(lowJson, low, err));
  TEST_ASSERT_EQUAL_STRING("", err.c_str());
  TEST_ASSERT_EQUAL_STRING("ScriptKnife", low.deviceName.c_str());
  TEST_ASSERT_EQUAL_STRING("TDONGLE", low.volumeLabel.c_str());
  TEST_ASSERT_EQUAL_UINT16(2, low.keyDelayMs);
  TEST_ASSERT_EQUAL_UINT16(100, low.shellDelayMs);
  TEST_ASSERT_EQUAL_UINT16(500, low.uacDelayMs);
  TEST_ASSERT_EQUAL_UINT16(100, low.cmdReadyDelayMs);
  TEST_ASSERT_EQUAL_UINT16(0, low.lineDelayMs);
  TEST_ASSERT_FALSE(low.requireConfirmTap);

  // Above-max clamping including values exceeding uint16_t (e.g. 65536, 99999)
  AppConfig high{};
  const std::string highJson = R"({
    "deviceName": "LabDongle",
    "volumeLabel": "SAK_SD",
    "keyDelayMs": 65536,
    "shellDelayMs": 99999,
    "uacDelayMs": 20000,
    "cmdReadyDelayMs": 70000,
    "lineDelayMs": 501
  })";
  TEST_ASSERT_TRUE(parseAppConfigJson(highJson, high, err));
  TEST_ASSERT_EQUAL_STRING("LabDongle", high.deviceName.c_str());
  TEST_ASSERT_EQUAL_STRING("SAK_SD", high.volumeLabel.c_str());
  TEST_ASSERT_EQUAL_UINT16(100, high.keyDelayMs);
  TEST_ASSERT_EQUAL_UINT16(5000, high.shellDelayMs);
  TEST_ASSERT_EQUAL_UINT16(10000, high.uacDelayMs);
  TEST_ASSERT_EQUAL_UINT16(10000, high.cmdReadyDelayMs);
  TEST_ASSERT_EQUAL_UINT16(500, high.lineDelayMs);
  TEST_ASSERT_TRUE(high.requireConfirmTap);  // omitted field uses default

  // Round-trip serialization
  const std::string serialized = serializeAppConfigJson(high);
  AppConfig roundTrip{};
  TEST_ASSERT_TRUE(parseAppConfigJson(serialized, roundTrip, err));
  TEST_ASSERT_EQUAL_STRING(high.deviceName.c_str(), roundTrip.deviceName.c_str());
  TEST_ASSERT_EQUAL_STRING(high.volumeLabel.c_str(), roundTrip.volumeLabel.c_str());
  TEST_ASSERT_EQUAL_UINT16(high.keyDelayMs, roundTrip.keyDelayMs);
  TEST_ASSERT_EQUAL_UINT16(high.shellDelayMs, roundTrip.shellDelayMs);
  TEST_ASSERT_EQUAL_UINT16(high.uacDelayMs, roundTrip.uacDelayMs);
  TEST_ASSERT_EQUAL_UINT16(high.cmdReadyDelayMs, roundTrip.cmdReadyDelayMs);
  TEST_ASSERT_EQUAL_UINT16(high.lineDelayMs, roundTrip.lineDelayMs);
  TEST_ASSERT_EQUAL(high.requireConfirmTap, roundTrip.requireConfirmTap);

  // Invalid JSON / non-object / invalid field types fall back to defaults and return false
  AppConfig bad = high;
  TEST_ASSERT_FALSE(parseAppConfigJson("{broken", bad, err));
  TEST_ASSERT_FALSE(err.empty());
  TEST_ASSERT_EQUAL_UINT16(8, bad.keyDelayMs);
  TEST_ASSERT_EQUAL_STRING("TDONGLE", bad.volumeLabel.c_str());

  TEST_ASSERT_FALSE(parseAppConfigJson("[1, 2, 3]", bad, err));
  TEST_ASSERT_FALSE(err.empty());

  TEST_ASSERT_FALSE(parseAppConfigJson(R"({"keyDelayMs":"fast"})", bad, err));
  TEST_ASSERT_FALSE(err.empty());
  TEST_ASSERT_EQUAL_UINT16(8, bad.keyDelayMs);
}

void test_ble_tx_pacer_bounds_and_pacing(void) {
  BleTxPacer pacer(BLE_BASELINE_CHUNK_BYTES, MAX_WIRE_MESSAGE_BYTES_M1, BLE_TX_PACING_INTERVAL_MS, BLE_TX_QUEUE_MAX_EVENTS);
  std::vector<uint8_t> chunk;
  TEST_ASSERT_FALSE(pacer.hasPending());
  TEST_ASSERT_FALSE(pacer.popNextChunk(1000, chunk));

  // Oversized message rejected
  const std::string tooBig(MAX_WIRE_MESSAGE_BYTES_M1 + 1, 'x');
  TEST_ASSERT_FALSE(pacer.enqueueResponse(tooBig));
  TEST_ASSERT_FALSE(pacer.enqueueEvent(tooBig));

  // Multi-chunk response (40 bytes -> 3 chunks at 16B payload/chunk)
  const std::string respMsg = R"({"id":1,"ok":true,"data":"0123456789ab"})";
  TEST_ASSERT_TRUE(pacer.enqueueResponse(respMsg));
  TEST_ASSERT_TRUE(pacer.hasPending());

  // Pop chunk 0 at t=1000
  TEST_ASSERT_TRUE(pacer.popNextChunk(1000, chunk));
  TEST_ASSERT_EQUAL_UINT32(20, static_cast<uint32_t>(chunk.size()));

  // Enqueue 6 coalescable events while response is streaming -> max 4 queued, oldest 2 dropped
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e1"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e2"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e3"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e4"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e5"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e6"})"));
  TEST_ASSERT_EQUAL_UINT32(4, static_cast<uint32_t>(pacer.queuedEventCount()));

  // Pacing interval (12 ms) enforced: t=1005 and t=1011 must yield nothing; t=1012 yields chunk 1
  TEST_ASSERT_FALSE(pacer.popNextChunk(1005, chunk));
  TEST_ASSERT_TRUE(chunk.empty());
  TEST_ASSERT_FALSE(pacer.popNextChunk(1011, chunk));
  TEST_ASSERT_TRUE(pacer.popNextChunk(1012, chunk));

  // Decode remaining response chunks and subsequent 4 events (e3..e6)
  BleFrameDecoder rxDecoder(MAX_WIRE_MESSAGE_BYTES_M1, BLE_REASSEMBLY_TIMEOUT_MS);
  // First re-test clean decode of all messages by draining via pacing ticks
  pacer.clearOnDisconnect();
  TEST_ASSERT_FALSE(pacer.hasPending());
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(pacer.queuedEventCount()));
  TEST_ASSERT_FALSE(pacer.popNextChunk(1050, chunk));

  // Enqueue events first, then response: response must preempt queued events before they start
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e1"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e2"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e3"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e4"})"));
  TEST_ASSERT_TRUE(pacer.enqueueEvent(R"({"event":"e5"})"));
  TEST_ASSERT_EQUAL_UINT32(4, static_cast<uint32_t>(pacer.queuedEventCount()));
  TEST_ASSERT_TRUE(pacer.enqueueResponse(respMsg));

  std::vector<std::string> received;
  uint32_t now = 0;
  std::string outMsg;
  FrameErrorCode outErr = FrameErrorCode::None;
  while (pacer.hasPending()) {
    if (pacer.popNextChunk(now, chunk)) {
      const FrameFeedStatus st = rxDecoder.feed(chunk.data(), chunk.size(), now, outMsg, outErr);
      TEST_ASSERT_NOT_EQUAL(static_cast<int>(FrameFeedStatus::Error), static_cast<int>(st));
      if (st == FrameFeedStatus::Complete) {
        received.push_back(outMsg);
      }
    }
    now += 4;
  }

  // Response first, then e2, e3, e4, e5 (e1 dropped)
  TEST_ASSERT_EQUAL_UINT32(5, static_cast<uint32_t>(received.size()));
  TEST_ASSERT_EQUAL_STRING(respMsg.c_str(), received[0].c_str());
  TEST_ASSERT_EQUAL_STRING(R"({"event":"e2"})", received[1].c_str());
  TEST_ASSERT_EQUAL_STRING(R"({"event":"e3"})", received[2].c_str());
  TEST_ASSERT_EQUAL_STRING(R"({"event":"e4"})", received[3].c_str());
  TEST_ASSERT_EQUAL_STRING(R"({"event":"e5"})", received[4].c_str());
}

void test_type_test_label_happy_path_no_enter(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.keyDelayMs = 8;
  ActionDispatcher dispatcher(executor, cfg, 42);

  std::string runId;
  std::string err;
  const ActionRequest req = makeTestLabelRequest("Hello-Dongle-01", 10);
  TEST_ASSERT_TRUE(dispatcher.submitAction(req, 1000, false, runId, err));
  TEST_ASSERT_EQUAL_STRING("", err.c_str());
  TEST_ASSERT_EQUAL_STRING("42-1", runId.c_str());
  TEST_ASSERT_TRUE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_FALSE(dispatcher.currentStatus().includesAutoUac);
  TEST_ASSERT_EQUAL_STRING("Hello-Dongle-01", dispatcher.pendingPreview().c_str());

  // Idle ticks before confirm must emit zero keystrokes.
  ActionEvent ev{};
  TEST_ASSERT_TRUE(dispatcher.tick(1000, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton), static_cast<int>(ev.stage));
  TEST_ASSERT_FALSE(dispatcher.tick(1500, ev));
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, sink.enterCount);

  // Fresh physical press confirms and starts typing.
  TEST_ASSERT_TRUE(dispatcher.updateConfirmButton(true, 1600));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Typing),
                        static_cast<int>(dispatcher.currentStatus().stage));

  bool sawCompleted = false;
  for (uint32_t t = 1600; t <= 2500; t += 8) {
    if (dispatcher.tick(t, ev)) {
      if (ev.stage == ActionStage::HidReportsSent) {
        sawCompleted = true;
        break;
      }
    }
  }
  TEST_ASSERT_TRUE(sawCompleted);
  TEST_ASSERT_EQUAL_STRING("Hello-Dongle-01", sink.typed.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, sink.enterCount);
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(sink.combos.size()));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, sink.releaseAllCount);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::HidReportsSent),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_EQUAL_UINT8(100, dispatcher.currentStatus().percent);
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());

  // Second submission mints a distinct runId.
  std::string runId2;
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Second", 10), 2600, false, runId2, err));
  TEST_ASSERT_EQUAL_STRING("42-2", runId2.c_str());
}

void test_held_button_must_release_before_confirming(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  ActionDispatcher dispatcher(executor, cfg, 7);

  std::string runId;
  std::string err;
  // Button is already held when awaiting_button begins.
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Fresh-Press-Only", 1), 1000, true, runId, err));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton),
                        static_cast<int>(dispatcher.currentStatus().stage));

  ActionEvent ev{};
  // Keeping button held must NOT confirm or type.
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(true, 1050));
  dispatcher.tick(1050, ev);
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(true, 1100));
  dispatcher.tick(1100, ev);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());

  // Releasing button clears the held latch without confirming yet.
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(false, 1150));
  dispatcher.tick(1150, ev);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());

  // Subsequent fresh press (false -> true) confirms and completes typing.
  TEST_ASSERT_TRUE(dispatcher.updateConfirmButton(true, 1200));
  bool done = false;
  for (uint32_t t = 1200; t <= 2200; t += 8) {
    if (dispatcher.tick(t, ev) && ev.stage == ActionStage::HidReportsSent) {
      done = true;
      break;
    }
  }
  TEST_ASSERT_TRUE(done);
  TEST_ASSERT_EQUAL_STRING("Fresh-Press-Only", sink.typed.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, sink.enterCount);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, sink.releaseAllCount);
}

void test_queued_submit_action_discarded_on_disconnect_before_dispatch(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  ActionDispatcher dispatcher(executor, defaultAppConfig(), 1);
  SessionCommandQueue queue;

  const std::string cmdJson =
      R"({"id":1,"cmd":"submit_action","params":{"actionId":"type_test_label","label":"Should-Not-Type"}})";
  TEST_ASSERT_TRUE(queue.enqueue(1, cmdJson));
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(queue.size()));

  // Session 1 disconnects before main loop pops the command.
  queue.discardSession(1);
  dispatcher.onSessionDisconnected(1);
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(queue.size()));

  // Session 2 connects and main loop pumps queue -> nothing dispatched, nothing in AwaitingButton, nothing typed.
  std::string runId;
  std::string err;
  TEST_ASSERT_FALSE(pumpMainLoopCommand(queue, 2, dispatcher, 1000, false, runId, err));
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Idle),
                        static_cast<int>(dispatcher.currentStatus().stage));
  ActionEvent ev{};
  TEST_ASSERT_FALSE(dispatcher.tick(1010, ev));
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());

  // Even if stale sessionId=1 entry was still in queue, popIfActive(2, ...) rejects & discards it while preserving session 2.
  TEST_ASSERT_TRUE(queue.enqueue(1, cmdJson));
  TEST_ASSERT_FALSE(pumpMainLoopCommand(queue, 2, dispatcher, 1100, false, runId, err));
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(queue.size()));
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());

  // Stale session 1 entry ahead of valid session 2 entry discards stale and pops session 2 only.
  TEST_ASSERT_TRUE(queue.enqueue(1, R"({"id":9,"cmd":"submit_action","params":{"actionId":"type_test_label","label":"Stale-1"}})"));
  TEST_ASSERT_TRUE(queue.enqueue(2, R"({"id":10,"cmd":"submit_action","params":{"actionId":"type_test_label","label":"Fresh-2"}})"));
  QueuedCommand popped{};
  TEST_ASSERT_TRUE(queue.popIfActive(2, popped));
  TEST_ASSERT_EQUAL_UINT32(2, popped.sessionId);
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(queue.size()));

  // Queue capacity bound rejects overflow.
  SessionCommandQueue smallQueue(2);
  TEST_ASSERT_TRUE(smallQueue.enqueue(1, "{}"));
  TEST_ASSERT_TRUE(smallQueue.enqueue(1, "{}"));
  TEST_ASSERT_FALSE(smallQueue.enqueue(1, "{}"));
}

void test_type_test_label_rejects_multiline_and_oversize(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  ActionDispatcher dispatcher(executor, defaultAppConfig(), 3);

  std::string runId;
  std::string err;

  // Reject empty label
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("", 1), 100, false, runId, err));
  TEST_ASSERT_FALSE(err.empty());
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());

  // Reject \n and \r and embedded \0
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("a\nb", 1), 100, false, runId, err));
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("a\rb", 1), 100, false, runId, err));
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest(std::string("a\0b", 3), 1), 100, false, runId, err));

  // Reject non-printable ASCII / UTF-8
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("bad\x1f", 1), 100, false, runId, err));
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("bad\x7f", 1), 100, false, runId, err));
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("caf\xc3\xa9", 1), 100, false, runId, err));

  // Reject 65-char label
  const std::string label65(65, 'A');
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest(label65, 1), 100, false, runId, err));

  // Reject appendEnter = true and allowMultiline = true
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("Valid", 1, true, false), 100, false, runId, err));
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("Valid", 1, false, true), 100, false, runId, err));

  // Reject non-M1 / disallowed actions including send_uac_yes
  ActionRequest badAction = makeTestLabelRequest("Valid", 1);
  badAction.actionId = "send_uac_yes";
  TEST_ASSERT_FALSE(dispatcher.submitAction(badAction, 100, false, runId, err));
  badAction.actionId = "run_catalog_script";
  TEST_ASSERT_FALSE(dispatcher.submitAction(badAction, 100, false, runId, err));

  // Reject missing or duplicate label parameter
  ActionRequest missingLabel{};
  missingLabel.actionId = "type_test_label";
  missingLabel.sessionId = 1;
  TEST_ASSERT_FALSE(dispatcher.submitAction(missingLabel, 100, false, runId, err));

  ActionRequest dupLabel = makeTestLabelRequest("Valid", 1);
  dupLabel.params.push_back({"label", "Second"});
  TEST_ASSERT_FALSE(dispatcher.submitAction(dupLabel, 100, false, runId, err));

  // Boundary: exact 64-char printable ASCII label succeeds.
  const std::string label64(64, 'Z');
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest(label64, 1), 200, false, runId, err));
  TEST_ASSERT_TRUE(dispatcher.hasActiveRun());
}

void test_disconnect_during_confirm_and_typing_cancels_no_replay(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.keyDelayMs = 10;
  ActionDispatcher dispatcher(executor, cfg, 9);

  // Part A: Disconnect during AwaitingButton
  std::string runId;
  std::string err;
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Await-Cancel", 1), 1000, false, runId, err));
  ActionEvent ev{};
  TEST_ASSERT_TRUE(dispatcher.tick(1000, ev));

  dispatcher.onSessionDisconnected(1);
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, sink.releaseAllCount);
  TEST_ASSERT_TRUE(dispatcher.tick(1010, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted), static_cast<int>(ev.stage));

  // Subsequent button press or reconnect ticks must not confirm or replay.
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(true, 1050));
  TEST_ASSERT_FALSE(dispatcher.tick(1100, ev));
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());

  // Part B: Disconnect mid-Typing
  const uint32_t releaseBeforeTyping = sink.releaseAllCount;
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Typing-Cancel-Long-Text", 2), 2000, false, runId, err));
  TEST_ASSERT_TRUE(dispatcher.updateConfirmButton(true, 2010));
  // Tick only a few characters (not enough to finish 23 chars at 10ms).
  for (uint32_t t = 2010; t <= 2050; t += 10) {
    dispatcher.tick(t, ev);
  }
  const size_t typedAtDisconnect = sink.typed.size();
  TEST_ASSERT_GREATER_THAN_UINT32(0, static_cast<uint32_t>(typedAtDisconnect));
  TEST_ASSERT_LESS_THAN_UINT32(23, static_cast<uint32_t>(typedAtDisconnect));

  // Unrelated session disconnect must not cancel session 2.
  dispatcher.onSessionDisconnected(99);
  TEST_ASSERT_TRUE(dispatcher.hasActiveRun());

  // Disconnecting owning session 2 immediately calls releaseAll() and cancels remaining chars.
  dispatcher.onSessionDisconnected(2);
  TEST_ASSERT_GREATER_THAN_UINT32(releaseBeforeTyping, sink.releaseAllCount);
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_TRUE(dispatcher.tick(2060, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted), static_cast<int>(ev.stage));

  // Further ticks after reconnect never type remaining chars.
  for (uint32_t t = 2070; t <= 2600; t += 10) {
    TEST_ASSERT_FALSE(dispatcher.tick(t, ev));
  }
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(typedAtDisconnect), static_cast<uint32_t>(sink.typed.size()));
}

void test_single_run_lock_and_physical_abort(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.keyDelayMs = 10;
  ActionDispatcher dispatcher(executor, cfg, 11);

  std::string runId1;
  std::string runId2;
  std::string err;
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Busy-Label-1234567890", 1), 1000, false, runId1, err));

  // Concurrent submit while AwaitingButton must be rejected.
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("Second", 1), 1020, false, runId2, err));
  TEST_ASSERT_FALSE(err.empty());
  TEST_ASSERT_EQUAL_STRING("", runId2.c_str());

  // Confirm and tick mid-typing, verify concurrent submit still rejected.
  TEST_ASSERT_TRUE(dispatcher.updateConfirmButton(true, 1050));
  ActionEvent ev{};
  dispatcher.tick(1050, ev);
  dispatcher.tick(1060, ev);
  TEST_ASSERT_FALSE(dispatcher.submitAction(makeTestLabelRequest("Third", 1), 1065, false, runId2, err));
  const size_t typedBeforeAbort = sink.typed.size();
  TEST_ASSERT_GREATER_THAN_UINT32(0, static_cast<uint32_t>(typedBeforeAbort));
  TEST_ASSERT_LESS_THAN_UINT32(21, static_cast<uint32_t>(typedBeforeAbort));

  // Mismatched runId abort must not abort active run.
  TEST_ASSERT_FALSE(dispatcher.abortRun("11-999", "Wrong id"));
  TEST_ASSERT_TRUE(dispatcher.hasActiveRun());

  // Physical abort (empty runId) immediately aborts and calls releaseAll().
  const uint32_t releaseBeforeAbort = sink.releaseAllCount;
  TEST_ASSERT_TRUE(dispatcher.abortRun("", "Physical button abort"));
  TEST_ASSERT_GREATER_THAN_UINT32(releaseBeforeAbort, sink.releaseAllCount);
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_TRUE(dispatcher.tick(1070, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted), static_cast<int>(ev.stage));
  for (uint32_t t = 1080; t <= 1500; t += 10) {
    TEST_ASSERT_FALSE(dispatcher.tick(t, ev));
  }
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(typedBeforeAbort), static_cast<uint32_t>(sink.typed.size()));

  // 15 s AwaitingButton timeout transitions to Aborted + releaseAll().
  const uint32_t releaseBeforeTimeout = sink.releaseAllCount;
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Timeout-Test", 1), 5000, false, runId2, err));
  TEST_ASSERT_TRUE(dispatcher.tick(5000, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton), static_cast<int>(ev.stage));
  TEST_ASSERT_FALSE(dispatcher.tick(19999, ev));
  TEST_ASSERT_TRUE(dispatcher.hasActiveRun());
  TEST_ASSERT_TRUE(dispatcher.tick(20000, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted), static_cast<int>(ev.stage));
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_GREATER_THAN_UINT32(releaseBeforeTimeout, sink.releaseAllCount);
}

void test_mode_controller_commit_before_publish_and_drain(void) {
  ModeController modeCtrl;
  std::string err;

  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run), static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_FALSE(modeCtrl.isTransitioning());

  // Cannot transition while an action is active.
  TEST_ASSERT_FALSE(modeCtrl.beginTransition(DeviceMode::BleEdit, true, err));
  TEST_ASSERT_FALSE(err.empty());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run), static_cast<int>(modeCtrl.publishedMode()));

  // Enter an MSC callback, then begin transition to BleEdit.
  modeCtrl.enterMscCallback();
  TEST_ASSERT_EQUAL_UINT32(1, modeCtrl.inFlightMscCallbacks());
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::BleEdit, false, err));
  TEST_ASSERT_TRUE(modeCtrl.isTransitioning());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::BleEdit), static_cast<int>(modeCtrl.targetMode()));
  // Published mode MUST stay Run during Transitioning.
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run), static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_FALSE(modeCtrl.canCompleteDrain());
  // Refuses commit(true) until MSC callbacks drain to 0.
  TEST_ASSERT_FALSE(modeCtrl.commitTransition(true));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run), static_cast<int>(modeCtrl.publishedMode()));

  // Drain finishes -> commitTransition(true) publishes BleEdit.
  modeCtrl.exitMscCallback();
  TEST_ASSERT_EQUAL_UINT32(0, modeCtrl.inFlightMscCallbacks());
  TEST_ASSERT_TRUE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_FALSE(modeCtrl.isTransitioning());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::BleEdit), static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_FALSE(modeCtrl.tryEnterMscCallback());

  // BLE disconnect during BleEdit initiates return to Run, published stays BleEdit until commit(true/false).
  TEST_ASSERT_TRUE(modeCtrl.onBleDisconnectedDuringEdit());
  TEST_ASSERT_TRUE(modeCtrl.isTransitioning());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run), static_cast<int>(modeCtrl.targetMode()));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::BleEdit), static_cast<int>(modeCtrl.publishedMode()));
  // Failed remount enters SdFault.
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(false));
  TEST_ASSERT_FALSE(modeCtrl.isTransitioning());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::SdFault), static_cast<int>(modeCtrl.publishedMode()));

  // Recovery SdFault -> Run -> UsbWrite -> safe-eject check -> Run.
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::UsbWrite, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_FALSE(modeCtrl.hostSafeEjected());
  TEST_ASSERT_FALSE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  modeCtrl.onHostSafeEject();
  TEST_ASSERT_TRUE(modeCtrl.hostSafeEjected());
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run), static_cast<int>(modeCtrl.publishedMode()));
}

void test_script_catalog_defaults_and_path_traversal(void) {
  // Extension defaults (autoApproveUac MUST default false).
  const ScriptEntry ps1 = makeDefaultScriptEntry("win-net-diag.ps1", 1200);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(TargetOs::Windows), static_cast<int>(ps1.os));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ExecMode::Drive), static_cast<int>(ps1.mode));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ShellOpenMode::RunDialog), static_cast<int>(ps1.openShell));
  TEST_ASSERT_FALSE(ps1.admin);
  TEST_ASSERT_FALSE(ps1.autoApproveUac);
  TEST_ASSERT_TRUE(ps1.confirmButton);
  TEST_ASSERT_EQUAL_UINT32(1200, ps1.sizeBytes);

  const ScriptEntry sh = makeDefaultScriptEntry("linux-net-diag.sh", 640);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(TargetOs::Linux), static_cast<int>(sh.os));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ExecMode::HidB64), static_cast<int>(sh.mode));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ShellOpenMode::TerminalShortcut), static_cast<int>(sh.openShell));
  TEST_ASSERT_FALSE(sh.autoApproveUac);

  const ScriptEntry txt = makeDefaultScriptEntry("sample-readme.txt", 256);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(TargetOs::Any), static_cast<int>(txt.os));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ExecMode::HidRaw), static_cast<int>(txt.mode));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ShellOpenMode::ActiveWindow), static_cast<int>(txt.openShell));
  TEST_ASSERT_FALSE(txt.autoApproveUac);

  // Supported script extensions (case-insensitive) & rejection of .json / traversal.
  TEST_ASSERT_TRUE(isSupportedScriptFile("win-net-diag.PS1"));
  TEST_ASSERT_TRUE(isSupportedScriptFile("run.bat"));
  TEST_ASSERT_TRUE(isSupportedScriptFile("run.CMD"));
  TEST_ASSERT_TRUE(isSupportedScriptFile("setup.sh"));
  TEST_ASSERT_TRUE(isSupportedScriptFile("note.txt"));
  TEST_ASSERT_FALSE(isSupportedScriptFile("win-net-diag.json"));
  TEST_ASSERT_FALSE(isSupportedScriptFile("../evil.ps1"));
  TEST_ASSERT_FALSE(isSupportedScriptFile(".hidden.ps1"));

  // Safe editable path checks.
  TEST_ASSERT_TRUE(isSafeEditablePath("/config.json"));
  TEST_ASSERT_TRUE(isSafeEditablePath("/scripts/win-net-diag.ps1"));
  TEST_ASSERT_TRUE(isSafeEditablePath("/scripts/win-net-diag.json"));
  TEST_ASSERT_TRUE(isSafeEditablePath("/scripts/README.TXT"));

  TEST_ASSERT_FALSE(isSafeEditablePath(""));
  TEST_ASSERT_FALSE(isSafeEditablePath("../config.json"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/../../x.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("\\scripts\\x.ps1"));
  TEST_ASSERT_TRUE(isSafeEditablePath("/scripts/sub/x.ps1"));
  TEST_ASSERT_TRUE(isSafeEditablePath("/scripts/windows/network/diag/x.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/a/b/c/d/e/too-deep.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/sub/../x.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/sub/.hidden.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/sub//double.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/a\\b.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/.hidden.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/-flag.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/foo..bar.ps1"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/payload.exe"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/x.ps1.tmp"));
  TEST_ASSERT_FALSE(isSafeEditablePath("/.scriptknife-media.json"));

  // Sidecar atomic swap & malformed JSON preservation.
  ScriptEntry entry = makeDefaultScriptEntry("win-net-diag.ps1", 1024);
  std::string err;
  const std::string badSidecar = R"({"name": "Corrupt", "admin": true, )";
  TEST_ASSERT_FALSE(applySidecarJson(entry, badSidecar, err));
  TEST_ASSERT_FALSE(err.empty());
  TEST_ASSERT_FALSE(entry.admin);
  TEST_ASSERT_FALSE(entry.autoApproveUac);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(TargetOs::Windows), static_cast<int>(entry.os));

  // Invalid enum in sidecar must also preserve defaults cleanly (no partial mutation).
  const std::string badEnumSidecar = R"({"name": "Changed", "os": "macos"})";
  TEST_ASSERT_FALSE(applySidecarJson(entry, badEnumSidecar, err));
  TEST_ASSERT_NOT_EQUAL(0, entry.name.compare("Changed"));

  // Valid sidecar overrides fields and parses params cleanly.
  const std::string goodSidecar = R"({
    "name": "Windows Net Diag",
    "description": "Collects IP and DNS status",
    "os": "windows",
    "mode": "drive",
    "openShell": "run_dialog",
    "admin": false,
    "keepOpen": true,
    "confirmButton": true,
    "params": [
      {
        "name": "InterfaceAlias",
        "label": "NIC Name",
        "type": "text",
        "defaultValue": "Ethernet",
        "placeholder": "Ethernet",
        "required": true
      }
    ]
  })";
  TEST_ASSERT_TRUE(applySidecarJson(entry, goodSidecar, err));
  TEST_ASSERT_EQUAL_STRING("Windows Net Diag", entry.name.c_str());
  TEST_ASSERT_FALSE(entry.autoApproveUac);
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(entry.params.size()));
  TEST_ASSERT_EQUAL_STRING("InterfaceAlias", entry.params[0].name.c_str());
  TEST_ASSERT_TRUE(entry.params[0].required);

  // Catalog serialization produces valid JSON array with entry details.
  const std::string catalogJson = serializeCatalogJson({entry});
  JsonDocument catDoc;
  TEST_ASSERT_FALSE(deserializeJson(catDoc, catalogJson).operator bool());
  TEST_ASSERT_TRUE(catDoc.is<JsonArrayConst>());
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(catDoc.as<JsonArrayConst>().size()));
  TEST_ASSERT_EQUAL_STRING("win-net-diag.ps1", catDoc[0]["filename"].as<const char*>());
  TEST_ASSERT_FALSE(catDoc[0]["autoApproveUac"].as<bool>());
}

void test_hid_executor_timing_enter_and_abort(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);

  TEST_ASSERT_FALSE(executor.isActive());
  TEST_ASSERT_EQUAL_UINT8(0, executor.percent());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(HidExecutor::TickResult::Idle),
                        static_cast<int>(executor.tick(100)));

  // Reject multiline/empty without enter.
  TEST_ASSERT_FALSE(executor.startSingleLine("", false, 8, 100));
  TEST_ASSERT_FALSE(executor.startSingleLine("a\nb", false, 8, 100));
  TEST_ASSERT_FALSE(executor.startSingleLine("a\rb", false, 8, 100));

  // Start single line with appendEnter = true and keyDelayMs = 10.
  TEST_ASSERT_TRUE(executor.startSingleLine("AB", true, 10, 1000));
  TEST_ASSERT_TRUE(executor.isActive());
  // Concurrent start must fail.
  TEST_ASSERT_FALSE(executor.startSingleLine("CD", false, 10, 1000));

  TEST_ASSERT_EQUAL_INT(static_cast<int>(HidExecutor::TickResult::Running),
                        static_cast<int>(executor.tick(1000)));
  TEST_ASSERT_EQUAL_STRING("A", sink.typed.c_str());

  // Before 10ms elapsed -> still only "A".
  TEST_ASSERT_EQUAL_INT(static_cast<int>(HidExecutor::TickResult::Running),
                        static_cast<int>(executor.tick(1009)));
  TEST_ASSERT_EQUAL_STRING("A", sink.typed.c_str());

  // At 1010 -> "B".
  TEST_ASSERT_EQUAL_INT(static_cast<int>(HidExecutor::TickResult::Running),
                        static_cast<int>(executor.tick(1010)));
  TEST_ASSERT_EQUAL_STRING("AB", sink.typed.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, sink.enterCount);

  // At 1020 -> sendEnter() + releaseAll() + Completed!
  TEST_ASSERT_EQUAL_INT(static_cast<int>(HidExecutor::TickResult::Completed),
                        static_cast<int>(executor.tick(1020)));
  TEST_ASSERT_EQUAL_UINT32(1, sink.enterCount);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, sink.releaseAllCount);
  TEST_ASSERT_FALSE(executor.isActive());
  TEST_ASSERT_EQUAL_UINT8(100, executor.percent());

  // Abort mid-run immediately stops and calls releaseAll().
  const uint32_t relBefore = sink.releaseAllCount;
  TEST_ASSERT_TRUE(executor.startSingleLine("XYZ", false, 10, 2000));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(HidExecutor::TickResult::Running),
                        static_cast<int>(executor.tick(2000)));
  executor.abort();
  TEST_ASSERT_FALSE(executor.isActive());
  TEST_ASSERT_GREATER_THAN_UINT32(relBefore, sink.releaseAllCount);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(HidExecutor::TickResult::Idle),
                        static_cast<int>(executor.tick(2020)));
  TEST_ASSERT_EQUAL_STRING("ABX", sink.typed.c_str());
}

void test_mode_controller_try_enter_msc_callback_and_drain(void) {
  ModeController modeCtrl;
  std::string err;

  // Run mode accepts MSC callback entry and tracks drain.
  TEST_ASSERT_TRUE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_EQUAL_UINT32(1, modeCtrl.inFlightMscCallbacks());
  TEST_ASSERT_FALSE(modeCtrl.canCompleteDrain());
  modeCtrl.exitMscCallback();
  TEST_ASSERT_EQUAL_UINT32(0, modeCtrl.inFlightMscCallbacks());
  TEST_ASSERT_TRUE(modeCtrl.canCompleteDrain());

  // Transitioning rejects new MSC callbacks without incrementing counter.
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::BleEdit, false, err));
  TEST_ASSERT_FALSE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_EQUAL_UINT32(0, modeCtrl.inFlightMscCallbacks());
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));

  // BleEdit rejects MSC callbacks.
  TEST_ASSERT_FALSE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_EQUAL_UINT32(0, modeCtrl.inFlightMscCallbacks());

  // Return to Run and enter UsbWrite: UsbWrite accepts MSC callbacks and blocks drain until exit.
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::UsbWrite, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_TRUE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_EQUAL_UINT32(1, modeCtrl.inFlightMscCallbacks());
  modeCtrl.onHostSafeEject();
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  TEST_ASSERT_FALSE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_EQUAL_UINT32(1, modeCtrl.inFlightMscCallbacks());
  TEST_ASSERT_FALSE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_FALSE(modeCtrl.commitTransition(true));
  modeCtrl.exitMscCallback();
  TEST_ASSERT_TRUE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run), static_cast<int>(modeCtrl.publishedMode()));

  // SdFault rejects MSC callbacks.
  modeCtrl.setSdFault();
  TEST_ASSERT_FALSE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_EQUAL_UINT32(0, modeCtrl.inFlightMscCallbacks());
}

void test_confirm_button_rejects_already_expired_run_before_tick(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  ActionDispatcher dispatcher(executor, defaultAppConfig(), 15);

  std::string runId;
  std::string err;
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Expired-Run", 1), 1000, false, runId, err));
  ActionEvent ev{};
  TEST_ASSERT_TRUE(dispatcher.tick(1000, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton), static_cast<int>(ev.stage));

  // Confirm polled at exact 15 s deadline BEFORE tick() runs must cancel, not confirm.
  const uint32_t relBefore = sink.releaseAllCount;
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(true, 16000));
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_GREATER_THAN_UINT32(relBefore, sink.releaseAllCount);
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());

  TEST_ASSERT_TRUE(dispatcher.tick(16000, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted), static_cast<int>(ev.stage));
  TEST_ASSERT_FALSE(dispatcher.tick(16050, ev));
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());

  // Held-button release polled at exact 15 s deadline must also cancel rather than arming latch.
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Expired-Held", 1), 2000, true, runId, err));
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(false, 17000));
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted),
                        static_cast<int>(dispatcher.currentStatus().stage));

  // Fresh press 1 ms before deadline (14999 ms elapsed) still confirms normally.
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("Just-In-Time", 1), 3000, false, runId, err));
  TEST_ASSERT_TRUE(dispatcher.updateConfirmButton(true, 17999));
  TEST_ASSERT_TRUE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Typing),
                        static_cast<int>(dispatcher.currentStatus().stage));
}

void test_unready_hid_sink_reports_error_not_sent(void) {
  RecordingHidSink sink;
  sink.ready = false;
  HidExecutor executor(sink);
  ActionDispatcher dispatcher(executor, defaultAppConfig(), 19);

  std::string runId;
  std::string err;
  TEST_ASSERT_TRUE(dispatcher.submitAction(makeTestLabelRequest("No-USB-Host", 1), 1000, false, runId, err));
  ActionEvent ev{};
  TEST_ASSERT_TRUE(dispatcher.tick(1000, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton), static_cast<int>(ev.stage));

  // Confirming while USB HID is not enumerated/ready must report Error, never HidReportsSent.
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(true, 1200));
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Error),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_EQUAL_STRING("USB HID not ready", dispatcher.currentStatus().detail.c_str());
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, sink.releaseAllCount);

  TEST_ASSERT_TRUE(dispatcher.tick(1200, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Error), static_cast<int>(ev.stage));
  TEST_ASSERT_EQUAL_STRING("USB HID not ready", ev.detail.c_str());
}

void test_ble_edit_limits_separated(void) {
  // Raw 12288-byte binary-ish buffer (all byte values 0..255 repeated).
  std::string raw12k(MAX_EDITABLE_FILE_BYTES, '\0');
  for (size_t i = 0; i < raw12k.size(); ++i) {
    raw12k[i] = static_cast<char>(i & 0xFF);
  }

  const std::string b64 = base64Encode(raw12k);
  TEST_ASSERT_EQUAL_UINT32(16384, static_cast<uint32_t>(b64.size()));

  // Wrap inside a write_file JSON envelope and verify it fits strictly inside M2 wire limit.
  JsonDocument reqDoc;
  reqDoc["id"] = 42;
  reqDoc["cmd"] = "write_file";
  JsonObject params = reqDoc["params"].to<JsonObject>();
  params["path"] = "/scripts/large-script.ps1";
  params["contentBase64"] = b64;
  std::string envelope;
  serializeJson(reqDoc, envelope);
  TEST_ASSERT_LESS_THAN_UINT32(static_cast<uint32_t>(MAX_WIRE_MESSAGE_BYTES_M2),
                               static_cast<uint32_t>(envelope.size()));

  // Round-trip through encodeBleFrames + BleFrameDecoder(MAX_WIRE_MESSAGE_BYTES_M2)
  // at both 20-byte baseline and 180-byte negotiated chunk sizes.
  const size_t chunkSizes[] = {BLE_BASELINE_CHUNK_BYTES, BLE_MAX_NEGOTIATED_CHUNK_BYTES};
  for (size_t chunkMax : chunkSizes) {
    const auto frames = encodeBleFrames(5, envelope, chunkMax, MAX_WIRE_MESSAGE_BYTES_M2);
    TEST_ASSERT_FALSE(frames.empty());

    BleFrameDecoder decoder(MAX_WIRE_MESSAGE_BYTES_M2, BLE_REASSEMBLY_TIMEOUT_MS);
    std::string reassembled;
    FrameErrorCode frameErr = FrameErrorCode::None;
    for (size_t i = 0; i < frames.size(); ++i) {
      TEST_ASSERT_LESS_OR_EQUAL_UINT32(static_cast<uint32_t>(chunkMax),
                                       static_cast<uint32_t>(frames[i].size()));
      const FrameFeedStatus st = decoder.feed(
          frames[i].data(), frames[i].size(), 1000 + static_cast<uint32_t>(i * 12), reassembled, frameErr);
      if (i + 1 < frames.size()) {
        TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Incomplete), static_cast<int>(st));
      } else {
        TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Complete), static_cast<int>(st));
      }
      TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameErrorCode::None), static_cast<int>(frameErr));
    }
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(envelope.size()),
                             static_cast<uint32_t>(reassembled.size()));
    TEST_ASSERT_EQUAL_STRING(envelope.c_str(), reassembled.c_str());

    JsonDocument parsed;
    TEST_ASSERT_FALSE(deserializeJson(parsed, reassembled).operator bool());
    const std::string decodedB64 = parsed["params"]["contentBase64"].as<std::string>();
    std::string decodedRaw;
    std::string errCode;
    std::string errMsg;
    TEST_ASSERT_TRUE(base64DecodeBounded(
        decodedB64, MAX_EDITABLE_FILE_BYTES, decodedRaw, errCode, errMsg));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(raw12k.size()),
                             static_cast<uint32_t>(decodedRaw.size()));
    TEST_ASSERT_EQUAL_MEMORY(raw12k.data(), decodedRaw.data(), raw12k.size());
  }

  // Empty Base64 decodes cleanly to empty buffer.
  {
    std::string decodedRaw = "nonempty";
    std::string errCode;
    std::string errMsg;
    TEST_ASSERT_TRUE(base64DecodeBounded("", MAX_EDITABLE_FILE_BYTES, decodedRaw, errCode, errMsg));
    TEST_ASSERT_TRUE(decodedRaw.empty());
  }

  // Raw 12289-byte buffer Base64-encoded must be rejected with FILE_TOO_LARGE.
  {
    const std::string rawTooBig(MAX_EDITABLE_FILE_BYTES + 1, 'A');
    const std::string b64TooBig = base64Encode(rawTooBig);
    std::string decodedRaw;
    std::string errCode;
    std::string errMsg;
    TEST_ASSERT_FALSE(base64DecodeBounded(
        b64TooBig, MAX_EDITABLE_FILE_BYTES, decodedRaw, errCode, errMsg));
    TEST_ASSERT_EQUAL_STRING("FILE_TOO_LARGE", errCode.c_str());
    TEST_ASSERT_TRUE(decodedRaw.empty());
  }

  // Malformed Base64 cases must be rejected with INVALID_BASE64.
  const char* malformedCases[] = {
      "abc",          // length not a multiple of 4
      "ab$d",         // invalid character
      "a=bc",         // padding in middle
      "====",         // padding in positions 0/1
      "ab=c",         // single = not at end
      "ab==cd==",     // padding in non-final quantum
      "YWJ\n",        // whitespace not allowed
  };
  for (const char* badCase : malformedCases) {
    std::string decodedRaw;
    std::string errCode;
    std::string errMsg;
    TEST_ASSERT_FALSE_MESSAGE(
        base64DecodeBounded(badCase, MAX_EDITABLE_FILE_BYTES, decodedRaw, errCode, errMsg),
        badCase);
    TEST_ASSERT_EQUAL_STRING("INVALID_BASE64", errCode.c_str());
  }
  // Non-canonical trailing bits in padded quantum rejected with INVALID_BASE64.
  {
    std::string decodedRaw;
    std::string errCode;
    std::string errMsg;
    // "AR==" has v1=17 (010001), low 4 bits non-zero.
    TEST_ASSERT_FALSE(base64DecodeBounded("AR==", MAX_EDITABLE_FILE_BYTES, decodedRaw, errCode, errMsg));
    TEST_ASSERT_EQUAL_STRING("INVALID_BASE64", errCode.c_str());
  }
}

void test_deletable_path_blocks_protected_files(void) {
  TEST_ASSERT_TRUE(isDeletablePath("/scripts/test.ps1"));
  TEST_ASSERT_TRUE(isDeletablePath("/scripts/test.json"));
  TEST_ASSERT_TRUE(isDeletablePath("/scripts/note.txt"));
  TEST_ASSERT_TRUE(isDeletablePath("/scripts/setup.sh"));

  TEST_ASSERT_FALSE(isDeletablePath("/config.json"));
  TEST_ASSERT_FALSE(isDeletablePath("/.scriptknife-media.json"));
  TEST_ASSERT_FALSE(isDeletablePath("/scripts/../config.json"));
  TEST_ASSERT_FALSE(isDeletablePath("/scripts/bad.tmp"));
  TEST_ASSERT_FALSE(isDeletablePath("/other.txt"));
  TEST_ASSERT_FALSE(isDeletablePath("/scripts/"));
  TEST_ASSERT_FALSE(isDeletablePath(""));
}

void test_ble_edit_disconnect_cleanup_and_commit_before_publish(void) {
  ModeController modeCtrl;
  std::string err;

  // Enter MSC callback then begin Run -> BleEdit: must stay Transitioning until drained.
  TEST_ASSERT_TRUE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::BleEdit, false, err));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Transitioning),
                        static_cast<int>(modeCtrl.currentState()));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run),
                        static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_FALSE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_FALSE(modeCtrl.commitTransition(true));

  // Drain completes -> commitTransition(true) publishes BleEdit.
  modeCtrl.exitMscCallback();
  TEST_ASSERT_TRUE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::BleEdit),
                        static_cast<int>(modeCtrl.currentState()));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::BleEdit),
                        static_cast<int>(modeCtrl.publishedMode()));

  // BLE disconnect during BleEdit sets Transitioning -> Run.
  TEST_ASSERT_TRUE(modeCtrl.onBleDisconnectedDuringEdit());
  TEST_ASSERT_TRUE(modeCtrl.isTransitioning());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Transitioning),
                        static_cast<int>(modeCtrl.currentState()));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run),
                        static_cast<int>(modeCtrl.targetMode()));
  // Published mode stays BleEdit until commit.
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::BleEdit),
                        static_cast<int>(modeCtrl.publishedMode()));

  // Commit(true) publishes Run.
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_FALSE(modeCtrl.isTransitioning());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run),
                        static_cast<int>(modeCtrl.currentState()));

  // BLE disconnect while transitioning Run -> BleEdit with in-flight MSC callback
  // redirects target to Run and refuses commitTransition(true) until drained.
  TEST_ASSERT_TRUE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::BleEdit, false, err));
  TEST_ASSERT_TRUE(modeCtrl.onBleDisconnectedDuringEdit());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run),
                        static_cast<int>(modeCtrl.targetMode()));
  TEST_ASSERT_FALSE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_FALSE(modeCtrl.commitTransition(true));
  modeCtrl.exitMscCallback();
  TEST_ASSERT_TRUE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run),
                        static_cast<int>(modeCtrl.publishedMode()));

  // Re-enter BleEdit and verify failed remount on disconnect enters SdFault.
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::BleEdit, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_TRUE(modeCtrl.onBleDisconnectedDuringEdit());
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(false));
  TEST_ASSERT_FALSE(modeCtrl.isTransitioning());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::SdFault),
                        static_cast<int>(modeCtrl.currentState()));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::SdFault),
                        static_cast<int>(modeCtrl.publishedMode()));
}

void test_negotiated_chunk_bytes_clamping(void) {
  TEST_ASSERT_EQUAL_UINT32(20, static_cast<uint32_t>(clampNegotiatedChunkBytes(0)));
  TEST_ASSERT_EQUAL_UINT32(20, static_cast<uint32_t>(clampNegotiatedChunkBytes(23)));
  TEST_ASSERT_EQUAL_UINT32(97, static_cast<uint32_t>(clampNegotiatedChunkBytes(100)));
  TEST_ASSERT_EQUAL_UINT32(180, static_cast<uint32_t>(clampNegotiatedChunkBytes(185)));
  TEST_ASSERT_EQUAL_UINT32(180, static_cast<uint32_t>(clampNegotiatedChunkBytes(247)));
}

void test_ble_tx_pacer_streaming_large_response_20b(void) {
  // 12288-byte raw payload -> 16384-byte Base64 inside ~16.5 KB JSON response.
  std::string raw12k(MAX_EDITABLE_FILE_BYTES, '\0');
  for (size_t i = 0; i < raw12k.size(); ++i) {
    raw12k[i] = static_cast<char>((i * 7U + 13U) & 0xFFU);
  }
  const std::string resp =
      std::string(R"({"id":7,"ok":true,"data":{"path":"/scripts/big.ps1","sizeBytes":12288,"contentBase64":")") +
      base64Encode(raw12k) + R"("}})";
  TEST_ASSERT_GREATER_THAN_UINT32(16384, static_cast<uint32_t>(resp.size()));
  TEST_ASSERT_LESS_THAN_UINT32(static_cast<uint32_t>(MAX_WIRE_MESSAGE_BYTES_M2),
                               static_cast<uint32_t>(resp.size()));

  const auto expectedFrames =
      encodeBleFrames(1, resp, BLE_BASELINE_CHUNK_BYTES, MAX_WIRE_MESSAGE_BYTES_M2);
  TEST_ASSERT_GREATER_THAN_UINT32(1000, static_cast<uint32_t>(expectedFrames.size()));

  BleTxPacer pacer(BLE_BASELINE_CHUNK_BYTES,
                   MAX_WIRE_MESSAGE_BYTES_M2,
                   BLE_TX_PACING_INTERVAL_MS,
                   BLE_TX_QUEUE_MAX_EVENTS);
  TEST_ASSERT_TRUE(pacer.enqueueResponse(resp));

  BleFrameDecoder decoder(MAX_WIRE_MESSAGE_BYTES_M2, BLE_REASSEMBLY_TIMEOUT_MS);
  std::vector<uint8_t> chunk;
  std::string reassembled;
  FrameErrorCode err = FrameErrorCode::None;
  size_t chunkIdx = 0;
  uint32_t nowMs = 1000;
  bool completed = false;

  while (pacer.hasPending()) {
    if (pacer.popNextChunk(nowMs, chunk)) {
      TEST_ASSERT_LESS_THAN_UINT32(static_cast<uint32_t>(expectedFrames.size()),
                                   static_cast<uint32_t>(chunkIdx));
      TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(expectedFrames[chunkIdx].size()),
                               static_cast<uint32_t>(chunk.size()));
      TEST_ASSERT_EQUAL_MEMORY(expectedFrames[chunkIdx].data(), chunk.data(), chunk.size());

      const FrameFeedStatus st = decoder.feed(chunk.data(), chunk.size(), nowMs, reassembled, err);
      TEST_ASSERT_NOT_EQUAL(static_cast<int>(FrameFeedStatus::Error), static_cast<int>(st));
      if (st == FrameFeedStatus::Complete) {
        completed = true;
      }
      ++chunkIdx;
    }
    nowMs += BLE_TX_PACING_INTERVAL_MS;
  }

  TEST_ASSERT_TRUE(completed);
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(expectedFrames.size()),
                           static_cast<uint32_t>(chunkIdx));
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(resp.size()),
                           static_cast<uint32_t>(reassembled.size()));
  TEST_ASSERT_EQUAL_STRING(resp.c_str(), reassembled.c_str());

  // Empty payload edge case streams a single 4-byte START|END frame identically.
  TEST_ASSERT_TRUE(pacer.enqueueResponse(""));
  TEST_ASSERT_TRUE(pacer.popNextChunk(nowMs, chunk));
  TEST_ASSERT_EQUAL_UINT32(4, static_cast<uint32_t>(chunk.size()));
  TEST_ASSERT_EQUAL_UINT8(BLE_FRAME_FLAG_START | BLE_FRAME_FLAG_END, chunk[1]);
  TEST_ASSERT_FALSE(pacer.hasPending());
  const FrameFeedStatus emptySt = decoder.feed(chunk.data(), chunk.size(), nowMs, reassembled, err);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(FrameFeedStatus::Complete), static_cast<int>(emptySt));
  TEST_ASSERT_EQUAL_STRING("", reassembled.c_str());
}

void test_session_command_queue_byte_cap_and_accounting(void) {
  SessionCommandQueue queue(4, 32768);
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(queue.totalBytes()));

  // Enqueue one 20 KB command (succeeds); a second 20 KB command exceeds 32768-byte cap (rejected).
  const std::string cmd20k(20000, 'a');
  const std::string cmd12k(12768, 'b');
  TEST_ASSERT_TRUE(queue.enqueue(1, cmd20k));
  TEST_ASSERT_EQUAL_UINT32(20000, static_cast<uint32_t>(queue.totalBytes()));
  TEST_ASSERT_FALSE(queue.enqueue(1, cmd20k));
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(queue.size()));
  TEST_ASSERT_EQUAL_UINT32(20000, static_cast<uint32_t>(queue.totalBytes()));

  // Exact boundary fill to 32768 bytes succeeds; 1 more byte fails.
  TEST_ASSERT_TRUE(queue.enqueue(2, cmd12k));
  TEST_ASSERT_EQUAL_UINT32(32768, static_cast<uint32_t>(queue.totalBytes()));
  TEST_ASSERT_FALSE(queue.enqueue(2, "x"));

  // Discarding session 1 frees its 20000 bytes accurately.
  queue.discardSession(1);
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(queue.size()));
  TEST_ASSERT_EQUAL_UINT32(12768, static_cast<uint32_t>(queue.totalBytes()));

  // Popping active session 2 frees remaining bytes.
  QueuedCommand popped{};
  TEST_ASSERT_TRUE(queue.popIfActive(2, popped));
  TEST_ASSERT_EQUAL_UINT32(12768, static_cast<uint32_t>(popped.json.size()));
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(queue.size()));
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(queue.totalBytes()));

  // Stale session entry skipped during popIfActive also frees its bytes.
  TEST_ASSERT_TRUE(queue.enqueue(1, std::string(1000, 's')));
  TEST_ASSERT_FALSE(queue.popIfActive(2, popped));
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(queue.totalBytes()));
}

namespace {

std::string toLowerAsciiForTest(const std::string& s) {
  std::string out = s;
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string decodeUtf16LeBase64Ascii(const std::string& b64) {
  std::string raw;
  std::string errCode;
  std::string errMsg;
  TEST_ASSERT_TRUE_MESSAGE(
      base64DecodeBounded(b64, 16384, raw, errCode, errMsg), errMsg.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(raw.size() % 2U));
  std::string ascii;
  ascii.reserve(raw.size() / 2U);
  for (size_t i = 0; i < raw.size(); i += 2U) {
    TEST_ASSERT_EQUAL_UINT8(0, static_cast<uint8_t>(raw[i + 1U]));
    ascii.push_back(raw[i]);
  }
  return ascii;
}

uint32_t countCombos(const RecordingHidSink& sink, uint8_t m1, uint8_t m2, uint8_t key) {
  uint32_t count = 0;
  for (const auto& c : sink.combos) {
    if (c.m1 == m1 && c.m2 == m2 && c.key == key) {
      ++count;
    }
  }
  return count;
}

}  // namespace

void test_command_builder_win_ps1_marker_and_no_bypass(void) {
  AppConfig cfg = defaultAppConfig();
  ScriptEntry entry = makeDefaultScriptEntry("win-net-diag.ps1", 1024);
  entry.admin = true;
  entry.keepOpen = true;
  // autoApproveUac must default to false even when admin == true.
  TEST_ASSERT_FALSE(entry.autoApproveUac);

  ScriptParam shareParam{};
  shareParam.name = "SharePath";
  shareParam.required = true;
  ScriptParam optParam{};
  optParam.name = "OptionalNote";
  optParam.required = false;
  entry.params = {shareParam, optParam};

  BuiltCommand built{};
  std::string err;
  const std::vector<std::pair<std::string, std::string>> params = {
      {"SharePath", R"(C:\Corp's Share)"},
      {"OptionalNote", ""},
  };
  TEST_ASSERT_TRUE_MESSAGE(
      buildExecutionCommand(entry,
                            cfg,
                            params,
                            "",
                            true,
                            false,
                            TransportOrigin::BleSingleSession,
                            built,
                            err),
      err.c_str());

  TEST_ASSERT_EQUAL_INT(static_cast<int>(ShellOpenMode::RunDialog),
                        static_cast<int>(built.openShell));
  TEST_ASSERT_TRUE(built.windowsTwoStageCmd);
  TEST_ASSERT_TRUE(built.requestElevationPrompt);
  TEST_ASSERT_FALSE(built.autoApproveUac);
  TEST_ASSERT_TRUE(built.appendEnter);
  TEST_ASSERT_FALSE(built.allowMultiline);

  const std::string prefix = "cls & powershell -NoLogo -NoProfile -NoExit -EncodedCommand ";
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(built.payloadToType.find(prefix)));
  const std::string b64 = built.payloadToType.substr(prefix.size());
  const std::string decodedPs = decodeUtf16LeBase64Ascii(b64);

  // Must clear console and check both volume label and .scriptknife-media.json marker + exact single match.
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(decodedPs.find("Clear-Host; ")));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, decodedPs.find("TDONGLE"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, decodedPs.find(".scriptknife-media.json"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, decodedPs.find("lilygo-script-army-knife"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, decodedPs.find("$m.Count -ne 1"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, decodedPs.find(R"(scripts\win-net-diag.ps1)"));

  // Single quote escaped as doubled single quote; empty optional param omitted.
  TEST_ASSERT_NOT_EQUAL(std::string::npos, decodedPs.find(R"(-SharePath 'C:\Corp''s Share')"));
  TEST_ASSERT_EQUAL(std::string::npos, decodedPs.find("-OptionalNote"));

  // ZERO ExecutionPolicy or Bypass anywhere in outer command or decoded script.
  const std::string outerLower = toLowerAsciiForTest(built.payloadToType);
  const std::string decodedLower = toLowerAsciiForTest(decodedPs);
  TEST_ASSERT_EQUAL(std::string::npos, outerLower.find("executionpolicy"));
  TEST_ASSERT_EQUAL(std::string::npos, outerLower.find("bypass"));
  TEST_ASSERT_EQUAL(std::string::npos, decodedLower.find("executionpolicy"));
  TEST_ASSERT_EQUAL(std::string::npos, decodedLower.find("bypass"));

  // Unknown parameter rejected.
  TEST_ASSERT_FALSE(buildExecutionCommand(entry,
                                          cfg,
                                          {{"SharePath", "ok"}, {"ExtraFlag", "evil"}},
                                          "",
                                          true,
                                          false,
                                          TransportOrigin::BleSingleSession,
                                          built,
                                          err));
  TEST_ASSERT_FALSE(err.empty());

  // Missing required parameter rejected.
  TEST_ASSERT_FALSE(buildExecutionCommand(entry,
                                          cfg,
                                          {},
                                          "",
                                          true,
                                          false,
                                          TransportOrigin::BleSingleSession,
                                          built,
                                          err));
  TEST_ASSERT_FALSE(err.empty());

  // Leading '-' or digit PowerShell parameter names rejected.
  {
    ScriptEntry badDash = makeDefaultScriptEntry("win-net-diag.ps1", 512);
    ScriptParam p{};
    p.name = "-BadFlag";
    p.required = true;
    badDash.params = {p};
    TEST_ASSERT_FALSE(buildExecutionCommand(badDash,
                                            cfg,
                                            {{"-BadFlag", "val"}},
                                            "",
                                            true,
                                            false,
                                            TransportOrigin::BleSingleSession,
                                            built,
                                            err));
    TEST_ASSERT_FALSE(err.empty());

    ScriptEntry badDigit = makeDefaultScriptEntry("win-net-diag.ps1", 512);
    ScriptParam p2{};
    p2.name = "1BadName";
    p2.required = true;
    badDigit.params = {p2};
    TEST_ASSERT_FALSE(buildExecutionCommand(badDigit,
                                            cfg,
                                            {{"1BadName", "val"}},
                                            "",
                                            true,
                                            false,
                                            TransportOrigin::BleSingleSession,
                                            built,
                                            err));
    TEST_ASSERT_FALSE(err.empty());
  }

  // Execute the built admin script with autoApproveUac=false -> waits uacDelayMs + cmdReadyDelayMs, emits 0 Alt+Y.
  RecordingHidSink sink;
  HidExecutor executor(sink);
  cfg.keyDelayMs = 2;
  cfg.shellDelayMs = 100;
  cfg.uacDelayMs = 500;
  cfg.cmdReadyDelayMs = 100;
  TEST_ASSERT_TRUE(buildExecutionCommand(entry,
                                         cfg,
                                         params,
                                         "",
                                         true,
                                         false,
                                         TransportOrigin::BleSingleSession,
                                         built,
                                         err));
  TEST_ASSERT_TRUE(executor.startBuiltCommand(built, cfg, 1000));
  uint32_t submitElevationMs = 0;
  uint32_t typingStartMs = 0;
  bool finished = false;
  for (uint32_t t = 1000; t <= 10000; t += 2) {
    const uint32_t elevBefore =
        countCombos(sink, SAK_KEY_LEFT_CTRL, SAK_KEY_LEFT_SHIFT, SAK_KEY_RETURN);
    const HidExecutor::TickResult tr = executor.tick(t);
    const uint32_t elevAfter =
        countCombos(sink, SAK_KEY_LEFT_CTRL, SAK_KEY_LEFT_SHIFT, SAK_KEY_RETURN);
    if (elevBefore == 0 && elevAfter == 1) {
      submitElevationMs = t;
    }
    if (tr == HidExecutor::TickResult::StageChanged) {
      typingStartMs = t;
    }
    if (tr == HidExecutor::TickResult::Completed) {
      finished = true;
      break;
    }
  }
  TEST_ASSERT_TRUE(finished);
  TEST_ASSERT_GREATER_THAN_UINT32(0, submitElevationMs);
  TEST_ASSERT_EQUAL_UINT32(submitElevationMs + cfg.uacDelayMs + cfg.cmdReadyDelayMs, typingStartMs);
  TEST_ASSERT_EQUAL_UINT32(1, countCombos(sink, SAK_KEY_LEFT_GUI, 0, 'r'));
  TEST_ASSERT_EQUAL_UINT32(1, countCombos(sink, SAK_KEY_LEFT_CTRL, SAK_KEY_LEFT_SHIFT, SAK_KEY_RETURN));
  TEST_ASSERT_EQUAL_UINT32(0, countCombos(sink, SAK_KEY_LEFT_ALT, 0, 'y'));
}

void test_command_builder_win_bat_rejects_metacharacters(void) {
  AppConfig cfg = defaultAppConfig();
  ScriptEntry entry = makeDefaultScriptEntry("collect-logs.bat", 512);
  ScriptParam outDir{};
  outDir.name = "OUT_DIR";
  outDir.required = true;
  entry.params = {outDir};

  const char* badValues[] = {
      "foo&calc",
      "%PATH%",
      "a|b",
      "a\"b",
      "!var!",
      "a^b",
      "a>b",
      "a<b",
      "line1\nline2",
  };
  BuiltCommand built{};
  std::string err;
  for (const char* bad : badValues) {
    TEST_ASSERT_FALSE_MESSAGE(
        buildExecutionCommand(entry,
                              cfg,
                              {{"OUT_DIR", bad}},
                              "",
                              true,
                              false,
                              TransportOrigin::BleSingleSession,
                              built,
                              err),
        bad);
    TEST_ASSERT_FALSE(err.empty());
  }

  // Safe alphanumeric/path value succeeds and produces hardened cmd + PS locator.
  TEST_ASSERT_TRUE_MESSAGE(
      buildExecutionCommand(entry,
                            cfg,
                            {{"OUT_DIR", R"(C:\Temp\diag_01)"}},
                            "",
                            true,
                            false,
                            TransportOrigin::BleSingleSession,
                            built,
                            err),
      err.c_str());

  TEST_ASSERT_TRUE(built.windowsTwoStageCmd);
  TEST_ASSERT_FALSE(built.autoApproveUac);
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(built.payloadToType.find("cls & ")));
  TEST_ASSERT_NOT_EQUAL(std::string::npos,
                        built.payloadToType.find(R"(set "OUT_DIR=C:\Temp\diag_01" & )"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos,
                        built.payloadToType.find(R"(for /f "usebackq delims=" %D in (`powershell -NoLogo -NoProfile -EncodedCommand ")"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos,
                        built.payloadToType.find(R"(call "%Dscripts\collect-logs.bat")"));

  const std::string markerToken = "-EncodedCommand \"";
  const size_t tokenPos = built.payloadToType.find(markerToken);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, tokenPos);
  const size_t b64Start = tokenPos + markerToken.size();
  const size_t b64End = built.payloadToType.find('"', b64Start);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b64End);
  TEST_ASSERT_LESS_THAN_UINT32(static_cast<uint32_t>(built.payloadToType.size()),
                               static_cast<uint32_t>(b64End + 1U));
  TEST_ASSERT_EQUAL_CHAR('`', built.payloadToType[b64End + 1U]);
  const std::string locatorB64 = built.payloadToType.substr(b64Start, b64End - b64Start);
  TEST_ASSERT_NOT_EQUAL_MESSAGE(
      std::string::npos,
      locatorB64.find('='),
      "TDONGLE locator Base64 should include '=' padding protected by double quotes");
  const std::string decodedLocator = decodeUtf16LeBase64Ascii(locatorB64);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, decodedLocator.find(".scriptknife-media.json"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, decodedLocator.find("$m.Count -ne 1"));
  TEST_ASSERT_EQUAL(std::string::npos, toLowerAsciiForTest(decodedLocator).find("bypass"));
  TEST_ASSERT_EQUAL(std::string::npos, toLowerAsciiForTest(decodedLocator).find("executionpolicy"));
}

void test_command_builder_linux_hid_b64_mktemp_and_limit(void) {
  AppConfig cfg = defaultAppConfig();
  ScriptEntry entry = makeDefaultScriptEntry("linux-net-diag.sh", 128);
  ScriptParam hostParam{};
  hostParam.name = "TARGET_HOST";
  hostParam.required = true;
  entry.params = {hostParam};

  const std::string scriptBody = "#!/bin/sh\necho \"$TARGET_HOST\"\n";
  BuiltCommand built{};
  std::string err;

  // Non-admin Linux script
  entry.admin = false;
  TEST_ASSERT_TRUE_MESSAGE(
      buildExecutionCommand(entry,
                            cfg,
                            {{"TARGET_HOST", "O'Brien-box"}},
                            scriptBody,
                            true,
                            false,
                            TransportOrigin::BleSingleSession,
                            built,
                            err),
      err.c_str());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ShellOpenMode::TerminalShortcut),
                        static_cast<int>(built.openShell));
  TEST_ASSERT_FALSE(built.windowsTwoStageCmd);
  TEST_ASSERT_FALSE(built.autoApproveUac);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, built.payloadToType.find("f=$(mktemp)"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, built.payloadToType.find("trap 'rm -f \"$f\"' EXIT"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, built.payloadToType.find("chmod 700 \"$f\""));
  TEST_ASSERT_EQUAL(std::string::npos, built.payloadToType.find("/tmp/sak_run.sh"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos,
                        built.payloadToType.find("TARGET_HOST='O'\\''Brien-box' \"$f\""));
  TEST_ASSERT_EQUAL(std::string::npos, built.payloadToType.find("sudo "));

  // Admin Linux script with params uses `sudo env <ENV_EXPORTS>"$f"` so sudo preserves env vars.
  entry.admin = true;
  TEST_ASSERT_TRUE_MESSAGE(
      buildExecutionCommand(entry,
                            cfg,
                            {{"TARGET_HOST", "srv01"}},
                            scriptBody,
                            true,
                            false,
                            TransportOrigin::BleSingleSession,
                            built,
                            err),
      err.c_str());
  TEST_ASSERT_NOT_EQUAL(std::string::npos,
                        built.payloadToType.find("sudo env TARGET_HOST='srv01' \"$f\""));

  // Admin Linux script with no params emits `sudo "$f"` directly without `env`.
  ScriptEntry adminNoParams = makeDefaultScriptEntry("linux-net-diag.sh", 128);
  adminNoParams.admin = true;
  TEST_ASSERT_TRUE_MESSAGE(
      buildExecutionCommand(adminNoParams,
                            cfg,
                            {},
                            scriptBody,
                            true,
                            false,
                            TransportOrigin::BleSingleSession,
                            built,
                            err),
      err.c_str());
  TEST_ASSERT_NOT_EQUAL(std::string::npos, built.payloadToType.find("&& sudo \"$f\""));
  TEST_ASSERT_EQUAL(std::string::npos, built.payloadToType.find("sudo env "));

  // Exact 4096-byte script succeeds; 4097-byte script rejected.
  const std::string script4096(MAX_HID_B64_SCRIPT_BYTES, 'a');
  TEST_ASSERT_TRUE_MESSAGE(
      buildExecutionCommand(entry,
                            cfg,
                            {{"TARGET_HOST", "srv01"}},
                            script4096,
                            true,
                            false,
                            TransportOrigin::BleSingleSession,
                            built,
                            err),
      err.c_str());

  const std::string script4097(MAX_HID_B64_SCRIPT_BYTES + 1U, 'a');
  TEST_ASSERT_FALSE(buildExecutionCommand(entry,
                                          cfg,
                                          {{"TARGET_HOST", "srv01"}},
                                          script4097,
                                          true,
                                          false,
                                          TransportOrigin::BleSingleSession,
                                          built,
                                          err));
  TEST_ASSERT_FALSE(err.empty());
}

void test_multiline_normalization_and_trailing_newline_safety(void) {
  BuiltCommand built{};
  std::string err;

  // Default allowMultiline=false rejects embedded or trailing newline.
  TEST_ASSERT_FALSE(buildQuickTypeCommand("echo hi\n", false, false, built, err));
  TEST_ASSERT_FALSE(buildQuickTypeCommand("echo hi\r\n", false, false, built, err));
  TEST_ASSERT_FALSE(buildQuickTypeCommand("a\nb", false, false, built, err));

  // allowMultiline=true, appendEnter=false strips trailing newlines so line2 is NOT submitted.
  TEST_ASSERT_TRUE_MESSAGE(
      buildQuickTypeCommand("line1\nline2\n", false, true, built, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("line1\nline2", built.payloadToType.c_str());

  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.keyDelayMs = 2;
  cfg.lineDelayMs = 10;

  TEST_ASSERT_TRUE(executor.startBuiltCommand(built, cfg, 100));
  bool done = false;
  for (uint32_t t = 100; t <= 1000; t += 2) {
    if (executor.tick(t) == HidExecutor::TickResult::Completed) {
      done = true;
      break;
    }
  }
  TEST_ASSERT_TRUE(done);
  TEST_ASSERT_EQUAL_STRING("line1line2", sink.typed.c_str());
  TEST_ASSERT_EQUAL_UINT32(1, sink.enterCount);

  // CRLF with multiple trailing newlines still yields exact enterCount == 1 when appendEnter=false.
  RecordingHidSink sinkCrlf;
  HidExecutor execCrlf(sinkCrlf);
  TEST_ASSERT_TRUE_MESSAGE(
      buildQuickTypeCommand("line1\r\nline2\r\n\r\n", false, true, built, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("line1\nline2", built.payloadToType.c_str());
  TEST_ASSERT_TRUE(execCrlf.startBuiltCommand(built, cfg, 100));
  done = false;
  for (uint32_t t = 100; t <= 1000; t += 2) {
    if (execCrlf.tick(t) == HidExecutor::TickResult::Completed) {
      done = true;
      break;
    }
  }
  TEST_ASSERT_TRUE(done);
  TEST_ASSERT_EQUAL_UINT32(1, sinkCrlf.enterCount);

  // allowMultiline=true, appendEnter=true yields exact enterCount == 2.
  RecordingHidSink sinkEnter;
  HidExecutor execEnter(sinkEnter);
  TEST_ASSERT_TRUE_MESSAGE(
      buildQuickTypeCommand("line1\nline2\n", true, true, built, err), err.c_str());
  TEST_ASSERT_TRUE(execEnter.startBuiltCommand(built, cfg, 100));
  done = false;
  for (uint32_t t = 100; t <= 1000; t += 2) {
    if (execEnter.tick(t) == HidExecutor::TickResult::Completed) {
      done = true;
      break;
    }
  }
  TEST_ASSERT_TRUE(done);
  TEST_ASSERT_EQUAL_STRING("line1line2", sinkEnter.typed.c_str());
  TEST_ASSERT_EQUAL_UINT32(2, sinkEnter.enterCount);

  // Only-newlines input is rejected cleanly.
  TEST_ASSERT_FALSE(buildQuickTypeCommand("\r\n\n", false, true, built, err));
}

void test_opt_in_auto_uac_flow_single_attempt_and_separate_reporting(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.requireConfirmTap = false;  // Even with global confirm disabled...
  cfg.keyDelayMs = 2;
  cfg.shellDelayMs = 100;
  cfg.uacDelayMs = 500;
  cfg.cmdReadyDelayMs = 150;
  ActionDispatcher dispatcher(executor, cfg, 77);

  ScriptEntry entry = makeDefaultScriptEntry("admin-fix.ps1", 512);
  entry.name = "Admin Fix";
  entry.admin = true;
  entry.autoApproveUac = true;
  entry.confirmButton = false;  // ...and sidecar confirm disabled, auto-UAC MUST still require button!

  ActionRequest req{};
  req.actionId = "run_catalog_script";
  req.sessionId = 5;
  req.origin = TransportOrigin::BleSingleSession;
  req.appendEnter = true;

  std::string runId;
  std::string err;
  // Submit while button is already held -> must require release then fresh press.
  TEST_ASSERT_TRUE_MESSAGE(
      dispatcher.submitCatalogScript(entry, "", req, 1000, true, runId, err), err.c_str());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_TRUE(dispatcher.currentStatus().includesAutoUac);
  TEST_ASSERT_EQUAL_STRING("Admin Fix", dispatcher.pendingPreview().c_str());

  ActionEvent ev{};
  TEST_ASSERT_TRUE(dispatcher.tick(1000, ev));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton), static_cast<int>(ev.stage));
  TEST_ASSERT_TRUE(ev.includesAutoUac);

  // Held button does not confirm.
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(true, 1050));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::AwaitingButton),
                        static_cast<int>(dispatcher.currentStatus().stage));
  // Release clears latch, then fresh press confirms.
  TEST_ASSERT_FALSE(dispatcher.updateConfirmButton(false, 1100));
  TEST_ASSERT_TRUE(dispatcher.updateConfirmButton(true, 1150));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::DeliveringShell),
                        static_cast<int>(dispatcher.currentStatus().stage));

  std::vector<ActionStage> observedStages;
  for (uint32_t t = 1150; t <= 12000; t += 2) {
    if (dispatcher.tick(t, ev)) {
      if (observedStages.empty() || observedStages.back() != ev.stage) {
        observedStages.push_back(ev.stage);
      }
      if (ev.stage == ActionStage::HidReportsSent) {
        break;
      }
    }
  }

  // Exact stage sequence: DeliveringShell -> ApprovalKeystrokeSent -> Typing -> HidReportsSent.
  TEST_ASSERT_EQUAL_UINT32(4, static_cast<uint32_t>(observedStages.size()));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::DeliveringShell),
                        static_cast<int>(observedStages[0]));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::ApprovalKeystrokeSent),
                        static_cast<int>(observedStages[1]));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Typing),
                        static_cast<int>(observedStages[2]));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::HidReportsSent),
                        static_cast<int>(observedStages[3]));

  // Verify exact combo sequence: Win+R, Ctrl+Shift+Enter, and EXACTLY ONE Alt+Y (never retried).
  TEST_ASSERT_EQUAL_UINT32(3, static_cast<uint32_t>(sink.combos.size()));
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_GUI, sink.combos[0].m1);
  TEST_ASSERT_EQUAL_UINT8('r', sink.combos[0].key);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_CTRL, sink.combos[1].m1);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_SHIFT, sink.combos[1].m2);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_RETURN, sink.combos[1].key);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_ALT, sink.combos[2].m1);
  TEST_ASSERT_EQUAL_UINT8(0, sink.combos[2].m2);
  TEST_ASSERT_EQUAL_UINT8('y', sink.combos[2].key);
  TEST_ASSERT_EQUAL_UINT32(1, countCombos(sink, SAK_KEY_LEFT_ALT, 0, 'y'));

  // Typed stream begins with "cmd" followed by cls & powershell -NoLogo -NoProfile ...
  TEST_ASSERT_EQUAL_UINT32(0, static_cast<uint32_t>(sink.typed.find("cmdcls & powershell -NoLogo -NoProfile ")));
  TEST_ASSERT_EQUAL_UINT32(1, sink.enterCount);
  TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
}

void test_opt_in_auto_uac_abort_and_disconnect_cancels_unsent_alt_y(void) {
  AppConfig cfg = defaultAppConfig();
  cfg.keyDelayMs = 2;
  cfg.shellDelayMs = 100;
  cfg.uacDelayMs = 500;
  cfg.cmdReadyDelayMs = 150;

  ScriptEntry entry = makeDefaultScriptEntry("admin-abort.ps1", 512);
  entry.admin = true;
  entry.autoApproveUac = true;

  ActionRequest req{};
  req.actionId = "run_catalog_script";
  req.sessionId = 9;
  req.origin = TransportOrigin::BleSingleSession;
  req.appendEnter = true;

  // Part A: Physical abort during uacDelayMs (after Ctrl+Shift+Enter, before Alt+Y is due).
  {
    RecordingHidSink sink;
    HidExecutor executor(sink);
    ActionDispatcher dispatcher(executor, cfg, 12);

    std::string runId;
    std::string err;
    TEST_ASSERT_TRUE(dispatcher.submitCatalogScript(entry, "", req, 1000, false, runId, err));
    TEST_ASSERT_TRUE(dispatcher.updateConfirmButton(true, 1050));

    ActionEvent ev{};
    // Tick until Ctrl+Shift+Enter has fired, then advance halfway through uacDelayMs (500ms).
    for (uint32_t t = 1050; t <= 1350; t += 2) {
      dispatcher.tick(t, ev);
    }
    TEST_ASSERT_EQUAL_UINT32(1, countCombos(sink, SAK_KEY_LEFT_CTRL, SAK_KEY_LEFT_SHIFT, SAK_KEY_RETURN));
    TEST_ASSERT_EQUAL_UINT32(0, countCombos(sink, SAK_KEY_LEFT_ALT, 0, 'y'));

    const uint32_t relBefore = sink.releaseAllCount;
    TEST_ASSERT_TRUE(dispatcher.abortRun("", "Aborted by physical button"));
    TEST_ASSERT_GREATER_THAN_UINT32(relBefore, sink.releaseAllCount);
    TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
    TEST_ASSERT_TRUE(dispatcher.tick(1352, ev));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted), static_cast<int>(ev.stage));

    // Advance well past uacDelayMs -> zero Alt+Y and no replay!
    for (uint32_t t = 1360; t <= 3000; t += 10) {
      TEST_ASSERT_FALSE(dispatcher.tick(t, ev));
    }
    TEST_ASSERT_EQUAL_UINT32(0, countCombos(sink, SAK_KEY_LEFT_ALT, 0, 'y'));
    TEST_ASSERT_EQUAL_STRING("cmd", sink.typed.c_str());
  }

  // Part B: BLE session disconnect during uacDelayMs cancels unsent Alt+Y cleanly.
  {
    RecordingHidSink sink;
    HidExecutor executor(sink);
    ActionDispatcher dispatcher(executor, cfg, 13);

    std::string runId;
    std::string err;
    TEST_ASSERT_TRUE(dispatcher.submitCatalogScript(entry, "", req, 2000, false, runId, err));
    TEST_ASSERT_TRUE(dispatcher.updateConfirmButton(true, 2050));

    ActionEvent ev{};
    for (uint32_t t = 2050; t <= 2350; t += 2) {
      dispatcher.tick(t, ev);
    }
    TEST_ASSERT_EQUAL_UINT32(1, countCombos(sink, SAK_KEY_LEFT_CTRL, SAK_KEY_LEFT_SHIFT, SAK_KEY_RETURN));
    TEST_ASSERT_EQUAL_UINT32(0, countCombos(sink, SAK_KEY_LEFT_ALT, 0, 'y'));

    const uint32_t relBefore = sink.releaseAllCount;
    dispatcher.onSessionDisconnected(9);
    TEST_ASSERT_GREATER_THAN_UINT32(relBefore, sink.releaseAllCount);
    TEST_ASSERT_FALSE(dispatcher.hasActiveRun());
    TEST_ASSERT_TRUE(dispatcher.tick(2352, ev));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted), static_cast<int>(ev.stage));

    for (uint32_t t = 2360; t <= 4000; t += 10) {
      TEST_ASSERT_FALSE(dispatcher.tick(t, ev));
    }
    TEST_ASSERT_EQUAL_UINT32(0, countCombos(sink, SAK_KEY_LEFT_ALT, 0, 'y'));
    TEST_ASSERT_EQUAL_STRING("cmd", sink.typed.c_str());
  }
}

void test_auto_uac_disallowed_on_quick_type_non_admin_linux_and_mqtt_group(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.requireConfirmTap = false;
  cfg.keyDelayMs = 2;
  ActionDispatcher dispatcher(executor, cfg, 19);

  std::string runId;
  std::string err;

  // 1. quick_type never has auto-UAC and emits 0 Alt+Y.
  ActionRequest qtReq{};
  qtReq.actionId = "quick_type";
  qtReq.sessionId = 1;
  qtReq.params = {{"text", "hello world"}};
  qtReq.appendEnter = false;
  qtReq.allowMultiline = false;
  TEST_ASSERT_TRUE_MESSAGE(dispatcher.submitAction(qtReq, 100, false, runId, err), err.c_str());
  TEST_ASSERT_FALSE(dispatcher.currentStatus().includesAutoUac);
  ActionEvent ev{};
  for (uint32_t t = 100; t <= 1000; t += 2) {
    if (dispatcher.tick(t, ev) && ev.stage == ActionStage::HidReportsSent) {
      break;
    }
  }
  TEST_ASSERT_EQUAL_STRING("hello world", sink.typed.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, countCombos(sink, SAK_KEY_LEFT_ALT, 0, 'y'));

  // 2. Non-admin Windows script with autoApproveUac=true rejected.
  ScriptEntry nonAdminWin = makeDefaultScriptEntry("user-task.ps1", 256);
  nonAdminWin.admin = false;
  nonAdminWin.autoApproveUac = true;
  ActionRequest catReq{};
  catReq.actionId = "run_catalog_script";
  catReq.sessionId = 1;
  catReq.origin = TransportOrigin::BleSingleSession;
  TEST_ASSERT_FALSE(dispatcher.submitCatalogScript(nonAdminWin, "", catReq, 2000, false, runId, err));
  TEST_ASSERT_FALSE(err.empty());

  // 3. Linux admin script with autoApproveUac=true rejected.
  ScriptEntry linuxAdmin = makeDefaultScriptEntry("linux-admin.sh", 256);
  linuxAdmin.admin = true;
  linuxAdmin.autoApproveUac = true;
  TEST_ASSERT_FALSE(dispatcher.submitCatalogScript(
      linuxAdmin, "#!/bin/sh\nid\n", catReq, 2000, false, runId, err));
  TEST_ASSERT_FALSE(err.empty());

  // 4. Windows admin script with autoApproveUac=true rejected on TransportOrigin::MqttGroup.
  ScriptEntry winAdminAuto = makeDefaultScriptEntry("win-admin.ps1", 256);
  winAdminAuto.admin = true;
  winAdminAuto.autoApproveUac = true;
  ActionRequest mqttGroupReq = catReq;
  mqttGroupReq.origin = TransportOrigin::MqttGroup;
  TEST_ASSERT_FALSE(dispatcher.submitCatalogScript(
      winAdminAuto, "", mqttGroupReq, 2000, false, runId, err));
  TEST_ASSERT_FALSE(err.empty());

  // 5. Windows admin script with ActiveWindow or HidRaw rejects autoApproveUac=true.
  ScriptEntry winActiveWin = winAdminAuto;
  winActiveWin.openShell = ShellOpenMode::ActiveWindow;
  TEST_ASSERT_FALSE(dispatcher.submitCatalogScript(
      winActiveWin, "", catReq, 2000, false, runId, err));

  ScriptEntry winRaw = makeDefaultScriptEntry("note.txt", 128);
  winRaw.os = TargetOs::Windows;
  winRaw.admin = true;
  winRaw.autoApproveUac = true;
  TEST_ASSERT_FALSE(dispatcher.submitCatalogScript(winRaw, "hello", catReq, 2000, false, runId, err));

  // 5b. applySidecarJson clears autoApproveUac unless Windows + admin + drive + run_dialog.
  {
    ScriptEntry sidecarEntry = makeDefaultScriptEntry("admin-task.ps1", 256);
    std::string sidecarErr;
    TEST_ASSERT_TRUE(applySidecarJson(
        sidecarEntry,
        R"({"os":"windows","admin":true,"mode":"drive","openShell":"active_window","autoApproveUac":true})",
        sidecarErr));
    TEST_ASSERT_FALSE(sidecarEntry.autoApproveUac);

    ScriptEntry sidecarRaw = makeDefaultScriptEntry("admin-task.ps1", 256);
    TEST_ASSERT_TRUE(applySidecarJson(
        sidecarRaw,
        R"({"os":"windows","admin":true,"mode":"hid_raw","openShell":"run_dialog","autoApproveUac":true})",
        sidecarErr));
    TEST_ASSERT_FALSE(sidecarRaw.autoApproveUac);

    ScriptEntry sidecarOk = makeDefaultScriptEntry("admin-task.ps1", 256);
    TEST_ASSERT_TRUE(applySidecarJson(
        sidecarOk,
        R"({"os":"windows","admin":true,"mode":"drive","openShell":"run_dialog","autoApproveUac":true})",
        sidecarErr));
    TEST_ASSERT_TRUE(sidecarOk.autoApproveUac);
  }

  // 6. Standalone send_uac_yes is always rejected.
  ActionRequest uacReq{};
  uacReq.actionId = "send_uac_yes";
  uacReq.sessionId = 1;
  TEST_ASSERT_FALSE(dispatcher.submitAction(uacReq, 2000, false, runId, err));
  TEST_ASSERT_FALSE(dispatcher.submitCatalogScript(winAdminAuto, "", uacReq, 2000, false, runId, err));
  TEST_ASSERT_EQUAL_UINT32(0, countCombos(sink, SAK_KEY_LEFT_ALT, 0, 'y'));
}

void test_disable_physical_confirm_tap_bypasses_button_for_normal_actions(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.requireConfirmTap = false;
  cfg.keyDelayMs = 2;
  cfg.shellDelayMs = 100;
  cfg.cmdReadyDelayMs = 100;
  ActionDispatcher dispatcher(executor, cfg, 99);

  std::string runId;
  std::string err;
  ActionEvent ev{};

  // 1. type_test_label starts Typing immediately without AwaitingButton when requireConfirmTap=false.
  TEST_ASSERT_TRUE(
      dispatcher.submitAction(makeTestLabelRequest("No-Button-Label", 1), 1000, false, runId, err));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Typing),
                        static_cast<int>(dispatcher.currentStatus().stage));
  for (uint32_t t = 1000; t <= 1500; t += 2) {
    if (dispatcher.tick(t, ev) && ev.stage == ActionStage::HidReportsSent) {
      break;
    }
  }
  TEST_ASSERT_EQUAL_STRING("No-Button-Label", sink.typed.c_str());

  // 2. Catalog script with entry.confirmButton == true ALSO starts immediately when requireConfirmTap=false.
  sink.typed.clear();
  ScriptEntry diagEntry = makeDefaultScriptEntry("win-net-diag.ps1", 512);
  diagEntry.confirmButton = true;  // Default sidecar value!
  ActionRequest catReq{};
  catReq.actionId = "run_catalog_script";
  catReq.sessionId = 1;
  catReq.appendEnter = true;
  TEST_ASSERT_TRUE_MESSAGE(
      dispatcher.submitCatalogScript(diagEntry, "", catReq, 2000, false, runId, err), err.c_str());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::DeliveringShell),
                        static_cast<int>(dispatcher.currentStatus().stage));
}

void test_usb_write_requires_safe_eject_and_faults_on_remount_failure(void) {
  ModeController modeCtrl;
  std::string err;

  // 1. Direct BleEdit <-> UsbWrite transitions must be rejected; must route via Run.
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::BleEdit, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_FALSE(modeCtrl.beginTransition(DeviceMode::UsbWrite, false, err));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::BleEdit),
                        static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));

  // 2. Enter UsbWrite from Run (draining in-flight MSC callbacks before commit).
  TEST_ASSERT_TRUE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::UsbWrite, false, err));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run),
                        static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_FALSE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_FALSE(modeCtrl.commitTransition(true));
  modeCtrl.exitMscCallback();
  TEST_ASSERT_TRUE(modeCtrl.canCompleteDrain());
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::UsbWrite),
                        static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_FALSE(modeCtrl.hostSafeEjected());

  // 3. BLE disconnect during UsbWrite must NOT yank media away from host PC.
  TEST_ASSERT_FALSE(modeCtrl.onBleDisconnectedDuringEdit());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::UsbWrite),
                        static_cast<int>(modeCtrl.publishedMode()));

  // 4. Exiting UsbWrite -> Run WITHOUT host safe-eject is refused cleanly.
  TEST_ASSERT_FALSE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  TEST_ASSERT_EQUAL_STRING("Safely eject drive on PC first", err.c_str());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::UsbWrite),
                        static_cast<int>(modeCtrl.publishedMode()));

  // Direct UsbWrite -> BleEdit is also refused even after safe-eject.
  modeCtrl.onHostSafeEject();
  TEST_ASSERT_TRUE(modeCtrl.hostSafeEjected());
  TEST_ASSERT_FALSE(modeCtrl.beginTransition(DeviceMode::BleEdit, false, err));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::UsbWrite),
                        static_cast<int>(modeCtrl.publishedMode()));

  // 5. With hostSafeEjected == true and callbacks drained, UsbWrite -> Run commits cleanly.
  TEST_ASSERT_TRUE(modeCtrl.tryEnterMscCallback());
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  TEST_ASSERT_FALSE(modeCtrl.commitTransition(true));
  modeCtrl.exitMscCallback();
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::Run),
                        static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_FALSE(modeCtrl.hostSafeEjected());

  // 6. Failed remount on UsbWrite -> Run transitions to SdFault and blocks edit/write modes.
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::UsbWrite, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(true));
  modeCtrl.onHostSafeEject();
  TEST_ASSERT_TRUE(modeCtrl.beginTransition(DeviceMode::Run, false, err));
  TEST_ASSERT_TRUE(modeCtrl.commitTransition(false));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DeviceMode::SdFault),
                        static_cast<int>(modeCtrl.publishedMode()));
  TEST_ASSERT_FALSE(modeCtrl.beginTransition(DeviceMode::UsbWrite, false, err));
  TEST_ASSERT_FALSE(modeCtrl.beginTransition(DeviceMode::BleEdit, false, err));
}

void test_ducky_script_parser_and_macro_execution_with_abort(void) {
  TEST_ASSERT_TRUE(isSupportedScriptFile("demo-macro.ducky"));
  TEST_ASSERT_TRUE(isSafeEditablePath("/scripts/demo-macro.ducky"));
  const ScriptEntry entry = makeDefaultScriptEntry("demo-macro.ducky", 256);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ExecMode::HidMacro), static_cast<int>(entry.mode));
  TEST_ASSERT_EQUAL_STRING("hid_macro", execModeToString(entry.mode));

  const std::string ducky =
      "# Header comment line\r\n"
      "####### Section divider comment #######\r\n"
      "REM Demo macro with pauses and combos\r\n"
      "DEFAULT_DELAY 50\r\n"
      "CTRL-ALT DELETE\r\n"
      "DELAY 500\r\n"
      "STRINGLN Hi\r\n"
      "TAB\r\n"
      "REPEAT 2\r\n";

  std::vector<HidMacroStep> steps;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(parseDuckyScript(ducky, steps, err), err.c_str());
  // Expected:
  // 0: CTRL+ALT+DEL
  // 1: DELAY 500
  // 2: DELAY 50 (default)
  // 3: STRING "Hi"
  // 4: ENTER
  // 5: DELAY 50 (default)
  // 6: TAB
  // 7: DELAY 50 + 8: TAB (repeat 1)
  // 9: DELAY 50 + 10: TAB (repeat 2)
  TEST_ASSERT_EQUAL_UINT32(11, static_cast<uint32_t>(steps.size()));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(MacroOpKind::KeyCombo), static_cast<int>(steps[0].kind));
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_CTRL, steps[0].mod1);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_ALT, steps[0].mod2);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_DELETE, steps[0].key);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(MacroOpKind::DelayMs), static_cast<int>(steps[1].kind));
  TEST_ASSERT_EQUAL_UINT32(500, steps[1].delayMs);

  // Execute via ActionDispatcher with requireConfirmTap=false and verify timing + completion.
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.requireConfirmTap = false;
  cfg.keyDelayMs = 10;
  ActionDispatcher dispatcher(executor, cfg, 77);

  ActionRequest req{};
  req.actionId = "run_catalog_script";
  req.sessionId = 1;
  std::string runId;
  TEST_ASSERT_TRUE_MESSAGE(
      dispatcher.submitCatalogScript(entry, ducky, req, 1000, false, runId, err), err.c_str());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Typing),
                        static_cast<int>(dispatcher.currentStatus().stage));

  ActionEvent evt{};
  bool completed = false;
  for (uint32_t t = 1000; t <= 3000; t += 10) {
    while (dispatcher.tick(t, evt)) {
      if (evt.stage == ActionStage::HidReportsSent) {
        completed = true;
      }
    }
    if (completed) {
      break;
    }
  }
  TEST_ASSERT_TRUE(completed);
  TEST_ASSERT_EQUAL_STRING("Hi", sink.typed.c_str());
  // Combos: CTRL+ALT+DEL, ENTER (from STRINGLN), TAB, TAB, TAB -> 5 combos.
  TEST_ASSERT_EQUAL_UINT32(5, static_cast<uint32_t>(sink.combos.size()));
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_CTRL, sink.combos[0].m1);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_ALT, sink.combos[0].m2);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_DELETE, sink.combos[0].key);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_RETURN, sink.combos[1].key);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_TAB, sink.combos[2].key);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_TAB, sink.combos[4].key);

  // Mid-delay abort cancels immediately without typing subsequent STRING.
  sink.typed.clear();
  sink.combos.clear();
  const std::string slowMacro = "DELAY 5000\nSTRING NEVER_TYPE_THIS\n";
  TEST_ASSERT_TRUE_MESSAGE(
      dispatcher.submitCatalogScript(entry, slowMacro, req, 4000, false, runId, err), err.c_str());
  (void)dispatcher.tick(4000, evt);  // starts 5000ms delay
  TEST_ASSERT_TRUE(dispatcher.abortRun(runId, "Aborted mid-delay"));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ActionStage::Aborted),
                        static_cast<int>(dispatcher.currentStatus().stage));
  TEST_ASSERT_EQUAL_STRING("", sink.typed.c_str());
}

void test_send_key_combo_action_and_standalone_uac_rejection(void) {
  RecordingHidSink sink;
  HidExecutor executor(sink);
  AppConfig cfg = defaultAppConfig();
  cfg.requireConfirmTap = false;
  cfg.keyDelayMs = 10;
  ActionDispatcher dispatcher(executor, cfg, 88);

  // 1. CTRL+ALT+DELETE executes cleanly.
  ActionRequest req{};
  req.actionId = "send_key_combo";
  req.sessionId = 1;
  req.params.push_back({"combo", "CTRL+ALT+DELETE"});
  std::string runId;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(dispatcher.submitAction(req, 100, false, runId, err), err.c_str());

  ActionEvent evt{};
  bool done = false;
  for (uint32_t t = 100; t <= 200; t += 10) {
    while (dispatcher.tick(t, evt)) {
      if (evt.stage == ActionStage::HidReportsSent) {
        done = true;
      }
    }
    if (done) {
      break;
    }
  }
  TEST_ASSERT_TRUE(done);
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(sink.combos.size()));
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_CTRL, sink.combos[0].m1);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_LEFT_ALT, sink.combos[0].m2);
  TEST_ASSERT_EQUAL_UINT8(SAK_KEY_DELETE, sink.combos[0].key);

  // 2. Standalone ALT+Y is rejected by safety invariant.
  ActionRequest uacReq{};
  uacReq.actionId = "send_key_combo";
  uacReq.sessionId = 1;
  uacReq.params.push_back({"combo", "ALT+Y"});
  TEST_ASSERT_FALSE(dispatcher.submitAction(uacReq, 300, false, runId, err));
  TEST_ASSERT_EQUAL_STRING("Standalone UAC approval is not supported", err.c_str());

  // 3. Invalid key token is rejected cleanly.
  ActionRequest badReq{};
  badReq.actionId = "send_key_combo";
  badReq.sessionId = 1;
  badReq.params.push_back({"combo", "CTRL+BOGUSKEY"});
  TEST_ASSERT_FALSE(dispatcher.submitAction(badReq, 400, false, runId, err));
}

void test_nested_subfolder_scripts_and_windows_backslash_join(void) {
  TEST_ASSERT_TRUE(isSupportedScriptFile("windows/network/win-net-diag.ps1"));
  TEST_ASSERT_TRUE(isSupportedScriptFile("macos/general/demo-macro.ducky"));
  TEST_ASSERT_FALSE(isSupportedScriptFile("a/b/c/d/e/too-deep.ps1"));
  TEST_ASSERT_FALSE(isSupportedScriptFile("windows/../evil.ps1"));
  TEST_ASSERT_FALSE(isSupportedScriptFile("windows/.hidden/a.ps1"));

  const ScriptEntry nestedPs1 = makeDefaultScriptEntry("windows/network/win-net-diag.ps1", 512);
  TEST_ASSERT_EQUAL_STRING("win-net-diag", nestedPs1.name.c_str());
  TEST_ASSERT_EQUAL_STRING("windows/network/win-net-diag.ps1", nestedPs1.filename.c_str());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ExecMode::Drive), static_cast<int>(nestedPs1.mode));

  const ScriptEntry nestedBat = makeDefaultScriptEntry("windows/tools/check.bat", 128);
  BuiltCommand built{};
  std::string err;
  AppConfig cfg = defaultAppConfig();
  TEST_ASSERT_TRUE_MESSAGE(
      buildExecutionCommand(nestedBat, cfg, {}, "", true, false,
                            TransportOrigin::BleSingleSession, built, err),
      err.c_str());
  TEST_ASSERT_NOT_EQUAL(std::string::npos,
                        built.payloadToType.find("scripts\\windows\\tools\\check.bat"));
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_vector_single_chunk_20b);
  RUN_TEST(test_vector_multi_chunk_20b_escaped_json);
  RUN_TEST(test_vector_exact_wire_limit_ok);
  RUN_TEST(test_vector_multi_chunk_180b_negotiated_m2);
  RUN_TEST(test_vector_wire_limit_exceeded);
  RUN_TEST(test_vector_missing_chunk_seq_gap);
  RUN_TEST(test_vector_out_of_order_chunk);
  RUN_TEST(test_vector_malformed_short_frame);
  RUN_TEST(test_vector_timeout_after_5000ms);
  RUN_TEST(test_vector_disconnect_resets_state);
  RUN_TEST(test_ble_framing_start_mid_message_and_mismatched_msgid);
  RUN_TEST(test_app_config_defaults_and_clamping);
  RUN_TEST(test_ble_tx_pacer_bounds_and_pacing);
  RUN_TEST(test_type_test_label_happy_path_no_enter);
  RUN_TEST(test_held_button_must_release_before_confirming);
  RUN_TEST(test_queued_submit_action_discarded_on_disconnect_before_dispatch);
  RUN_TEST(test_type_test_label_rejects_multiline_and_oversize);
  RUN_TEST(test_disconnect_during_confirm_and_typing_cancels_no_replay);
  RUN_TEST(test_single_run_lock_and_physical_abort);
  RUN_TEST(test_mode_controller_commit_before_publish_and_drain);
  RUN_TEST(test_script_catalog_defaults_and_path_traversal);
  RUN_TEST(test_hid_executor_timing_enter_and_abort);
  RUN_TEST(test_mode_controller_try_enter_msc_callback_and_drain);
  RUN_TEST(test_confirm_button_rejects_already_expired_run_before_tick);
  RUN_TEST(test_unready_hid_sink_reports_error_not_sent);
  RUN_TEST(test_ble_edit_limits_separated);
  RUN_TEST(test_deletable_path_blocks_protected_files);
  RUN_TEST(test_ble_edit_disconnect_cleanup_and_commit_before_publish);
  RUN_TEST(test_negotiated_chunk_bytes_clamping);
  RUN_TEST(test_ble_tx_pacer_streaming_large_response_20b);
  RUN_TEST(test_session_command_queue_byte_cap_and_accounting);
  RUN_TEST(test_command_builder_win_ps1_marker_and_no_bypass);
  RUN_TEST(test_command_builder_win_bat_rejects_metacharacters);
  RUN_TEST(test_command_builder_linux_hid_b64_mktemp_and_limit);
  RUN_TEST(test_multiline_normalization_and_trailing_newline_safety);
  RUN_TEST(test_opt_in_auto_uac_flow_single_attempt_and_separate_reporting);
  RUN_TEST(test_opt_in_auto_uac_abort_and_disconnect_cancels_unsent_alt_y);
  RUN_TEST(test_auto_uac_disallowed_on_quick_type_non_admin_linux_and_mqtt_group);
  RUN_TEST(test_disable_physical_confirm_tap_bypasses_button_for_normal_actions);
  RUN_TEST(test_usb_write_requires_safe_eject_and_faults_on_remount_failure);
  RUN_TEST(test_ducky_script_parser_and_macro_execution_with_abort);
  RUN_TEST(test_send_key_combo_action_and_standalone_uac_rejection);
  RUN_TEST(test_nested_subfolder_scripts_and_windows_backslash_join);
  return UNITY_END();
}
