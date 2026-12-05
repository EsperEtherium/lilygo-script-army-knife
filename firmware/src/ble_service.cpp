#include "ble_service.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_system.h>

#include <utility>
#include <vector>

namespace {

constexpr uint32_t kUnauthIdleTimeoutMs = 12000;
constexpr size_t kMaxGapDeviceNameLen = 29;

bool isAuthorizedConnDesc(const ble_gap_conn_desc& desc) {
  return desc.sec_state.encrypted != 0 &&
         desc.sec_state.authenticated != 0 &&
         desc.sec_state.bonded != 0;
}

std::string clampBleDeviceName(const std::string& name) {
  if (name.empty()) {
    return "ScriptKnife";
  }
  if (name.size() <= kMaxGapDeviceNameLen) {
    return name;
  }
  return name.substr(0, kMaxGapDeviceNameLen);
}

}  // namespace

class BleService::ServerCallbacks : public NimBLEServerCallbacks {
 public:
  explicit ServerCallbacks(BleService* owner) : owner_(owner) {}

  void onConnect(NimBLEServer* pServer, ble_gap_conn_desc* desc) override {
    if (owner_ == nullptr || desc == nullptr) {
      return;
    }

    bool rejectDuplicate = false;
    {
      std::lock_guard<std::mutex> lock(owner_->mu_);
      if (owner_->connected_) {
        rejectDuplicate = true;
      } else {
        owner_->connected_ = true;
        owner_->activeConnHandle_ = desc->conn_handle;
        owner_->connectStartedMs_ = static_cast<uint32_t>(millis());
        owner_->rejectAuthThisConn_ = false;
        owner_->nextSessionId_ =
            (owner_->nextSessionId_ + 1U == 0U) ? 1U : (owner_->nextSessionId_ + 1U);
        owner_->activeSessionId_.store(owner_->nextSessionId_, std::memory_order_release);
        owner_->connAuthenticatedAndBonded_.store(false, std::memory_order_release);
        owner_->rxSubscribed_.store(false, std::memory_order_release);
        owner_->negotiatedMtu_ = 23;
        owner_->decoder_.reset();
        owner_->txPacer_.clearOnDisconnect();
        owner_->txPacer_.setChunkMaxBytes(BLE_BASELINE_CHUNK_BYTES);
      }
    }

    if (rejectDuplicate && pServer != nullptr) {
      pServer->disconnect(desc->conn_handle);
    }
  }

  void onDisconnect(NimBLEServer* /*pServer*/, ble_gap_conn_desc* desc) override {
    if (owner_ == nullptr || desc == nullptr) {
      return;
    }

    std::lock_guard<std::mutex> lock(owner_->mu_);
    if (!owner_->connected_ || desc->conn_handle != owner_->activeConnHandle_) {
      return;
    }

    const uint32_t disconnectedSid = owner_->activeSessionId_.load(std::memory_order_acquire);
    owner_->connected_ = false;
    owner_->activeConnHandle_ = BLE_HS_CONN_HANDLE_NONE;
    owner_->connAuthenticatedAndBonded_.store(false, std::memory_order_release);
    owner_->rxSubscribed_.store(false, std::memory_order_release);
    owner_->activeSessionId_.store(0, std::memory_order_release);
    owner_->currentPasskey_.store(0, std::memory_order_release);
    owner_->rejectAuthThisConn_ = false;
    owner_->pendingPasskeyNotice_ = false;
    owner_->negotiatedMtu_ = 23;
    owner_->decoder_.reset();
    owner_->txPacer_.clearOnDisconnect();
    owner_->txPacer_.setChunkMaxBytes(BLE_BASELINE_CHUNK_BYTES);

    if (disconnectedSid != 0U) {
      owner_->cmdQueue_.discardSession(disconnectedSid);
      owner_->pendingDisconnectSessions_.push_back(disconnectedSid);
      owner_->hasPendingDisconnect_.store(true, std::memory_order_release);
    }
  }

