#include "hid_executor.h"

#include "sak_constants.h"

namespace {

constexpr char kWinCmdName[] = "cmd";
constexpr size_t kWinCmdLen = 3;

bool hasDisallowedSingleLineChar(const std::string& text) {
  for (char ch : text) {
    if (ch == '\r' || ch == '\n' || ch == '\0') {
      return true;
    }
  }
  return false;
}

bool hasDisallowedMultilineChar(const std::string& text) {
  for (char ch : text) {
    if (ch == '\r' || ch == '\0') {
      return true;
    }
  }
  return false;
}

}  // namespace

HidExecutor::HidExecutor(HidSink& sink) : sink_(sink) {}

void HidExecutor::resetState() {
  active_ = false;
  phase_ = Phase::Idle;
  text_.clear();
  cursor_ = 0;
  cmdCursor_ = 0;
  appendEnter_ = false;
  enterPending_ = false;
  allowMultiline_ = false;
  windowsTwoStageCmd_ = false;
  requestElevationPrompt_ = false;
  autoApproveUac_ = false;
}

bool HidExecutor::startSingleLine(const std::string& text,
                                  bool appendEnter,
                                  uint16_t keyDelayMs,
                                  uint32_t nowMs) {
  if (active_) {
    return false;
  }
  if ((text.empty() && !appendEnter) || hasDisallowedSingleLineChar(text)) {
    sink_.releaseAll();
    return false;
  }

  resetState();
  active_ = true;
  phase_ = Phase::Typing;
  text_ = text;
  cursor_ = 0;
  appendEnter_ = appendEnter;
  enterPending_ = appendEnter;
  allowMultiline_ = false;
  keyDelayMs_ = keyDelayMs;
  lineDelayMs_ = 0;
  nextActionMs_ = nowMs;
  totalSteps_ = text_.size() + (appendEnter_ ? 1U : 0U);
  completedSteps_ = 0;
  lastPercent_ = 0;
  return true;
}

bool HidExecutor::startBuiltCommand(const BuiltCommand& cmd,
                                    const AppConfig& cfg,
                                    uint32_t nowMs) {
  if (active_) {
    return false;
  }
  if (cmd.payloadToType.empty() && !cmd.appendEnter) {
    sink_.releaseAll();
    return false;
  }
  if (!cmd.allowMultiline) {
    if (hasDisallowedSingleLineChar(cmd.payloadToType)) {
      sink_.releaseAll();
      return false;
    }
  } else {
    if (hasDisallowedMultilineChar(cmd.payloadToType)) {
      sink_.releaseAll();
      return false;
    }
  }

  resetState();
  active_ = true;
  text_ = cmd.payloadToType;
  cursor_ = 0;
  cmdCursor_ = 0;
  appendEnter_ = cmd.appendEnter;
  enterPending_ = cmd.appendEnter;
  allowMultiline_ = cmd.allowMultiline;
  windowsTwoStageCmd_ = cmd.windowsTwoStageCmd;
  requestElevationPrompt_ = cmd.requestElevationPrompt;
  autoApproveUac_ = (cmd.windowsTwoStageCmd && cmd.requestElevationPrompt && cmd.autoApproveUac);

  keyDelayMs_ = cfg.keyDelayMs;
  shellDelayMs_ = cfg.shellDelayMs;
  uacDelayMs_ = cfg.uacDelayMs;
  cmdReadyDelayMs_ = cfg.cmdReadyDelayMs;
  lineDelayMs_ = cfg.lineDelayMs;

  if (cmd.openShell == ShellOpenMode::RunDialog) {
    phase_ = Phase::SendRunDialog;
  } else if (cmd.openShell == ShellOpenMode::TerminalShortcut) {
    phase_ = Phase::SendTerminalShortcut;
  } else {
    phase_ = Phase::Typing;
  }

  nextActionMs_ = nowMs;
  totalSteps_ = text_.size() + (appendEnter_ ? 1U : 0U);
  completedSteps_ = 0;
  lastPercent_ = 0;
  return true;
}

void HidExecutor::abort() {
  resetState();
  sink_.releaseAll();
}

