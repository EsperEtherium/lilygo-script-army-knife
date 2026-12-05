#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "app_config.h"
#include "command_builder.h"
#include "hid_executor.h"
#include "script_catalog.h"

// Pure C++ transport-agnostic ActionDispatcher and session-tagged inbound queue.
// Zero Arduino or ESP-IDF headers allowed.

enum class ActionStage {
  Idle,
  AwaitingButton,
  DeliveringShell,
  ApprovalKeystrokeSent,
  Typing,
  HidReportsSent,
  Aborted,
  Error,
};

const char* actionStageToString(ActionStage stage);

struct QueuedCommand {
  uint32_t sessionId = 0;
  std::string json;
};

class SessionCommandQueue {
 public:
  static constexpr size_t kDefaultMaxTotalBytes = 32768;

  explicit SessionCommandQueue(size_t maxCapacity = 16,
                               size_t maxTotalBytes = kDefaultMaxTotalBytes);

  bool enqueue(uint32_t sessionId, std::string json);
  void discardSession(uint32_t sessionId);
  bool popIfActive(uint32_t activeSessionId, QueuedCommand& out);
  size_t size() const;
  size_t totalBytes() const;

 private:
  size_t maxCapacity_;
  size_t maxTotalBytes_;
  size_t totalBytes_ = 0;
  mutable std::mutex mu_;
  std::deque<QueuedCommand> queue_;
};

struct ActionRequest {
  std::string actionId;
  uint32_t sessionId = 0;
  TransportOrigin origin = TransportOrigin::BleSingleSession;
  std::vector<std::pair<std::string, std::string>> params;
  bool appendEnter = false;
  bool allowMultiline = false;
};

struct ActionEvent {
  std::string runId;
  std::string actionId;
  ActionStage stage = ActionStage::Idle;
  uint8_t percent = 0;
  bool includesAutoUac = false;
  std::string detail;
};

class ActionDispatcher {
 public:
  static constexpr uint32_t kConfirmTimeoutMs = 15000;

  explicit ActionDispatcher(HidExecutor& executor,
                            const AppConfig& cfg,
                            uint32_t bootNonce = 1);

  void updateConfig(const AppConfig& cfg);

  bool submitAction(const ActionRequest& req,
                    uint32_t nowMs,
                    bool buttonCurrentlyHeld,
                    std::string& outRunId,
                    std::string& outErr);

  bool submitCatalogScript(const ScriptEntry& entry,
                           const std::string& scriptContent,
                           const ActionRequest& req,
                           uint32_t nowMs,
                           bool buttonCurrentlyHeld,
                           std::string& outRunId,
                           std::string& outErr);

  bool updateConfirmButton(bool buttonCurrentlyHeld, uint32_t nowMs);
  bool abortRun(const std::string& runIdOrEmpty, const std::string& reason);
  void onSessionDisconnected(uint32_t sessionId);
  bool tick(uint32_t nowMs, ActionEvent& outEvent);

  bool hasActiveRun() const;
  ActionEvent currentStatus() const;
  const std::string& pendingPreview() const { return pendingPreview_; }

 private:
  bool isConfirmTimedOut(uint32_t nowMs) const;
  void cancelActiveRun(const std::string& reason);
  void queueCurrentEvent();
  bool beginBuiltCommandRun(const ActionRequest& req,
                            BuiltCommand&& built,
                            const std::string& preview,
                            bool needConfirm,
                            uint32_t nowMs,
                            bool buttonCurrentlyHeld,
                            std::string& outRunId,
                            std::string& outErr);

  HidExecutor& executor_;
  AppConfig cfg_;
  uint32_t bootNonce_;
  uint32_t runSeq_ = 0;

  uint32_t activeSessionId_ = 0;
  std::string runId_;
  std::string actionId_;
  ActionStage stage_ = ActionStage::Idle;
  uint8_t percent_ = 0;
  bool includesAutoUac_ = false;
  std::string detail_;

  bool hasPendingCommand_ = false;
  BuiltCommand pendingCommand_{};
  std::string pendingPreview_;
  uint32_t awaitingStartedMs_ = 0;
  bool requireReleaseBeforeConfirm_ = false;
  bool prevConfirmButtonHeld_ = false;

  std::deque<ActionEvent> eventQueue_;
};