  uint32_t onPassKeyRequest() override {
    if (owner_ == nullptr) {
      return 0;
    }

    uint16_t connToDisconnect = BLE_HS_CONN_HANDLE_NONE;
    {
      std::lock_guard<std::mutex> lock(owner_->mu_);
      const uint32_t nowMs = static_cast<uint32_t>(millis());
      owner_->expirePairingWindowLocked(nowMs);
      if (!owner_->connected_ || !owner_->isPairingWindowActiveLocked(nowMs)) {
        owner_->rejectAuthThisConn_ = true;
        owner_->currentPasskey_.store(0, std::memory_order_release);
        connToDisconnect = owner_->activeConnHandle_;
      } else {
        // Non-zero 6-digit passkey (100000..999999) so 0 remains the waiting sentinel.
        const uint32_t pin = 100000UL + (esp_random() % 900000UL);
        owner_->currentPasskey_.store(pin, std::memory_order_release);
        owner_->pendingPasskeyValue_ = pin;
        owner_->pendingPasskeyNotice_ = true;
        return pin;
      }
    }

    if (connToDisconnect != BLE_HS_CONN_HANDLE_NONE && owner_->pServer_ != nullptr) {
      owner_->pServer_->disconnect(connToDisconnect);
    }
    return 0;
  }

  bool onConfirmPIN(uint32_t /*pin*/) override {
    // IO capability is BLE_HS_IO_DISPLAY_ONLY; numeric comparison is never accepted.
    return false;
  }

  void onAuthenticationComplete(ble_gap_conn_desc* desc) override {
    if (owner_ == nullptr || desc == nullptr) {
      return;
    }

    bool shouldDisconnect = false;
    bool shouldDeleteBond = false;
    uint16_t connHandle = desc->conn_handle;
    NimBLEAddress peerAddr(desc->peer_id_addr);

    {
      std::lock_guard<std::mutex> lock(owner_->mu_);
      if (!owner_->connected_ || desc->conn_handle != owner_->activeConnHandle_) {
        shouldDisconnect = true;
      } else if (!isAuthorizedConnDesc(*desc) || owner_->rejectAuthThisConn_) {
        owner_->connAuthenticatedAndBonded_.store(false, std::memory_order_release);
        owner_->currentPasskey_.store(0, std::memory_order_release);
        owner_->pendingPasskeyNotice_ = false;
        shouldDisconnect = true;
        shouldDeleteBond = (desc->sec_state.bonded != 0);
      } else {
        owner_->connAuthenticatedAndBonded_.store(true, std::memory_order_release);
        if (owner_->pairingWindowOpen_) {
          owner_->pairingWindowOpen_ = false;
          owner_->currentPasskey_.store(0, std::memory_order_release);
          owner_->pendingPasskeyNotice_ = false;
        }
      }
    }

    if (shouldDeleteBond) {
      NimBLEDevice::deleteBond(peerAddr);
    }
    if (shouldDisconnect && owner_->pServer_ != nullptr) {
      owner_->pServer_->disconnect(connHandle);
    }
  }

  void onMTUChange(uint16_t MTU, ble_gap_conn_desc* desc) override {
    if (owner_ == nullptr || desc == nullptr) {
      return;
    }
    std::lock_guard<std::mutex> lock(owner_->mu_);
    if (!owner_->connected_ || desc->conn_handle != owner_->activeConnHandle_) {
      return;
    }
    owner_->negotiatedMtu_ = (MTU >= 23U) ? MTU : 23U;
    const size_t maxAllowed = clampNegotiatedChunkBytes(owner_->negotiatedMtu_);
    if (owner_->txPacer_.chunkMaxBytes() > maxAllowed) {
      owner_->txPacer_.setChunkMaxBytes(maxAllowed);
    }
  }

 private:
  BleService* owner_;
};

class BleService::CharCallbacks : public NimBLECharacteristicCallbacks {
 public:
  explicit CharCallbacks(BleService* owner) : owner_(owner) {}

