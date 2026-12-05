#include "ble_framing.h"

#include <algorithm>
#include <limits>

namespace {

constexpr uint8_t kAllowedFlagMask = BLE_FRAME_FLAG_START | BLE_FRAME_FLAG_END;

}  // namespace

const char* frameErrorCodeToString(FrameErrorCode code) {
  switch (code) {
    case FrameErrorCode::None:
      return "NONE";
    case FrameErrorCode::Malformed:
      return "FRAME_MALFORMED";
    case FrameErrorCode::SeqError:
      return "FRAME_SEQ_ERROR";
    case FrameErrorCode::TooLarge:
      return "FRAME_TOO_LARGE";
    case FrameErrorCode::Timeout:
      return "FRAME_TIMEOUT";
  }
  return "FRAME_MALFORMED";
}

BleFrameDecoder::BleFrameDecoder(size_t maxWireBytes, uint32_t timeoutMs)
    : maxWireBytes_(maxWireBytes), timeoutMs_(timeoutMs) {}

void BleFrameDecoder::reset() {
  active_ = false;
  currentMsgId_ = 0;
  expectedSeq_ = 0;
  lastChunkMs_ = 0;
  buffer_.clear();
}

FrameFeedStatus BleFrameDecoder::feed(const uint8_t* data,
                                      size_t len,
                                      uint32_t nowMs,
                                      std::string& outMsg,
                                      FrameErrorCode& outErr) {
  outMsg.clear();
  outErr = FrameErrorCode::None;

  if (data == nullptr || len < BLE_FRAME_HEADER_BYTES) {
    reset();
    outErr = FrameErrorCode::Malformed;
    return FrameFeedStatus::Error;
  }

  const uint8_t msgId = data[0];
  const uint8_t flags = data[1];
  const uint16_t seq = static_cast<uint16_t>(data[2]) |
                       (static_cast<uint16_t>(data[3]) << 8);

  if ((flags & ~kAllowedFlagMask) != 0) {
    reset();
    outErr = FrameErrorCode::Malformed;
    return FrameFeedStatus::Error;
  }

  const bool isStart = (flags & BLE_FRAME_FLAG_START) != 0;
  const bool isEnd = (flags & BLE_FRAME_FLAG_END) != 0;
  const size_t payloadLen = len - BLE_FRAME_HEADER_BYTES;

  if (active_ && timeoutMs_ > 0 &&
      static_cast<uint32_t>(nowMs - lastChunkMs_) >= timeoutMs_) {
    if (!isStart) {
      reset();
      outErr = FrameErrorCode::Timeout;
      return FrameFeedStatus::Error;
    }
    reset();
  }

  if (!active_) {
    if (!isStart) {
      reset();
      outErr = FrameErrorCode::Malformed;
      return FrameFeedStatus::Error;
    }
    if (seq != 0) {
      reset();
      outErr = FrameErrorCode::SeqError;
      return FrameFeedStatus::Error;
    }
    if (payloadLen > maxWireBytes_) {
      reset();
      outErr = FrameErrorCode::TooLarge;
      return FrameFeedStatus::Error;
    }

    active_ = true;
    currentMsgId_ = msgId;
    expectedSeq_ = 1;
    lastChunkMs_ = nowMs;
    buffer_.assign(reinterpret_cast<const char*>(data + BLE_FRAME_HEADER_BYTES), payloadLen);
  } else {
    if (isStart) {
      reset();
      outErr = FrameErrorCode::Malformed;
      return FrameFeedStatus::Error;
    }
    if (msgId != currentMsgId_ || seq != expectedSeq_) {
      reset();
      outErr = FrameErrorCode::SeqError;
      return FrameFeedStatus::Error;
    }
    if (payloadLen > maxWireBytes_ || buffer_.size() > maxWireBytes_ - payloadLen) {
      reset();
      outErr = FrameErrorCode::TooLarge;
      return FrameFeedStatus::Error;
    }
    if (!isEnd && expectedSeq_ == std::numeric_limits<uint16_t>::max()) {
      reset();
      outErr = FrameErrorCode::SeqError;
      return FrameFeedStatus::Error;
    }

    buffer_.append(reinterpret_cast<const char*>(data + BLE_FRAME_HEADER_BYTES), payloadLen);
    expectedSeq_ = static_cast<uint16_t>(expectedSeq_ + 1);
    lastChunkMs_ = nowMs;
  }

  if (isEnd) {
    outMsg = std::move(buffer_);
    reset();
    return FrameFeedStatus::Complete;
  }

  return FrameFeedStatus::Incomplete;
}

