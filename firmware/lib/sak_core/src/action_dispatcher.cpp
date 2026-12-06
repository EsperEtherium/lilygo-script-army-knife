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

std::string makeSingleLinePreview(const std::string& text, size_t maxChars = 64U) {
  std::string out;
  out.reserve(std::min(text.size(), maxChars));
  for (char ch : text) {
    if (out.size() >= maxChars) {
      break;
    }
    if (ch == '\n' || ch == '\r') {
      out.push_back(' ');
    } else {
      out.push_back(ch);
    }
  }
  return out;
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
  const ActionEvent ev = currentStatus();
  if (!eventQueue_.empty() &&
      eventQueue_.back().stage == ActionStage::Typing &&
      ev.stage == ActionStage::Typing &&
      eventQueue_.back().runId == ev.runId) {
    eventQueue_.back() = ev;
    return;
  }
  eventQueue_.push_back(ev);
}

bool ActionDispatcher::isConfirmTimedOut(uint32_t nowMs) const {
  return static_cast<uint32_t>(nowMs - awaitingStartedMs_) >= kConfirmTimeoutMs;
}

void ActionDispatcher::cancelActiveRun(const std::string& reason) {
  executor_.abort();
  stage_ = ActionStage::Aborted;
  detail_ = reason.empty() ? "Aborted" : reason;
  hasPendingCommand_ = false;
  pendingCommand_ = BuiltCommand{};
  pendingPreview_.clear();
  requireReleaseBeforeConfirm_ = false;
  prevConfirmButtonHeld_ = false;
  eventQueue_.clear();
  queueCurrentEvent();
}