  void onWrite(NimBLECharacteristic* pCharacteristic, ble_gap_conn_desc* desc) override {
    if (owner_ == nullptr || pCharacteristic != owner_->pTxChar_ || desc == nullptr) {
      return;
    }

    const NimBLEAttValue val = pCharacteristic->getValue();

    bool shouldDisconnect = false;
    uint16_t connHandle = desc->conn_handle;
    {
      std::lock_guard<std::mutex> lock(owner_->mu_);
      // Sample millis() after acquiring mu_ so tick() under mu_ cannot observe
      // an earlier timestamp than lastChunkMs_ and underflow unsigned subtraction.
      const uint32_t rxNowMs = static_cast<uint32_t>(millis());
      if (!owner_->connected_ ||
          desc->conn_handle != owner_->activeConnHandle_ ||
          !owner_->connAuthenticatedAndBonded_.load(std::memory_order_acquire) ||
          owner_->rejectAuthThisConn_ ||
          !isAuthorizedConnDesc(*desc)) {
        shouldDisconnect = true;
      } else {
        const uint32_t sid = owner_->activeSessionId_.load(std::memory_order_acquire);
        if (sid == 0U) {
          shouldDisconnect = true;
        } else {
          std::string decodedMsg;
          FrameErrorCode frameErr = FrameErrorCode::None;
          const FrameFeedStatus status = owner_->decoder_.feed(
              val.data(), val.size(), rxNowMs, decodedMsg, frameErr);
          if (status == FrameFeedStatus::Complete) {
            (void)owner_->cmdQueue_.enqueue(sid, std::move(decodedMsg));
          } else if (status == FrameFeedStatus::Error) {
            owner_->enqueueFrameErrorLocked(frameErr);
          }
        }
      }
    }

    if (shouldDisconnect && owner_->pServer_ != nullptr) {
      owner_->pServer_->disconnect(connHandle);
    }
  }

  void onSubscribe(NimBLECharacteristic* pCharacteristic,
                   ble_gap_conn_desc* desc,
                   uint16_t subValue) override {
    if (owner_ == nullptr || pCharacteristic != owner_->pRxChar_ || desc == nullptr) {
      return;
    }
    if (subValue == 0U) {
      std::lock_guard<std::mutex> lock(owner_->mu_);
      if (owner_->connected_ && desc->conn_handle == owner_->activeConnHandle_) {
        owner_->rxSubscribed_.store(false, std::memory_order_release);
      }
      return;
    }

    bool shouldDisconnect = false;
    bool shouldDeleteBond = false;
    NimBLEAddress peerAddr(desc->peer_id_addr);
    {
      std::lock_guard<std::mutex> lock(owner_->mu_);
      if (!owner_->connected_ || desc->conn_handle != owner_->activeConnHandle_ ||
          owner_->rejectAuthThisConn_) {
        shouldDisconnect = true;
      } else if (desc->sec_state.encrypted != 0 && !isAuthorizedConnDesc(*desc)) {
        shouldDisconnect = true;
        shouldDeleteBond = (desc->sec_state.bonded != 0);
      } else {
        owner_->rxSubscribed_.store(true, std::memory_order_release);
      }
    }

    if (shouldDeleteBond) {
      NimBLEDevice::deleteBond(peerAddr);
    }
    if (shouldDisconnect && owner_->pServer_ != nullptr) {
      owner_->pServer_->disconnect(desc->conn_handle);
    }
  }

 private:
  BleService* owner_;
};

BleService::BleService()
    : serverCallbacks_(std::make_unique<ServerCallbacks>(this)),
      charCallbacks_(std::make_unique<CharCallbacks>(this)) {}

BleService::~BleService() = default;

void BleService::begin(const std::string& deviceName, Callbacks cbs) {
  const std::string safeName = clampBleDeviceName(deviceName);
  {
    std::lock_guard<std::mutex> lock(mu_);
    cbs_ = std::move(cbs);
    pairingWindowOpen_ = false;
    currentPasskey_.store(0, std::memory_order_release);
    pendingPasskeyNotice_ = false;
  }
  initialized_.store(true, std::memory_order_release);

  NimBLEDevice::init(safeName);
  NimBLEDevice::setMTU(247);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
  NimBLEDevice::setSecurityAuth(true, true, true);
  NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
  NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);

  pServer_ = NimBLEDevice::createServer();
  pServer_->setCallbacks(serverCallbacks_.get(), false);
  pServer_->advertiseOnDisconnect(true);

  NimBLEService* pService = pServer_->createService(BLE_SERVICE_UUID);
  pTxChar_ = pService->createCharacteristic(
      BLE_CHAR_TX_UUID,
      NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN);
  pTxChar_->setCallbacks(charCallbacks_.get());

  pRxChar_ = pService->createCharacteristic(
      BLE_CHAR_RX_UUID,
      NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::READ_AUTHEN);
  pRxChar_->setCallbacks(charCallbacks_.get());

  pService->start();
  pServer_->start();

  NimBLEAdvertising* pAdv = NimBLEDevice::getAdvertising();
  pAdv->addServiceUUID(BLE_SERVICE_UUID);
  pAdv->setScanResponse(true);
  pAdv->setName(safeName);
  pAdv->start();
}