HidExecutor::TickResult HidExecutor::tick(uint32_t nowMs) {
  if (!active_) {
    return TickResult::Idle;
  }

  if (static_cast<int32_t>(nowMs - nextActionMs_) < 0) {
    return TickResult::Running;
  }

  switch (phase_) {
    case Phase::Idle:
      return TickResult::Idle;

    case Phase::SendRunDialog:
      sink_.sendCombo(SAK_KEY_LEFT_GUI, 0, 'r');
      nextActionMs_ = nowMs + static_cast<uint32_t>(shellDelayMs_);
      if (windowsTwoStageCmd_) {
        cmdCursor_ = 0;
        phase_ = Phase::TypeCmdChar;
      } else {
        phase_ = Phase::WaitShellReady;
      }
      return TickResult::Running;

    case Phase::TypeCmdChar:
      if (cmdCursor_ < kWinCmdLen) {
        sink_.writeChar(kWinCmdName[cmdCursor_]);
        ++cmdCursor_;
        nextActionMs_ = nowMs + static_cast<uint32_t>(keyDelayMs_);
        if (cmdCursor_ >= kWinCmdLen) {
          phase_ = Phase::SubmitCmd;
        }
        return TickResult::Running;
      }
      phase_ = Phase::SubmitCmd;
      return TickResult::Running;

    case Phase::SubmitCmd:
      if (requestElevationPrompt_) {
        sink_.sendCombo(SAK_KEY_LEFT_CTRL, SAK_KEY_LEFT_SHIFT, SAK_KEY_RETURN);
        if (autoApproveUac_) {
          phase_ = Phase::WaitUacApproval;
          nextActionMs_ = nowMs + static_cast<uint32_t>(uacDelayMs_);
        } else {
          phase_ = Phase::WaitCmdReady;
          nextActionMs_ = nowMs + static_cast<uint32_t>(uacDelayMs_) +
                          static_cast<uint32_t>(cmdReadyDelayMs_);
        }
      } else {
        sink_.sendEnter();
        phase_ = Phase::WaitCmdReady;
        nextActionMs_ = nowMs + static_cast<uint32_t>(cmdReadyDelayMs_);
      }
      return TickResult::Running;

    case Phase::WaitUacApproval:
      // Single-attempt opt-in UAC approval: clear flag immediately so it can never retry.
      autoApproveUac_ = false;
      sink_.sendCombo(SAK_KEY_LEFT_ALT, 0, 'y');
      phase_ = Phase::WaitCmdReady;
      nextActionMs_ = nowMs + static_cast<uint32_t>(cmdReadyDelayMs_);
      return TickResult::ApprovalKeystrokeSent;

    case Phase::WaitCmdReady:
    case Phase::WaitShellReady:
      phase_ = Phase::Typing;
      nextActionMs_ = nowMs;
      return TickResult::StageChanged;

    case Phase::SendTerminalShortcut:
      sink_.sendCombo(SAK_KEY_LEFT_CTRL, SAK_KEY_LEFT_ALT, 't');
      phase_ = Phase::WaitShellReady;
      nextActionMs_ = nowMs + static_cast<uint32_t>(shellDelayMs_);
      return TickResult::Running;

    case Phase::Typing: {
      uint16_t stepDelayMs = keyDelayMs_;
      if (cursor_ < text_.size()) {
        const char ch = text_[cursor_];
        if (allowMultiline_ && ch == '\n') {
          sink_.sendEnter();
          stepDelayMs = lineDelayMs_;
        } else {
          sink_.writeChar(ch);
          stepDelayMs = keyDelayMs_;
        }
        ++cursor_;
        ++completedSteps_;
      } else if (enterPending_) {
        sink_.sendEnter();
        enterPending_ = false;
        ++completedSteps_;
      }

      lastPercent_ = (totalSteps_ == 0U)
                         ? 100U
                         : static_cast<uint8_t>((completedSteps_ * 100U) / totalSteps_);

      if (cursor_ >= text_.size() && !enterPending_) {
        resetState();
        lastPercent_ = 100U;
        sink_.releaseAll();
        return TickResult::Completed;
      }

      nextActionMs_ = nowMs + static_cast<uint32_t>(stepDelayMs);
      return TickResult::Running;
    }
  }

  return TickResult::Idle;
}