bool BleFrameDecoder::checkTimeout(uint32_t nowMs, FrameErrorCode& outErr) {
  if (!active_) {
    outErr = FrameErrorCode::None;
    return false;
  }
  if (timeoutMs_ > 0 && static_cast<uint32_t>(nowMs - lastChunkMs_) >= timeoutMs_) {
    reset();
    outErr = FrameErrorCode::Timeout;
    return true;
  }
  outErr = FrameErrorCode::None;
  return false;
}

std::vector<std::vector<uint8_t>> encodeBleFrames(uint8_t msgId,
                                                  const std::string& payload,
                                                  size_t chunkMaxBytes,
                                                  size_t maxWireBytes) {
  std::vector<std::vector<uint8_t>> frames;
  if (chunkMaxBytes <= BLE_FRAME_HEADER_BYTES || payload.size() > maxWireBytes) {
    return frames;
  }

  const size_t maxPayloadPerChunk = chunkMaxBytes - BLE_FRAME_HEADER_BYTES;
  const size_t totalBytes = payload.size();
  const size_t chunkCount = totalBytes == 0 ? 1 : ((totalBytes + maxPayloadPerChunk - 1) / maxPayloadPerChunk);

  if (chunkCount > static_cast<size_t>(std::numeric_limits<uint16_t>::max()) + 1) {
    return frames;
  }

  frames.reserve(chunkCount);
  size_t offset = 0;
  for (size_t i = 0; i < chunkCount; ++i) {
    const size_t remaining = totalBytes - offset;
    const size_t sliceLen = std::min(remaining, maxPayloadPerChunk);

    uint8_t flags = 0;
    if (i == 0) {
      flags |= BLE_FRAME_FLAG_START;
    }
    if (i + 1 == chunkCount) {
      flags |= BLE_FRAME_FLAG_END;
    }

    const uint16_t seq = static_cast<uint16_t>(i);
    std::vector<uint8_t> frame;
    frame.reserve(BLE_FRAME_HEADER_BYTES + sliceLen);
    frame.push_back(msgId);
    frame.push_back(flags);
    frame.push_back(static_cast<uint8_t>(seq & 0xFF));
    frame.push_back(static_cast<uint8_t>((seq >> 8) & 0xFF));
    frame.insert(frame.end(),
                 reinterpret_cast<const uint8_t*>(payload.data() + offset),
                 reinterpret_cast<const uint8_t*>(payload.data() + offset + sliceLen));
    frames.push_back(std::move(frame));
    offset += sliceLen;
  }

  return frames;
}

BleTxPacer::BleTxPacer(size_t chunkMaxBytes,
                       size_t maxWireBytes,
                       uint32_t pacingIntervalMs,
                       size_t maxQueuedEvents)
    : chunkMaxBytes_(chunkMaxBytes > BLE_FRAME_HEADER_BYTES ? chunkMaxBytes : BLE_BASELINE_CHUNK_BYTES),
      maxWireBytes_(maxWireBytes),
      pacingIntervalMs_(pacingIntervalMs),
      maxQueuedEvents_(maxQueuedEvents) {}

void BleTxPacer::setChunkMaxBytes(size_t chunkMaxBytes) {
  if (chunkMaxBytes > BLE_FRAME_HEADER_BYTES) {
    chunkMaxBytes_ = chunkMaxBytes;
  }
}

void BleTxPacer::setMaxWireBytes(size_t maxWireBytes) {
  maxWireBytes_ = maxWireBytes;
}

bool BleTxPacer::enqueueResponse(const std::string& msg) {
  if (msg.size() > maxWireBytes_ || chunkMaxBytes_ <= BLE_FRAME_HEADER_BYTES) {
    return false;
  }
  if (hasPendingResponse_) {
    return false;
  }
  pendingResponse_ = msg;
  hasPendingResponse_ = true;
  return true;
}

bool BleTxPacer::enqueueEvent(const std::string& msg) {
  if (maxQueuedEvents_ == 0 || msg.size() > maxWireBytes_ || chunkMaxBytes_ <= BLE_FRAME_HEADER_BYTES) {
    return false;
  }
  if (queuedEvents_.size() >= maxQueuedEvents_) {
    queuedEvents_.pop_front();
  }
  queuedEvents_.push_back(msg);
  return true;
}