void BleService::openPairingWindow(uint32_t nowMs, uint32_t durationMs) {
  bool isConnected = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    pairingWindowOpen_ = true;
    pairingWindowStartMs_ = nowMs;
    pairingWindowDurationMs_ = durationMs;
    currentPasskey_.store(0, std::memory_order_release);
    pendingPasskeyNotice_ = false;
    isConnected = connected_;
  }

  if (!isConnected && pServer_ != nullptr &&
      !NimBLEDevice::getAdvertising()->isAdvertising()) {
    NimBLEDevice::startAdvertising();
  }
}

void BleService::expirePairingWindowLocked(uint32_t nowMs) {
  if (!pairingWindowOpen_) {
    return;
  }
  const int32_t signedDelta = static_cast<int32_t>(nowMs - pairingWindowStartMs_);
  if (signedDelta < 0) {
    return;
  }
  if (static_cast<uint32_t>(signedDelta) >= pairingWindowDurationMs_) {
    pairingWindowOpen_ = false;
    currentPasskey_.store(0, std::memory_order_release);
    pendingPasskeyNotice_ = false;
  }
}

bool BleService::isPairingWindowActiveLocked(uint32_t nowMs) const {
  if (!pairingWindowOpen_) {
    return false;
  }
  const int32_t signedDelta = static_cast<int32_t>(nowMs - pairingWindowStartMs_);
  if (signedDelta < 0) {
    return true;
  }
  return static_cast<uint32_t>(signedDelta) < pairingWindowDurationMs_;
}

bool BleService::isPairingWindowOpen(uint32_t nowMs, uint8_t& outSecsLeft) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (!isPairingWindowActiveLocked(nowMs)) {
    outSecsLeft = 0;
    return false;
  }
  const int32_t signedDelta = static_cast<int32_t>(nowMs - pairingWindowStartMs_);
  const uint32_t elapsed = (signedDelta < 0) ? 0U : static_cast<uint32_t>(signedDelta);
  const uint32_t remainingMs = pairingWindowDurationMs_ - elapsed;
  outSecsLeft = static_cast<uint8_t>((remainingMs + 999U) / 1000U);
  return true;
}

bool BleService::isConnectedAndAuthenticated() const {
  return activeSessionId_.load(std::memory_order_acquire) != 0U &&
         connAuthenticatedAndBonded_.load(std::memory_order_acquire);
}

uint32_t BleService::activeSessionId() const {
  return activeSessionId_.load(std::memory_order_acquire);
}

size_t BleService::bondCount() const {
  if (!initialized_.load(std::memory_order_acquire)) {
    return 0;
  }
  return static_cast<size_t>(NimBLEDevice::getNumBonds());
}

uint32_t BleService::currentPasskey() const {
  return currentPasskey_.load(std::memory_order_acquire);
}

uint16_t BleService::negotiatedMtu() const {
  std::lock_guard<std::mutex> lock(mu_);
  return negotiatedMtu_;
}

size_t BleService::activeChunkMaxBytes() const {
  std::lock_guard<std::mutex> lock(mu_);
  return txPacer_.chunkMaxBytes();
}

size_t BleService::maxSupportedChunkBytes() const {
  std::lock_guard<std::mutex> lock(mu_);
  return clampNegotiatedChunkBytes(negotiatedMtu_);
}