bool ActionDispatcher::beginBuiltCommandRun(const ActionRequest& req,
                                            BuiltCommand&& built,
                                            const std::string& preview,
                                            bool needConfirm,
                                            uint32_t nowMs,
                                            bool buttonCurrentlyHeld,
                                            std::string& outRunId,
                                            std::string& outErr) {
  if (!needConfirm) {
    if (!executor_.isSinkReady()) {
      outErr = "USB HID not ready";
      return false;
    }
    if (!executor_.startBuiltCommand(built, cfg_, nowMs)) {
      outErr = "Failed to start HID executor";
      return false;
    }
  }

  ++runSeq_;
  runId_ = std::to_string(bootNonce_) + "-" + std::to_string(runSeq_);
  activeSessionId_ = req.sessionId;
  actionId_ = req.actionId;
  percent_ = 0;
  includesAutoUac_ = built.autoApproveUac;
  pendingPreview_ = preview;
  eventQueue_.clear();

  if (needConfirm) {
    stage_ = ActionStage::AwaitingButton;
    detail_ = built.autoApproveUac
                  ? "Awaiting physical button (auto-UAC)"
                  : "Awaiting physical button confirmation";
    pendingCommand_ = std::move(built);
    hasPendingCommand_ = true;
    awaitingStartedMs_ = nowMs;
    requireReleaseBeforeConfirm_ = buttonCurrentlyHeld;
    prevConfirmButtonHeld_ = buttonCurrentlyHeld;
  } else {
    hasPendingCommand_ = false;
    pendingCommand_ = BuiltCommand{};
    requireReleaseBeforeConfirm_ = false;
    prevConfirmButtonHeld_ = false;
    if (executor_.isDeliveringShell()) {
      stage_ = ActionStage::DeliveringShell;
      detail_ = "Opening shell";
    } else {
      stage_ = ActionStage::Typing;
      detail_ = "Typing";
    }
  }

  outRunId = runId_;
  queueCurrentEvent();
  return true;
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

  if (req.actionId == "send_uac_yes") {
    outErr = "Standalone UAC approval is not supported";
    return false;
  }

  if (req.actionId == "type_test_label") {
    if (req.appendEnter) {
      outErr = "type_test_label does not allow appendEnter";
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

    BuiltCommand built{};
    built.openShell = ShellOpenMode::ActiveWindow;
    built.windowsTwoStageCmd = false;
    built.requestElevationPrompt = false;
    built.autoApproveUac = false;
    built.payloadToType = label;
    built.appendEnter = false;
    built.allowMultiline = false;

    const bool needConfirm = cfg_.requireConfirmTap;
    return beginBuiltCommandRun(
        req, std::move(built), label, needConfirm, nowMs, buttonCurrentlyHeld, outRunId, outErr);
  }

  if (req.actionId == "quick_type") {
    for (const auto& kv : req.params) {
      if (kv.first != "text") {
        outErr = "Unsupported parameter for quick_type: " + kv.first;
        return false;
      }
    }

    std::string text;
    const ParamLookupResult textLookup = findUniqueParam(req.params, "text", text);
    if (textLookup == ParamLookupResult::Missing) {
      outErr = "Missing required parameter: text";
      return false;
    }
    if (textLookup == ParamLookupResult::Duplicate) {
      outErr = "Duplicate parameter: text";
      return false;
    }

    BuiltCommand built{};
    if (!buildQuickTypeCommand(text, req.appendEnter, req.allowMultiline, built, outErr)) {
      return false;
    }

    const std::string preview = makeSingleLinePreview(built.payloadToType);
    const bool needConfirm = cfg_.requireConfirmTap;
    return beginBuiltCommandRun(
        req, std::move(built), preview, needConfirm, nowMs, buttonCurrentlyHeld, outRunId, outErr);
  }

  if (req.actionId == "send_key_combo") {
    for (const auto& kv : req.params) {
      if (kv.first != "combo") {
        outErr = "Unsupported parameter for send_key_combo: " + kv.first;
        return false;
      }
    }

    std::string combo;
    const ParamLookupResult comboLookup = findUniqueParam(req.params, "combo", combo);
    if (comboLookup == ParamLookupResult::Missing) {
      outErr = "Missing required parameter: combo";
      return false;
    }
    if (comboLookup == ParamLookupResult::Duplicate) {
      outErr = "Duplicate parameter: combo";
      return false;
    }

    BuiltCommand built{};
    if (!buildKeyComboCommand(combo, built, outErr)) {
      return false;
    }

    const std::string preview = makeSingleLinePreview(combo, 32U);
    const bool needConfirm = cfg_.requireConfirmTap;
    return beginBuiltCommandRun(
        req, std::move(built), preview, needConfirm, nowMs, buttonCurrentlyHeld, outRunId, outErr);
  }

  outErr = "Action not allowlisted: " + req.actionId;
  return false;
}

bool ActionDispatcher::submitCatalogScript(const ScriptEntry& entry,
                                           const std::string& scriptContent,
                                           const ActionRequest& req,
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

  if (req.actionId == "send_uac_yes") {
    outErr = "Standalone UAC approval is not supported";
    return false;
  }
  if (req.actionId != "run_catalog_script") {
    outErr = "Unsupported actionId for catalog execution: " + req.actionId;
    return false;
  }

  BuiltCommand built{};
  if (!buildExecutionCommand(entry,
                             cfg_,
                             req.params,
                             scriptContent,
                             req.appendEnter,
                             req.allowMultiline,
                             req.origin,
                             built,
                             outErr)) {
    return false;
  }

  // Whenever autoApproveUac is true, physical button confirmation is UNCONDITIONALLY required;
  // otherwise cfg_.requireConfirmTap acts as the operator's global master switch.
  const bool needConfirm = built.autoApproveUac || (cfg_.requireConfirmTap && entry.confirmButton);
  const std::string preview = entry.name.empty() ? entry.filename : entry.name;

  return beginBuiltCommandRun(
      req, std::move(built), preview, needConfirm, nowMs, buttonCurrentlyHeld, outRunId, outErr);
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
      hasPendingCommand_ = false;
      pendingCommand_ = BuiltCommand{};
      pendingPreview_.clear();
      eventQueue_.clear();
      queueCurrentEvent();
      return false;
    }
    if (!hasPendingCommand_ || !executor_.startBuiltCommand(pendingCommand_, cfg_, nowMs)) {
      executor_.abort();
      stage_ = ActionStage::Error;
      detail_ = "Failed to start HID executor";
      hasPendingCommand_ = false;
      pendingCommand_ = BuiltCommand{};
      pendingPreview_.clear();
      eventQueue_.clear();
      queueCurrentEvent();
      return false;
    }

    hasPendingCommand_ = false;
    pendingCommand_ = BuiltCommand{};
    percent_ = 0;
    if (executor_.isDeliveringShell()) {
      stage_ = ActionStage::DeliveringShell;
      detail_ = "Opening shell";
    } else {
      stage_ = ActionStage::Typing;
      detail_ = "Typing";
    }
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
  } else if (stage_ == ActionStage::DeliveringShell ||
             stage_ == ActionStage::ApprovalKeystrokeSent ||
             stage_ == ActionStage::Typing) {
    const HidExecutor::TickResult res = executor_.tick(nowMs);
    if (res == HidExecutor::TickResult::ApprovalKeystrokeSent) {
      stage_ = ActionStage::ApprovalKeystrokeSent;
      detail_ = "Approval keystroke sent";
      queueCurrentEvent();
    } else if (res == HidExecutor::TickResult::StageChanged) {
      stage_ = ActionStage::Typing;
      detail_ = "Typing";
      queueCurrentEvent();
    } else if (res == HidExecutor::TickResult::Completed) {
      stage_ = ActionStage::HidReportsSent;
      percent_ = 100;
      detail_ = "HID reports sent";
      hasPendingCommand_ = false;
      pendingCommand_ = BuiltCommand{};
      pendingPreview_.clear();
      queueCurrentEvent();
    } else if (res == HidExecutor::TickResult::Aborted) {
      cancelActiveRun("HID execution aborted");
    } else if (res == HidExecutor::TickResult::Running && stage_ == ActionStage::Typing) {
      const uint8_t pct = executor_.percent();
      if (pct != percent_) {
        percent_ = pct;
        detail_ = "Typing";
        queueCurrentEvent();
      }
    }
  }

  if (!eventQueue_.empty()) {
    outEvent = std::move(eventQueue_.front());
    eventQueue_.pop_front();
    return true;
  }

  outEvent = currentStatus();
  return false;
}