bool BleTxPacer::promoteNextMessage() {
  std::string nextMsg;
  if (hasPendingResponse_) {
    nextMsg = std::move(pendingResponse_);
    pendingResponse_.clear();
    pendingResponse_.shrink_to_fit();
    hasPendingResponse_ = false;
  } else if (!queuedEvents_.empty()) {
    nextMsg = std::move(queuedEvents_.front());
    queuedEvents_.pop_front();
  } else {
    return false;
  }

  if (chunkMaxBytes_ <= BLE_FRAME_HEADER_BYTES || nextMsg.size() > maxWireBytes_) {
    return false;
  }

  const size_t maxPayloadPerChunk = chunkMaxBytes_ - BLE_FRAME_HEADER_BYTES;
  const size_t totalBytes = nextMsg.size();
  const size_t chunkCount =
      totalBytes == 0 ? 1 : ((totalBytes + maxPayloadPerChunk - 1) / maxPayloadPerChunk);
  if (chunkCount > static_cast<size_t>(std::numeric_limits<uint16_t>::max()) + 1) {
    return false;
  }

  activeMsgId_ = nextMsgId_;
  nextMsgId_ = static_cast<uint8_t>(nextMsgId_ + 1);
  activePayload_ = std::move(nextMsg);
  activeOffset_ = 0;
  activeSeq_ = 0;
  activeChunkMaxBytes_ = chunkMaxBytes_;
  activeMessageOpen_ = true;
  return true;
}

bool BleTxPacer::popNextChunk(uint32_t nowMs, std::vector<uint8_t>& outChunk) {
  outChunk.clear();
  if (!hasPending()) {
    return false;
  }

  if (hasSentAny_ && pacingIntervalMs_ > 0 &&
      static_cast<uint32_t>(nowMs - lastTxMs_) < pacingIntervalMs_) {
    return false;
  }

  while (!activeMessageOpen_) {
    if (!promoteNextMessage()) {
      return false;
    }
  }

  const size_t maxPayloadPerChunk = activeChunkMaxBytes_ - BLE_FRAME_HEADER_BYTES;
  const size_t totalBytes = activePayload_.size();
  const size_t remaining = totalBytes - activeOffset_;
  const size_t sliceLen = std::min(remaining, maxPayloadPerChunk);

  uint8_t flags = 0;
  if (activeSeq_ == 0) {
    flags |= BLE_FRAME_FLAG_START;
  }
  const bool isLast = (activeOffset_ + sliceLen >= totalBytes);
  if (isLast) {
    flags |= BLE_FRAME_FLAG_END;
  }

  outChunk.reserve(BLE_FRAME_HEADER_BYTES + sliceLen);
  outChunk.push_back(activeMsgId_);
  outChunk.push_back(flags);
  outChunk.push_back(static_cast<uint8_t>(activeSeq_ & 0xFF));
  outChunk.push_back(static_cast<uint8_t>((activeSeq_ >> 8) & 0xFF));
  if (sliceLen > 0) {
    const auto* ptr = reinterpret_cast<const uint8_t*>(activePayload_.data() + activeOffset_);
    outChunk.insert(outChunk.end(), ptr, ptr + sliceLen);
  }

  activeOffset_ += sliceLen;
  if (isLast) {
    activeMessageOpen_ = false;
    activePayload_.clear();
    activePayload_.shrink_to_fit();
    activeOffset_ = 0;
    activeSeq_ = 0;
  } else {
    activeSeq_ = static_cast<uint16_t>(activeSeq_ + 1);
  }

  hasSentAny_ = true;
  lastTxMs_ = nowMs;
  return true;
}

void BleTxPacer::clearOnDisconnect() {
  activeMessageOpen_ = false;
  activeMsgId_ = 0;
  activePayload_.clear();
  activePayload_.shrink_to_fit();
  activeOffset_ = 0;
  activeSeq_ = 0;
  activeChunkMaxBytes_ = chunkMaxBytes_;
  hasPendingResponse_ = false;
  pendingResponse_.clear();
  pendingResponse_.shrink_to_fit();
  queuedEvents_.clear();
  hasSentAny_ = false;
  lastTxMs_ = 0;
}

bool BleTxPacer::hasPending() const {
  return activeMessageOpen_ ||
         hasPendingResponse_ ||
         !queuedEvents_.empty();
}
