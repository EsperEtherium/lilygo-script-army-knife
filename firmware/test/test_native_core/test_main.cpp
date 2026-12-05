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
  void sendCombo(uint8_t m1, uint8_t m2, uint8_t key) override {
    combos.push_back({m1, m2, key});
  }
  void releaseAll() override { ++releaseAllCount; }

  struct ComboCall {
    uint8_t m1;
    uint8_t m2;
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
  TEST_ASSERT_FALSE(isSafeEditablePath("/scripts/sub/x.ps1"));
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
  return UNITY_END();
}
