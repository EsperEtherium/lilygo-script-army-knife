#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "action_dispatcher.h"
#include "ble_framing.h"
#include "file_codec.h"
#include "sak_constants.h"

class NimBLEServer;
class NimBLECharacteristic;

// Thread-safe, non-blocking NimBLE GATT service for Milestone 1.
// All NimBLE callbacks run on the NimBLE FreeRTOS task and ONLY synchronize
// flags/queues into loop()-owned state; ActionDispatcher/HidExecutor/DisplayUi
// are never invoked inside NimBLE callbacks.
class BleService {
 public:
  struct Callbacks {
    std::function<void(uint32_t sessionId, const std::string& json)> onCommand;
    std::function<void(uint32_t disconnectedSessionId)> onSessionDisconnected;
    std::function<void(uint32_t passkey)> onPasskeyGenerated;
  };

  BleService();
  ~BleService();
  BleService(const BleService&) = delete;
  BleService& operator=(const BleService&) = delete;

  void begin(const std::string& deviceName, Callbacks cbs);
  void openPairingWindow(uint32_t nowMs, uint32_t durationMs = 60000);
  bool isPairingWindowOpen(uint32_t nowMs, uint8_t& outSecsLeft) const;
  bool isConnectedAndAuthenticated() const;
  uint32_t activeSessionId() const;
  size_t bondCount() const;
  uint32_t currentPasskey() const;

  uint16_t negotiatedMtu() const;
  size_t activeChunkMaxBytes() const;
  size_t maxSupportedChunkBytes() const;
  bool setActiveChunkMaxBytes(size_t requestedBytes,
                              size_t& outAppliedBytes,
                              std::string& outErr);

  void queueResponseJson(const std::string& json);
  void queueEventJson(const std::string& json);
  void clearAllBonds();

  void drainPendingDisconnects();
  void tick(uint32_t nowMs);

 private:
  class ServerCallbacks;
  class CharCallbacks;
  friend class ServerCallbacks;
  friend class CharCallbacks;

  void expirePairingWindowLocked(uint32_t nowMs);
  bool isPairingWindowActiveLocked(uint32_t nowMs) const;
  void enqueueFrameErrorLocked(FrameErrorCode errCode);

  Callbacks cbs_{};
  NimBLEServer* pServer_ = nullptr;
  NimBLECharacteristic* pTxChar_ = nullptr;
  NimBLECharacteristic* pRxChar_ = nullptr;
  std::unique_ptr<ServerCallbacks> serverCallbacks_;
  std::unique_ptr<CharCallbacks> charCallbacks_;

  mutable std::mutex mu_;
  std::atomic<bool> initialized_{false};
  bool connected_ = false;
  uint16_t activeConnHandle_ = 0xFFFF;
  uint32_t nextSessionId_ = 0;
  uint32_t connectStartedMs_ = 0;
  bool rejectAuthThisConn_ = false;
  uint16_t negotiatedMtu_ = 23;

  std::atomic<uint32_t> activeSessionId_{0};
  std::atomic<bool> connAuthenticatedAndBonded_{false};
  std::atomic<bool> rxSubscribed_{false};
  std::atomic<uint32_t> currentPasskey_{0};
  std::atomic<bool> hasPendingDisconnect_{false};

  bool pairingWindowOpen_ = false;
  uint32_t pairingWindowStartMs_ = 0;
  uint32_t pairingWindowDurationMs_ = 60000;

  bool pendingPasskeyNotice_ = false;
  uint32_t pendingPasskeyValue_ = 0;
  std::deque<uint32_t> pendingDisconnectSessions_;

  BleFrameDecoder decoder_{MAX_WIRE_MESSAGE_BYTES_M2, BLE_REASSEMBLY_TIMEOUT_MS};
  BleTxPacer txPacer_{BLE_BASELINE_CHUNK_BYTES,
                      MAX_WIRE_MESSAGE_BYTES_M2,
                      BLE_TX_PACING_INTERVAL_MS,
                      BLE_TX_QUEUE_MAX_EVENTS};
  SessionCommandQueue cmdQueue_{4, SessionCommandQueue::kDefaultMaxTotalBytes};
};