bool BleService::setActiveChunkMaxBytes(size_t requestedBytes,
                                        size_t& outAppliedBytes,
                                        std::string& outErr) {
  outErr.clear();
  std::lock_guard<std::mutex> lock(mu_);
  const size_t maxAllowed = clampNegotiatedChunkBytes(negotiatedMtu_);
  if (requestedBytes < BLE_BASELINE_CHUNK_BYTES || requestedBytes > maxAllowed) {
    outAppliedBytes = txPacer_.chunkMaxBytes();
    outErr = "Requested chunkMaxBytes out of supported range [" +
             std::to_string(BLE_BASELINE_CHUNK_BYTES) + ", " +
             std::to_string(maxAllowed) + "]";
    return false;
  }
  txPacer_.setChunkMaxBytes(requestedBytes);
  outAppliedBytes = txPacer_.chunkMaxBytes();
  return true;
}

void BleService::enqueueFrameErrorLocked(FrameErrorCode errCode) {
  if (!connected_ || !connAuthenticatedAndBonded_.load(std::memory_order_acquire)) {
    return;
  }
  const std::string eventJson =
      std::string("{\"event\":\"frame_error\",\"code\":\"") +
      frameErrorCodeToString(errCode) + "\"}";
  (void)txPacer_.enqueueEvent(eventJson);
}

void BleService::queueResponseJson(const std::string& json) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!connected_ || !connAuthenticatedAndBonded_.load(std::memory_order_acquire)) {
    return;
  }
  (void)txPacer_.enqueueResponse(json);
}

void BleService::queueEventJson(const std::string& json) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!connected_ || !connAuthenticatedAndBonded_.load(std::memory_order_acquire)) {
    return;
  }
  (void)txPacer_.enqueueEvent(json);
}

void BleService::clearAllBonds() {
  uint16_t connToDrop = BLE_HS_CONN_HANDLE_NONE;
  bool wasConnected = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    pairingWindowOpen_ = false;
    currentPasskey_.store(0, std::memory_order_release);
    pendingPasskeyNotice_ = false;
    wasConnected = connected_;
    if (connected_) {
      // Immediately block further RX writes and TX notifications until async
      // onDisconnect completes and queues the session disconnect event.
      rejectAuthThisConn_ = true;
      connAuthenticatedAndBonded_.store(false, std::memory_order_release);
      rxSubscribed_.store(false, std::memory_order_release);
      decoder_.reset();
      txPacer_.clearOnDisconnect();
      txPacer_.setChunkMaxBytes(BLE_BASELINE_CHUNK_BYTES);
      negotiatedMtu_ = 23;
      const uint32_t sid = activeSessionId_.load(std::memory_order_acquire);
      if (sid != 0U) {
        cmdQueue_.discardSession(sid);
      }
      if (activeConnHandle_ != BLE_HS_CONN_HANDLE_NONE) {
        connToDrop = activeConnHandle_;
      }
    }
  }

  if (connToDrop != BLE_HS_CONN_HANDLE_NONE && pServer_ != nullptr) {
    pServer_->disconnect(connToDrop);
  }

  NimBLEDevice::deleteAllBonds();

  if (!wasConnected && pServer_ != nullptr &&
      !NimBLEDevice::getAdvertising()->isAdvertising()) {
    NimBLEDevice::startAdvertising();
  }
}

void BleService::drainPendingDisconnects() {
  if (!hasPendingDisconnect_.load(std::memory_order_acquire)) {
    return;
  }

  std::deque<uint32_t> disconnectedIds;
  std::function<void(uint32_t)> onDisconnectCb;
  {
    std::lock_guard<std::mutex> lock(mu_);
    disconnectedIds.swap(pendingDisconnectSessions_);
    hasPendingDisconnect_.store(false, std::memory_order_release);
    onDisconnectCb = cbs_.onSessionDisconnected;
  }

  if (onDisconnectCb) {
    for (uint32_t sid : disconnectedIds) {
      onDisconnectCb(sid);
    }
  }
}

