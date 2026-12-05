#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "sak_constants.h"

// Pure C++ BLE chunk framing, reassembly decoder, and bounded TX pacer.
// Zero Arduino or ESP-IDF headers allowed.

enum class FrameFeedStatus {
  Incomplete,
  Complete,
  Error,
};

enum class FrameErrorCode {
  None,
  Malformed,
  SeqError,
  TooLarge,
  Timeout,
};

const char* frameErrorCodeToString(FrameErrorCode code);

class BleFrameDecoder {
 public:
  explicit BleFrameDecoder(size_t maxWireBytes,
                           uint32_t timeoutMs = BLE_REASSEMBLY_TIMEOUT_MS);

  void reset();

  FrameFeedStatus feed(const uint8_t* data,
                       size_t len,
                       uint32_t nowMs,
                       std::string& outMsg,
                       FrameErrorCode& outErr);

  bool checkTimeout(uint32_t nowMs, FrameErrorCode& outErr);

  bool isActive() const { return active_; }
  void setMaxWireBytes(size_t maxWireBytes) { maxWireBytes_ = maxWireBytes; }
  size_t maxWireBytes() const { return maxWireBytes_; }

 private:
  size_t maxWireBytes_;
  uint32_t timeoutMs_;
  bool active_ = false;
  uint8_t currentMsgId_ = 0;
  uint16_t expectedSeq_ = 0;
  uint32_t lastChunkMs_ = 0;
  std::string buffer_;
};

std::vector<std::vector<uint8_t>> encodeBleFrames(uint8_t msgId,
                                                  const std::string& payload,
                                                  size_t chunkMaxBytes,
                                                  size_t maxWireBytes);

class BleTxPacer {
 public:
  explicit BleTxPacer(size_t chunkMaxBytes = BLE_BASELINE_CHUNK_BYTES,
                      size_t maxWireBytes = MAX_WIRE_MESSAGE_BYTES_M1,
                      uint32_t pacingIntervalMs = BLE_TX_PACING_INTERVAL_MS,
                      size_t maxQueuedEvents = BLE_TX_QUEUE_MAX_EVENTS);

  void setChunkMaxBytes(size_t chunkMaxBytes);
  void setMaxWireBytes(size_t maxWireBytes);
  size_t chunkMaxBytes() const { return chunkMaxBytes_; }
  size_t maxWireBytes() const { return maxWireBytes_; }

  bool enqueueResponse(const std::string& msg);
  bool enqueueEvent(const std::string& msg);

  bool popNextChunk(uint32_t nowMs, std::vector<uint8_t>& outChunk);
  void clearOnDisconnect();

  bool hasPending() const;
  size_t queuedEventCount() const { return queuedEvents_.size(); }
  bool hasQueuedResponse() const { return hasPendingResponse_; }

 private:
  bool promoteNextMessage();

  size_t chunkMaxBytes_;
  size_t maxWireBytes_;
  uint32_t pacingIntervalMs_;
  size_t maxQueuedEvents_;

  uint8_t nextMsgId_ = 1;
  bool hasSentAny_ = false;
  uint32_t lastTxMs_ = 0;

  bool activeMessageOpen_ = false;
  uint8_t activeMsgId_ = 0;
  std::string activePayload_;
  size_t activeOffset_ = 0;
  uint16_t activeSeq_ = 0;
  size_t activeChunkMaxBytes_ = BLE_BASELINE_CHUNK_BYTES;

  bool hasPendingResponse_ = false;
  std::string pendingResponse_;
  std::deque<std::string> queuedEvents_;
};
