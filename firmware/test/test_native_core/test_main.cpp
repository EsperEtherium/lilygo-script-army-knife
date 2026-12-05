#include <unity.h>

#include <ArduinoJson.h>

#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "app_config.h"
#include "ble_framing.h"
#include "sak_constants.h"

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

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_vector_single_chunk_20b);
  RUN_TEST(test_vector_multi_chunk_20b_escaped_json);
  RUN_TEST(test_vector_exact_wire_limit_ok);
  RUN_TEST(test_vector_wire_limit_exceeded);
  RUN_TEST(test_vector_missing_chunk_seq_gap);
  RUN_TEST(test_vector_out_of_order_chunk);
  RUN_TEST(test_vector_malformed_short_frame);
  RUN_TEST(test_vector_timeout_after_5000ms);
  RUN_TEST(test_vector_disconnect_resets_state);
  RUN_TEST(test_ble_framing_start_mid_message_and_mismatched_msgid);
  RUN_TEST(test_app_config_defaults_and_clamping);
  RUN_TEST(test_ble_tx_pacer_bounds_and_pacing);
  return UNITY_END();
}