void BleService::tick(uint32_t nowMs) {
  // 1. Always process pending disconnect events FIRST on the main loop.
  drainPendingDisconnects();

  // 2. Deliver any pending passkey display notification on the main loop.
  uint32_t passkeyNotice = 0;
  std::function<void(uint32_t)> onPasskeyCb;
  std::function<void(uint32_t, const std::string&)> onCommandCb;
  uint16_t idleConnToDrop = BLE_HS_CONN_HANDLE_NONE;
  uint32_t rxNowMs = nowMs;
  {
    std::lock_guard<std::mutex> lock(mu_);
    rxNowMs = static_cast<uint32_t>(millis());
    if (static_cast<int32_t>(nowMs - rxNowMs) > 0) {
      rxNowMs = nowMs;
    }

    expirePairingWindowLocked(rxNowMs);

    if (pendingPasskeyNotice_) {
      pendingPasskeyNotice_ = false;
      passkeyNotice = pendingPasskeyValue_;
      onPasskeyCb = cbs_.onPasskeyGenerated;
    }

    if (connected_ &&
        !connAuthenticatedAndBonded_.load(std::memory_order_acquire) &&
        !isPairingWindowActiveLocked(rxNowMs)) {
      const int32_t idleMs = static_cast<int32_t>(rxNowMs - connectStartedMs_);
      if (idleMs >= static_cast<int32_t>(kUnauthIdleTimeoutMs)) {
        idleConnToDrop = activeConnHandle_;
      }
    }

    FrameErrorCode timeoutErr = FrameErrorCode::None;
    if (decoder_.checkTimeout(rxNowMs, timeoutErr)) {
      enqueueFrameErrorLocked(timeoutErr);
    }

    onCommandCb = cbs_.onCommand;
  }

  if (onPasskeyCb && passkeyNotice != 0U) {
    onPasskeyCb(passkeyNotice);
  }

  if (idleConnToDrop != BLE_HS_CONN_HANDLE_NONE && pServer_ != nullptr) {
    pServer_->disconnect(idleConnToDrop);
  }

  // 3. Pop queued inbound commands ONLY for the active authenticated session,
  //    checking response slot availability so back-to-back commands are never dropped.
  while (onCommandCb) {
    bool canDispatchNext = false;
    uint32_t curSid = 0;
    {
      std::lock_guard<std::mutex> lock(mu_);
      curSid = activeSessionId_.load(std::memory_order_acquire);
      canDispatchNext = (curSid != 0U) &&
                        connAuthenticatedAndBonded_.load(std::memory_order_acquire) &&
                        !txPacer_.hasQueuedResponse();
    }
    if (!canDispatchNext) {
      break;
    }

    QueuedCommand cmd{};
    if (!cmdQueue_.popIfActive(curSid, cmd)) {
      break;
    }

    if (cmd.sessionId == 0U ||
        cmd.sessionId != activeSessionId_.load(std::memory_order_acquire) ||
        !connAuthenticatedAndBonded_.load(std::memory_order_acquire)) {
      continue;
    }

    onCommandCb(cmd.sessionId, cmd.json);
  }

  // 4. Transmit at most 1 chunk per BleTxPacer pacing interval over CTRL_RX.
  uint16_t txConnHandle = BLE_HS_CONN_HANDLE_NONE;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (connected_ &&
        connAuthenticatedAndBonded_.load(std::memory_order_acquire) &&
        !rejectAuthThisConn_ &&
        txPacer_.hasPending()) {
      txConnHandle = activeConnHandle_;
    }
  }

  if (txConnHandle != BLE_HS_CONN_HANDLE_NONE &&
      pRxChar_ != nullptr &&
      rxSubscribed_.load(std::memory_order_acquire)) {
    ble_gap_conn_desc desc{};
    if (ble_gap_conn_find(txConnHandle, &desc) == 0 && isAuthorizedConnDesc(desc)) {
      std::vector<uint8_t> chunk;
      bool popped = false;
      {
        std::lock_guard<std::mutex> lock(mu_);
        const uint32_t txNowMs = static_cast<uint32_t>(millis());
        const uint32_t effectiveTxMs =
            (static_cast<int32_t>(nowMs - txNowMs) > 0) ? nowMs : txNowMs;
        if (connected_ &&
            activeConnHandle_ == txConnHandle &&
            connAuthenticatedAndBonded_.load(std::memory_order_acquire) &&
            rxSubscribed_.load(std::memory_order_acquire) &&
            !rejectAuthThisConn_) {
          popped = txPacer_.popNextChunk(effectiveTxMs, chunk);
        }
      }
      if (popped && !chunk.empty()) {
        pRxChar_->notify(chunk.data(), chunk.size(), true);
      }
    }
  }
}
