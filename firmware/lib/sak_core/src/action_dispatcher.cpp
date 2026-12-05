#include "action_dispatcher.h"

#include <algorithm>
#include <utility>

#include "sak_constants.h"

namespace {

enum class ParamLookupResult {
  Missing,
  Found,
  Duplicate,
};

ParamLookupResult findUniqueParam(const std::vector<std::pair<std::string, std::string>>& params,
                                  const char* key,
                                  std::string& outValue) {
  bool found = false;
  for (const auto& kv : params) {
    if (kv.first == key) {
      if (found) {
        return ParamLookupResult::Duplicate;
      }
      outValue = kv.second;
      found = true;
    }
  }
  return found ? ParamLookupResult::Found : ParamLookupResult::Missing;
}

bool validateTestLabel(const std::string& label, std::string& outErr) {
  if (label.empty()) {
    outErr = "Parameter 'label' must not be empty";
    return false;
  }
  if (label.size() > MAX_TEST_LABEL_BYTES) {
    outErr = "Parameter 'label' exceeds 64-byte maximum";
    return false;
  }
  for (char ch : label) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (ch == '\r' || ch == '\n' || ch == '\0') {
      outErr = "Parameter 'label' must be single-line without control breaks";
      return false;
    }
    if (uch < 0x20 || uch > 0x7E) {
      outErr = "Parameter 'label' must contain printable ASCII (0x20..0x7E) only";
      return false;
    }
  }
  return true;
}

}  // namespace

const char* actionStageToString(ActionStage stage) {
  switch (stage) {
    case ActionStage::Idle:
      return "idle";
    case ActionStage::AwaitingButton:
      return "awaiting_button";
    case ActionStage::DeliveringShell:
      return "delivering_shell";
    case ActionStage::ApprovalKeystrokeSent:
      return "approval_keystroke_sent";
    case ActionStage::Typing:
      return "typing";
    case ActionStage::HidReportsSent:
      return "hid_reports_sent";
    case ActionStage::Aborted:
      return "aborted";
    case ActionStage::Error:
      return "error";
  }
  return "error";
}

SessionCommandQueue::SessionCommandQueue(size_t maxCapacity, size_t maxTotalBytes)
    : maxCapacity_(maxCapacity), maxTotalBytes_(maxTotalBytes) {}

bool SessionCommandQueue::enqueue(uint32_t sessionId, std::string json) {
  std::lock_guard<std::mutex> lock(mu_);
  if (maxCapacity_ == 0 || queue_.size() >= maxCapacity_) {
    return false;
  }
  if (maxTotalBytes_ > 0 &&
      (json.size() > maxTotalBytes_ || totalBytes_ > maxTotalBytes_ - json.size())) {
    return false;
  }
  totalBytes_ += json.size();
  queue_.push_back(QueuedCommand{sessionId, std::move(json)});
  return true;
}

void SessionCommandQueue::discardSession(uint32_t sessionId) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = queue_.begin();
  while (it != queue_.end()) {
    if (it->sessionId == sessionId) {
      totalBytes_ -= it->json.size();
      it = queue_.erase(it);
    } else {
      ++it;
    }
  }
}

bool SessionCommandQueue::popIfActive(uint32_t activeSessionId, QueuedCommand& out) {
  std::lock_guard<std::mutex> lock(mu_);
  while (!queue_.empty()) {
    if (activeSessionId == 0 || queue_.front().sessionId != activeSessionId) {
      totalBytes_ -= queue_.front().json.size();
      queue_.pop_front();
      continue;
    }
    totalBytes_ -= queue_.front().json.size();
    out = std::move(queue_.front());
    queue_.pop_front();
    return true;
  }
  out = QueuedCommand{};
  return false;
}

size_t SessionCommandQueue::size() const {
  std::lock_guard<std::mutex> lock(mu_);
  return queue_.size();
}

size_t SessionCommandQueue::totalBytes() const {
  std::lock_guard<std::mutex> lock(mu_);
  return totalBytes_;
}

ActionDispatcher::ActionDispatcher(HidExecutor& executor,
                                   const AppConfig& cfg,
                                   uint32_t bootNonce)
    : executor_(executor), cfg_(cfg), bootNonce_(bootNonce) {}

void ActionDispatcher::updateConfig(const AppConfig& cfg) {
  cfg_ = cfg;
}

bool ActionDispatcher::hasActiveRun() const {
  return stage_ == ActionStage::AwaitingButton ||
         stage_ == ActionStage::DeliveringShell ||
         stage_ == ActionStage::ApprovalKeystrokeSent ||
         stage_ == ActionStage::Typing;
}

ActionEvent ActionDispatcher::currentStatus() const {
  ActionEvent ev{};
  ev.runId = runId_;
  ev.actionId = actionId_;
  ev.stage = stage_;
  ev.percent = percent_;
  ev.includesAutoUac = includesAutoUac_;
  ev.detail = detail_;
  return ev;
}

void ActionDispatcher::queueCurrentEvent() {
  pendingEvent_ = currentStatus();
  hasPendingEvent_ = true;
}

bool ActionDispatcher::isConfirmTimedOut(uint32_t nowMs) const {
  return static_cast<uint32_t>(nowMs - awaitingStartedMs_) >= kConfirmTimeoutMs;
}

void ActionDispatcher::cancelActiveRun(const std::string& reason) {
  executor_.abort();
  stage_ = ActionStage::Aborted;
  detail_ = reason.empty() ? "Aborted" : reason;
  pendingText_.clear();
  pendingPreview_.clear();
  requireReleaseBeforeConfirm_ = false;
  prevConfirmButtonHeld_ = false;
  queueCurrentEvent();
}

bool ActionDispatcher::submitAction(const ActionRequest& req,
                                    uint32_t nowMs,
                                    bool buttonCurrentlyHeld,
                                    std::string& outRunId,
                                    std::string& outErr) {
  outRunId.clear();
  outErr.clear();

  if (hasActiveRun() || executor_.isActive()) {
    outErr = "Another action is already in progress";
    return false;
  }

  if (req.actionId != "type_test_label") {
    outErr = "Action not allowlisted in Milestone 1: " + req.actionId;
    return false;
  }

  if (req.appendEnter) {
    outErr = "type_test_label does not allow appendEnter in Milestone 1";
    return false;
  }
  if (req.allowMultiline) {
    outErr = "type_test_label does not allow multiline input";
    return false;
  }

  std::string label;
  const ParamLookupResult labelLookup = findUniqueParam(req.params, "label", label);
  if (labelLookup == ParamLookupResult::Missing) {
    outErr = "Missing required parameter: label";
    return false;
  }
  if (labelLookup == ParamLookupResult::Duplicate) {
    outErr = "Duplicate parameter: label";
    return false;
  }
  if (!validateTestLabel(label, outErr)) {
    return false;
  }

  ++runSeq_;
  runId_ = std::to_string(bootNonce_) + "-" + std::to_string(runSeq_);
  activeSessionId_ = req.sessionId;
  actionId_ = req.actionId;
  stage_ = ActionStage::AwaitingButton;
  percent_ = 0;
  includesAutoUac_ = false;
  detail_ = "Awaiting physical button confirmation";
  pendingText_ = label;
  pendingPreview_ = label;
  awaitingStartedMs_ = nowMs;
  requireReleaseBeforeConfirm_ = buttonCurrentlyHeld;
  prevConfirmButtonHeld_ = buttonCurrentlyHeld;

  outRunId = runId_;
  queueCurrentEvent();
  return true;
}

bool ActionDispatcher::updateConfirmButton(bool buttonCurrentlyHeld, uint32_t nowMs) {
  if (stage_ != ActionStage::AwaitingButton) {
    return false;
  }

  if (isConfirmTimedOut(nowMs)) {
    cancelActiveRun("Confirmation timed out");
    return false;
  }

  if (requireReleaseBeforeConfirm_) {
    if (!buttonCurrentlyHeld) {
      requireReleaseBeforeConfirm_ = false;
      prevConfirmButtonHeld_ = false;
    } else {
      prevConfirmButtonHeld_ = true;
    }
    return false;
  }

  if (!prevConfirmButtonHeld_ && buttonCurrentlyHeld) {
    prevConfirmButtonHeld_ = true;
    if (!executor_.isSinkReady()) {
      executor_.abort();
      stage_ = ActionStage::Error;
      detail_ = "USB HID not ready";
      pendingText_.clear();
      pendingPreview_.clear();
      queueCurrentEvent();
      return false;
    }
    if (!executor_.startSingleLine(pendingText_, false, cfg_.keyDelayMs, nowMs)) {
      executor_.abort();
      stage_ = ActionStage::Error;
      detail_ = "Failed to start HID executor";
      pendingText_.clear();
      pendingPreview_.clear();
      queueCurrentEvent();
      return false;
    }
    stage_ = ActionStage::Typing;
    percent_ = 0;
    detail_ = "Typing";
    queueCurrentEvent();
    return true;
  }

  prevConfirmButtonHeld_ = buttonCurrentlyHeld;
  return false;
}

bool ActionDispatcher::abortRun(const std::string& runIdOrEmpty, const std::string& reason) {
  if (!hasActiveRun()) {
    return false;
  }
  if (!runIdOrEmpty.empty() && runIdOrEmpty != runId_) {
    return false;
  }
  cancelActiveRun(reason);
  return true;
}

void ActionDispatcher::onSessionDisconnected(uint32_t sessionId) {
  if (!hasActiveRun()) {
    return;
  }
  if (sessionId == activeSessionId_) {
    cancelActiveRun("Session disconnected");
  }
}

bool ActionDispatcher::tick(uint32_t nowMs, ActionEvent& outEvent) {
  if (stage_ == ActionStage::AwaitingButton) {
    if (isConfirmTimedOut(nowMs)) {
      cancelActiveRun("Confirmation timed out");
    }
  } else if (stage_ == ActionStage::Typing) {
    const HidExecutor::TickResult res = executor_.tick(nowMs);
    if (res == HidExecutor::TickResult::Completed) {
      stage_ = ActionStage::HidReportsSent;
      percent_ = 100;
      detail_ = "HID reports sent";
      pendingText_.clear();
      pendingPreview_.clear();
      queueCurrentEvent();
    } else if (res == HidExecutor::TickResult::Aborted) {
      cancelActiveRun("HID execution aborted");
    } else if (res == HidExecutor::TickResult::Running) {
      const uint8_t pct = executor_.percent();
      if (pct != percent_) {
        percent_ = pct;
        detail_ = "Typing";
        queueCurrentEvent();
      }
    }
  }

  if (hasPendingEvent_) {
    outEvent = pendingEvent_;
    hasPendingEvent_ = false;
    return true;
  }

  outEvent = currentStatus();
  return false;
}
