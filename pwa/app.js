import {
  BLE_BASELINE_CHUNK_BYTES,
  MAX_EDITABLE_FILE_BYTES,
  MAX_QUICK_TYPE_BYTES,
  MAX_TEST_LABEL_BYTES,
  MAX_WIRE_MESSAGE_BYTES_M2,
  ScriptKnifeBleClient,
  isDeletablePath,
  isSafeEditablePath,
  validateQuickTypeText,
  validateTestLabel,
} from './ble-protocol.js';

const ACTIVE_STAGES = new Set([
  'awaiting_button',
  'delivering_shell',
  'approval_keystroke_sent',
  'typing',
]);

const STAGE_LABELS = {
  idle: 'Idle',
  awaiting_button: 'Awaiting Physical Button',
  delivering_shell: 'Delivering Shell',
  approval_keystroke_sent: 'Approval keystroke sent',
  typing: 'Typing',
  hid_reports_sent: 'HID reports sent',
  aborted: 'Aborted',
  error: 'Error',
};

const els = {
  swStatus: document.getElementById('sw-status'),
  bleStatusBadge: document.getElementById('ble-status-badge'),
  modeBadge: document.getElementById('mode-badge'),
  compatNotice: document.getElementById('compat-notice'),
  sdBanner: document.getElementById('sd-banner'),
  connectBtn: document.getElementById('connect-btn'),
  disconnectBtn: document.getElementById('disconnect-btn'),
  refreshBtn: document.getElementById('refresh-btn'),
  stopBtn: document.getElementById('stop-btn'),

  runCard: document.getElementById('run-card'),
  runDetailsBody: document.getElementById('run-details-body'),
  runStageBadge: document.getElementById('run-stage-badge'),
  runMeta: document.getElementById('run-meta'),
  runProgressBar: document.getElementById('run-progress-bar'),
  runProgressText: document.getElementById('run-progress-text'),
  runDetail: document.getElementById('run-detail'),
  runAutoUacBanner: document.getElementById('run-auto-uac-banner'),
  runAutoUacHeading: document.getElementById('run-auto-uac-heading'),
  runApprovalNote: document.getElementById('run-approval-note'),
  runOutcomeNote: document.getElementById('run-outcome-note'),
  liveConfirmTapToggle: document.getElementById('live-confirm-tap-toggle'),
  liveConfirmTapHint: document.getElementById('live-confirm-tap-hint'),

  runnerCard: document.getElementById('script-runner-card'),
  runnerEmpty: document.getElementById('runner-empty'),
  runnerForm: document.getElementById('script-runner-form'),
  runnerScriptName: document.getElementById('runner-script-name'),
  runnerOsBadge: document.getElementById('runner-os-badge'),
  runnerModeBadge: document.getElementById('runner-mode-badge'),
  runnerAdminBadge: document.getElementById('runner-admin-badge'),
  runnerAutoUacBadge: document.getElementById('runner-autouac-badge'),
  runnerScriptFilename: document.getElementById('runner-script-filename'),
  runnerScriptDesc: document.getElementById('runner-script-desc'),
  runnerAutoUacBanner: document.getElementById('runner-auto-uac-banner'),
  runnerAutoUacTitle: document.getElementById('runner-auto-uac-title'),
  runnerParamsSection: document.getElementById('runner-params-section'),
  runnerParamsContainer: document.getElementById('runner-params-container'),
  runnerAppendEnter: document.getElementById('runner-append-enter'),
  runnerEnterHint: document.getElementById('runner-enter-hint'),
  runnerMultilineRow: document.getElementById('runner-multiline-row'),
  runnerAllowMultiline: document.getElementById('runner-allow-multiline'),
  runnerError: document.getElementById('runner-error'),
  submitRunnerBtn: document.getElementById('submit-runner-btn'),

  quickTypeForm: document.getElementById('quick-type-form'),
  quickTypeInput: document.getElementById('quick-type-input'),
  quickTypeCounter: document.getElementById('quick-type-counter'),
  quickTypeAppendEnter: document.getElementById('quick-type-append-enter'),
  quickTypeAllowMultiline: document.getElementById('quick-type-allow-multiline'),
  quickTypeError: document.getElementById('quick-type-error'),
  submitQuickTypeBtn: document.getElementById('submit-quick-type-btn'),

  quickKeysGrid: document.getElementById('quick-keys-grid'),
  customComboForm: document.getElementById('custom-combo-form'),
  customComboInput: document.getElementById('custom-combo-input'),
  submitCustomComboBtn: document.getElementById('submit-custom-combo-btn'),
  quickKeysError: document.getElementById('quick-keys-error'),

  editorModeChip: document.getElementById('editor-mode-chip'),
  toggleEditModeBtn: document.getElementById('toggle-edit-mode-btn'),
  bleEditBanner: document.getElementById('ble-edit-banner'),
  editorPathInput: document.getElementById('editor-path-input'),
  loadFileBtn: document.getElementById('load-file-btn'),
  loadSidecarBtn: document.getElementById('load-sidecar-btn'),
  newScriptBtn: document.getElementById('new-script-btn'),
  uploadFileLabel: document.getElementById('upload-file-label'),
  editorFileUpload: document.getElementById('editor-file-upload'),
  editorContent: document.getElementById('editor-content'),
  editorByteCounter: document.getElementById('editor-byte-counter'),
  editorStatus: document.getElementById('editor-status'),
  editorError: document.getElementById('editor-error'),
  saveFileBtn: document.getElementById('save-file-btn'),
  deleteFileBtn: document.getElementById('delete-file-btn'),

  configModeHint: document.getElementById('config-mode-hint'),
  configForm: document.getElementById('config-editor-form'),
  cfgDeviceName: document.getElementById('cfg-device-name'),
  cfgVolumeLabel: document.getElementById('cfg-volume-label'),
  cfgKeyDelay: document.getElementById('cfg-key-delay'),
  cfgShellDelay: document.getElementById('cfg-shell-delay'),
  cfgUacDelay: document.getElementById('cfg-uac-delay'),
  cfgCmdReadyDelay: document.getElementById('cfg-cmd-ready-delay'),
  cfgLineDelay: document.getElementById('cfg-line-delay'),
  cfgConfirmTap: document.getElementById('cfg-confirm-tap'),
  configStatus: document.getElementById('config-status'),
  saveConfigBtn: document.getElementById('save-config-btn'),

  usbWriteChip: document.getElementById('usb-write-chip'),
  toggleUsbWriteBtn: document.getElementById('toggle-usb-write-btn'),
  usbWriteBanner: document.getElementById('usb-write-banner'),
  usbSafeEjectStatus: document.getElementById('usb-safe-eject-status'),
  usbWriteGateStatus: document.getElementById('usb-write-gate-status'),
  usbStartstopTelemetry: document.getElementById('usb-startstop-telemetry'),
  usbWriteError: document.getElementById('usb-write-error'),

  testForm: document.getElementById('test-label-form'),
  labelInput: document.getElementById('test-label-input'),
  labelCounter: document.getElementById('label-counter'),
  labelError: document.getElementById('label-error'),
  submitLabelBtn: document.getElementById('submit-label-btn'),

  catalogList: document.getElementById('catalog-list'),
  catalogEmpty: document.getElementById('catalog-empty'),
  catalogCount: document.getElementById('catalog-count'),
  catalogFilterBar: document.getElementById('catalog-filter-bar'),
  catalogSearchInput: document.getElementById('catalog-search-input'),

  tabButtons: Array.from(document.querySelectorAll('.tab-btn')),
  tabPanels: {
    scripts: document.getElementById('tab-panel-scripts'),
    input: document.getElementById('tab-panel-input'),
    files: document.getElementById('tab-panel-files'),
    device: document.getElementById('tab-panel-device'),
  },
  tabScriptsBadge: document.getElementById('tab-scripts-badge'),
  tabFilesDot: document.getElementById('tab-files-dot'),
  tabLogBadge: document.getElementById('tab-log-badge'),
  usbWriteDetails: document.getElementById('usb-write-details'),

  infoBleName: document.getElementById('info-ble-name'),
  infoChunkSize: document.getElementById('info-chunk-size'),
  infoNegotiatedMtu: document.getElementById('info-negotiated-mtu'),
  infoMaxChunk: document.getElementById('info-max-chunk'),
  infoWireLimit: document.getElementById('info-wire-limit'),
  infoFileLimit: document.getElementById('info-file-limit'),
  infoVolumeLabel: document.getElementById('info-volume-label'),
  infoKeyDelay: document.getElementById('info-key-delay'),
  infoConfirmTap: document.getElementById('info-confirm-tap'),
  largerFramesToggle: document.getElementById('larger-frames-toggle'),
  frameSizeHint: document.getElementById('frame-size-hint'),

  eventLog: document.getElementById('event-log'),
  clearLogBtn: document.getElementById('clear-log-btn'),
};

const state = {
  sessionEpoch: 0,
  connected: false,
  connecting: false,
  submitting: false,
  modeChanging: false,
  editBusy: false,
  mtuChanging: false,
  confirmTapChanging: false,
  largerFramesEnabled: false,
  deviceName: '',
  status: null,
  config: null,
  scripts: [],
  activeRun: null,
  runnerFilename: '',
  runnerParamValues: {},
  runnerAppendEnter: false,
  runnerAllowMultiline: false,
  runnerErrorText: '',
  selectedPath: '/scripts/sample-readme.txt',
  editorStatusText: 'Connect to browse or edit files.',
  editorErrorText: '',
  configStatusText: '',
  usbWriteErrorText: '',
  activeTab: 'scripts',
  catalogFilter: 'all',
  catalogSearch: '',
  openFolders: new Set(),
  unreadAlerts: 0,
  logs: [],
};

let renderedRunnerSignature = '';

const utf8Encoder = new TextEncoder();
const utf8Decoder = new TextDecoder('utf-8', { fatal: true });

function formatOsLabel(os) {
  if (os === 'windows') {
    return 'Windows';
  }
  if (os === 'linux') {
    return 'Linux';
  }
  return 'Any';
}

function isStaleSession(epoch) {
  return epoch !== state.sessionEpoch || !bleClient.isConnected();
}

function parseIntOr(raw, fallback) {
  const n = Number.parseInt(raw, 10);
  return Number.isFinite(n) ? n : fallback;
}

const bleClient = new ScriptKnifeBleClient({
  onConnect: (info) => {
    addLog(`Connected to ${info.name}`);
  },
  onEvent: (evt) => {
    if (evt.event === 'action_progress') {
      handleActionProgress(evt);
    } else if (evt.event === 'mode_changed') {
      handleModeChanged(evt);
    }
  },
  onFrameError: (errEvt) => {
    const source = errEvt.local ? 'PWA decoder' : 'Dongle';
    addLog(`${source} frame error: ${errEvt.code}`, 'error');
  },
  onDisconnect: (info) => {
    handleDisconnect(info);
  },
});

function formatTime() {
  const now = new Date();
  return now.toTimeString().slice(0, 8);
}

function addLog(message, level = 'info') {
  state.logs.unshift({ time: formatTime(), message, level });
  if (state.logs.length > 50) {
    state.logs.length = 50;
  }
  if ((level === 'warn' || level === 'error') && state.activeTab !== 'device') {
    state.unreadAlerts += 1;
    renderTabs();
  }
  renderLogs();
}

function setActiveTab(tabId) {
  if (!els.tabPanels[tabId]) {
    return;
  }
  state.activeTab = tabId;
  if (tabId === 'device') {
    state.unreadAlerts = 0;
  }
  renderTabs();
}

function renderTabs() {
  for (const btn of els.tabButtons) {
    const id = btn.dataset.tab;
    const isActive = id === state.activeTab;
    btn.classList.toggle('is-active', isActive);
    btn.setAttribute('aria-selected', isActive ? 'true' : 'false');
    btn.tabIndex = isActive ? 0 : -1;
  }
  for (const [id, panel] of Object.entries(els.tabPanels)) {
    if (panel) {
      panel.hidden = id !== state.activeTab;
    }
  }
  if (els.tabScriptsBadge) {
    els.tabScriptsBadge.textContent = String(state.scripts.length);
  }
  if (els.tabFilesDot) {
    els.tabFilesDot.hidden = !(isBleEditMode() || isUsbWriteMode() || isSdFaultMode());
  }
  if (els.tabLogBadge) {
    els.tabLogBadge.hidden = state.unreadAlerts === 0;
    els.tabLogBadge.textContent = state.unreadAlerts > 99 ? '99+' : String(state.unreadAlerts);
  }
}

function isRunActive(run) {
  return Boolean(run && ACTIVE_STAGES.has(run.stage));
}

function isBleEditMode() {
  return Boolean(state.connected && state.status?.mode === 'BLE_EDIT');
}

function isUsbWriteMode() {
  return Boolean(state.connected && state.status?.mode === 'USB_WRITE');
}

function isSdFaultMode() {
  return Boolean(state.connected && state.status?.mode === 'SD_FAULT');
}

function isSdHealthy() {
  return Boolean(state.connected && state.status?.sdHealthy);
}

function isAnyEditOperationBusy() {
  return state.modeChanging || state.editBusy || state.mtuChanging;
}

function deriveSidecarPath(path) {
  if (typeof path !== 'string' || !path.startsWith('/scripts/')) {
    return '/scripts/sample-readme.json';
  }
  const rel = path.slice('/scripts/'.length);
  const slash = rel.lastIndexOf('/');
  const dirPart = slash >= 0 ? rel.slice(0, slash + 1) : '';
  const baseName = slash >= 0 ? rel.slice(slash + 1) : rel;
  const dot = baseName.lastIndexOf('.');
  const stem = dot > 0 ? baseName.slice(0, dot) : baseName;
  return `/scripts/${dirPart}${stem || 'new-script'}.json`;
}

function renderLogs() {
  els.eventLog.textContent = '';
  if (state.logs.length === 0) {
    const li = document.createElement('li');
    li.className = 'log-empty';
    li.textContent = 'No events yet.';
    els.eventLog.appendChild(li);
    return;
  }

  for (const entry of state.logs) {
    const li = document.createElement('li');
    li.className = `log-item log-${entry.level}`;

    const timeSpan = document.createElement('span');
    timeSpan.className = 'log-time';
    timeSpan.textContent = entry.time;

    const msgSpan = document.createElement('span');
    msgSpan.className = 'log-msg';
    msgSpan.textContent = entry.message;

    li.append(timeSpan, msgSpan);
    els.eventLog.appendChild(li);
  }
}

function renderCompatBanner() {
  const supported = ScriptKnifeBleClient.isWebBluetoothSupported();
  if (supported) {
    els.compatNotice.hidden = true;
    return;
  }

  els.compatNotice.hidden = false;
  if (window.isSecureContext === false) {
    els.compatNotice.textContent =
      'Insecure origin detected: Web Bluetooth and offline Service Workers require HTTPS (for Android Chrome) or http://localhost:8080 (desktop Chrome/Edge via Serve-PWA-Local.cmd).';
  } else {
    els.compatNotice.textContent =
      'Web Bluetooth is not supported in this browser. Use Android Chrome (installed from HTTPS) or desktop Chrome / Edge.';
  }
}

function renderConnectionAndStatus() {
  const webBtOk = ScriptKnifeBleClient.isWebBluetoothSupported();
  const active = isRunActive(state.activeRun);
  const inBleEdit = isBleEditMode();
  const inUsbWrite = isUsbWriteMode();

  if (state.connecting) {
    els.bleStatusBadge.textContent = 'Connecting...';
    els.bleStatusBadge.className = 'badge badge-warn';
  } else if (state.connected) {
    els.bleStatusBadge.textContent = `Connected: ${state.deviceName || 'ScriptKnife'}`;
    els.bleStatusBadge.className = 'badge badge-ok';
  } else {
    els.bleStatusBadge.textContent = 'Disconnected';
    els.bleStatusBadge.className = 'badge badge-muted';
  }

  const mode = state.status?.mode || '--';
  els.modeBadge.textContent = `Mode: ${mode}`;
  if (!state.connected) {
    els.modeBadge.className = 'badge badge-muted';
  } else if (mode === 'RUN') {
    els.modeBadge.className = 'badge badge-ok';
  } else if (mode === 'SD_FAULT') {
    els.modeBadge.className = 'badge badge-danger';
  } else {
    els.modeBadge.className = 'badge badge-warn';
  }

  els.connectBtn.disabled = !webBtOk || state.connecting || state.connected;
  els.disconnectBtn.disabled = !state.connected;
  els.refreshBtn.disabled = !state.connected || state.submitting || isAnyEditOperationBusy();
  els.stopBtn.disabled = !state.connected || !active;
  const canQueueHid =
    state.connected &&
    !state.submitting &&
    !active &&
    !inBleEdit &&
    !inUsbWrite &&
    !state.modeChanging;
  els.submitLabelBtn.disabled = !canQueueHid;
  els.submitQuickTypeBtn.disabled = !canQueueHid;
  els.submitCustomComboBtn.disabled = !canQueueHid;
  els.customComboInput.disabled = !canQueueHid;
  for (const btn of els.quickKeysGrid.querySelectorAll('.quick-key-btn')) {
    btn.disabled = !canQueueHid;
  }

  const confirmTapVal =
    state.status?.requireConfirmTap ??
    state.config?.requireConfirmTap ??
    true;
  els.liveConfirmTapToggle.checked = Boolean(confirmTapVal);
  els.liveConfirmTapToggle.disabled =
    !state.connected ||
    active ||
    inUsbWrite ||
    state.submitting ||
    state.modeChanging ||
    state.confirmTapChanging;

  // SD Health Banner
  if (!state.connected || !state.status) {
    els.sdBanner.hidden = true;
  } else if (state.status.sdHealthy) {
    els.sdBanner.hidden = false;
    if (inBleEdit) {
      els.sdBanner.className = 'banner banner-warn';
      els.sdBanner.textContent = `microSD in BLE_EDIT (${state.status.sdStatus || 'OK'}) — USB drive detached on PC; ${state.status.scriptCount ?? state.scripts.length} script(s) indexed.`;
    } else if (inUsbWrite) {
      if (state.status.hostSafeEjected) {
        els.sdBanner.className = 'banner banner-ok';
        els.sdBanner.textContent =
          'microSD in USB_WRITE — Host safe-eject observed! Click "Reclaim Drive & Return to RUN" below to rescan scripts.';
      } else {
        els.sdBanner.className = 'banner banner-warn';
        els.sdBanner.textContent =
          'microSD in USB_WRITE — Writable USB drive active on PC; safely eject TDONGLE on PC before reclaiming to RUN.';
      }
    } else {
      els.sdBanner.className = 'banner banner-ok';
      els.sdBanner.textContent = `microSD ready (${state.status.sdStatus || 'OK'}) — Read-only USB drive active; ${state.status.scriptCount ?? state.scripts.length} script(s) indexed.`;
    }
  } else {
    const fault = state.status.sdStatus || 'NO SD CARD';
    els.sdBanner.hidden = false;
    els.sdBanner.className = 'banner banner-danger';
    els.sdBanner.textContent = `microSD unavailable (${fault}) — Catalog, BLE_EDIT & USB_WRITE disabled, but Quick Type and type_test_label remain operational.`;
  }
}

function renderRunState() {
  const run = state.activeRun;
  if (!run) {
    els.runStageBadge.textContent = STAGE_LABELS.idle;
    els.runStageBadge.className = 'badge badge-muted';
    if (!state.connected) {
      els.runMeta.textContent = 'Connect to a paired ScriptKnife dongle to start.';
    } else if (isBleEditMode()) {
      els.runMeta.textContent =
        'HID actions paused while BLE_EDIT mode is active. Return to RUN to run actions.';
    } else if (isUsbWriteMode()) {
      els.runMeta.textContent =
        'HID actions paused while USB_WRITE mode is active. Safely eject TDONGLE on PC and return to RUN to run actions.';
    } else {
      els.runMeta.textContent = 'Ready — select a script or use Quick Input.';
    }
    if (els.runDetailsBody) {
      els.runDetailsBody.hidden = true;
    }
    els.runProgressBar.style.width = '0%';
    els.runProgressText.textContent = '0%';
    els.runDetail.textContent = 'Waiting for action.';
    els.runAutoUacBanner.hidden = true;
    els.runApprovalNote.hidden = true;
    els.runOutcomeNote.hidden = true;
    els.runCard.dataset.stage = 'idle';
    return;
  }

  if (els.runDetailsBody) {
    els.runDetailsBody.hidden = false;
  }

  const stage = run.stage || 'idle';
  const pct = Math.max(0, Math.min(100, Number(run.percent) || 0));
  const actionLabel = run.label && run.label !== run.actionId
    ? `${run.label} (${run.actionId})`
    : (run.actionId || 'type_test_label');
  els.runStageBadge.textContent = STAGE_LABELS[stage] || stage;
  els.runCard.dataset.stage = stage;

  if (stage === 'hid_reports_sent') {
    els.runStageBadge.className = 'badge badge-ok';
  } else if (stage === 'aborted' || stage === 'error') {
    els.runStageBadge.className = 'badge badge-danger';
  } else if (stage === 'awaiting_button' || stage === 'approval_keystroke_sent') {
    els.runStageBadge.className = 'badge badge-warn';
  } else if (stage === 'delivering_shell' || stage === 'typing') {
    els.runStageBadge.className = 'badge badge-info';
  } else {
    els.runStageBadge.className = 'badge badge-muted';
  }

  els.runMeta.textContent = `Action: ${actionLabel} • Run ID: ${run.runId || '--'}`;
  els.runProgressBar.style.width = `${pct}%`;
  els.runProgressText.textContent = `${pct}%`;

  const showAutoUac = Boolean(run.includesAutoUac);
  els.runAutoUacBanner.hidden = !showAutoUac;
  if (showAutoUac) {
    els.runAutoUacHeading.textContent = `${run.label || run.actionId} — Includes automatic UAC approval`;
  }

  const sawApproval = Boolean(run.approvalKeystrokeSent || stage === 'approval_keystroke_sent');
  els.runApprovalNote.hidden = !sawApproval;
  if (sawApproval) {
    els.runApprovalNote.textContent =
      'Approval keystroke sent — reported separately from HID reports sent. The dongle cannot identify the UAC dialog or confirm that elevation succeeded.';
  }

  if (stage === 'awaiting_button') {
    els.runDetail.textContent = showAutoUac
      ? 'Includes automatic UAC approval — press GPIO0 physically on the T-Dongle-S3 to confirm (if already held, release and press freshly).'
      : 'Press GPIO0 physically on the T-Dongle-S3 to confirm (if already held, release and press freshly).';
    els.runOutcomeNote.hidden = true;
  } else if (stage === 'delivering_shell') {
    els.runDetail.textContent = 'Delivering shell launch shortcut...';
    els.runOutcomeNote.hidden = true;
  } else if (stage === 'approval_keystroke_sent') {
    els.runDetail.textContent = 'Approval keystroke sent';
    els.runOutcomeNote.hidden = true;
  } else if (stage === 'typing') {
    els.runDetail.textContent = 'Typing HID keystrokes...';
    els.runOutcomeNote.hidden = true;
  } else if (stage === 'hid_reports_sent') {
    els.runDetail.textContent = 'HID reports sent';
    els.runOutcomeNote.hidden = false;
    els.runOutcomeNote.textContent =
      'HID reports sent by dongle (USB keystroke delivery completed; verify host window outcome directly on the PC).';
  } else {
    els.runDetail.textContent = run.detail || stage;
    els.runOutcomeNote.hidden = true;
  }
}

function updateEditorControls() {
  const connected = state.connected;
  const sdOk = isSdHealthy();
  const inBleEdit = isBleEditMode();
  const inUsbWrite = isUsbWriteMode();
  const activeRun = isRunActive(state.activeRun);
  const busy = isAnyEditOperationBusy();

  const path = els.editorPathInput.value.trim();
  const content = els.editorContent.value;
  const byteLen = utf8Encoder.encode(content).length;
  const maxFileBytes = state.status?.maxFileBytes ?? MAX_EDITABLE_FILE_BYTES;
  const pathValid = isSafeEditablePath(path);
  const pathDeletable = isDeletablePath(path);
  const overLimit = byteLen > maxFileBytes;

  if (!connected) {
    els.editorModeChip.textContent = 'Disconnected';
    els.editorModeChip.className = 'badge badge-muted';
  } else if (inBleEdit) {
    els.editorModeChip.textContent = 'BLE_EDIT Active';
    els.editorModeChip.className = 'badge badge-warn';
  } else if (inUsbWrite) {
    els.editorModeChip.textContent = 'Paused (USB_WRITE)';
    els.editorModeChip.className = 'badge badge-warn';
  } else if (!sdOk) {
    els.editorModeChip.textContent = 'SD Unavailable';
    els.editorModeChip.className = 'badge badge-danger';
  } else {
    els.editorModeChip.textContent = 'Read-Only Preview';
    els.editorModeChip.className = 'badge badge-ok';
  }

  els.toggleEditModeBtn.textContent = inBleEdit
    ? (state.modeChanging ? 'Returning to RUN...' : 'Exit BLE_EDIT (Return to RUN)')
    : (state.modeChanging ? 'Changing Mode...' : 'Enter BLE_EDIT');
  els.toggleEditModeBtn.disabled = !connected || !sdOk || inUsbWrite || activeRun || busy;

  els.bleEditBanner.hidden = !inBleEdit;

  els.editorPathInput.disabled = !connected || !sdOk || inUsbWrite || busy;
  els.loadFileBtn.disabled = !connected || !sdOk || inUsbWrite || busy || !pathValid;
  els.loadSidecarBtn.disabled = !connected || !sdOk || inUsbWrite || busy;
  els.newScriptBtn.disabled = !connected || !sdOk || inUsbWrite || busy;

  const canUpload = inBleEdit && sdOk && !busy;
  els.editorFileUpload.disabled = !canUpload;
  els.uploadFileLabel.classList.toggle('is-disabled', !canUpload);

  els.editorContent.readOnly = !inBleEdit || busy;

  els.editorByteCounter.textContent = `${byteLen} / ${maxFileBytes} bytes`;
  els.editorByteCounter.className = 'byte-counter';
  if (overLimit) {
    els.editorByteCounter.classList.add('is-over');
  } else if (byteLen >= Math.floor(maxFileBytes * 0.85)) {
    els.editorByteCounter.classList.add('is-warn');
  }

  els.saveFileBtn.disabled = !inBleEdit || !sdOk || busy || !pathValid || overLimit;
  els.deleteFileBtn.disabled = !inBleEdit || !sdOk || busy || !pathDeletable;

  els.editorStatus.textContent = state.editorStatusText;

  let errorMsg = state.editorErrorText;
  if (!errorMsg && connected && sdOk && path.length > 0 && !pathValid) {
    errorMsg = 'Path must be /config.json or /scripts/<name>.(ps1|bat|cmd|sh|txt|ducky|json).';
  } else if (!errorMsg && overLimit) {
    errorMsg = `File content (${byteLen} bytes) exceeds ${maxFileBytes}-byte limit.`;
  }
  els.editorError.hidden = !errorMsg;
  els.editorError.textContent = errorMsg;

  // Config editor fields
  const cfgEditable = inBleEdit && sdOk && !busy;
  els.configModeHint.textContent = inBleEdit ? 'Editable in BLE_EDIT' : 'Read-only in RUN';
  els.cfgDeviceName.disabled = !cfgEditable;
  els.cfgVolumeLabel.disabled = !cfgEditable;
  els.cfgKeyDelay.disabled = !cfgEditable;
  els.cfgShellDelay.disabled = !cfgEditable;
  els.cfgUacDelay.disabled = !cfgEditable;
  els.cfgCmdReadyDelay.disabled = !cfgEditable;
  els.cfgLineDelay.disabled = !cfgEditable;
  els.cfgConfirmTap.disabled = !cfgEditable;
  els.saveConfigBtn.disabled = !cfgEditable;
  els.configStatus.textContent = state.configStatusText;
}

function populateConfigForm(cfg) {
  if (!cfg) {
    els.cfgDeviceName.value = '';
    els.cfgVolumeLabel.value = '';
    els.cfgKeyDelay.value = '';
    els.cfgShellDelay.value = '';
    els.cfgUacDelay.value = '';
    els.cfgCmdReadyDelay.value = '';
    els.cfgLineDelay.value = '';
    els.cfgConfirmTap.checked = true;
    return;
  }
  els.cfgDeviceName.value = cfg.deviceName ?? '';
  els.cfgVolumeLabel.value = cfg.volumeLabel ?? '';
  els.cfgKeyDelay.value = cfg.keyDelayMs ?? 8;
  els.cfgShellDelay.value = cfg.shellDelayMs ?? 600;
  els.cfgUacDelay.value = cfg.uacDelayMs ?? 1500;
  els.cfgCmdReadyDelay.value = cfg.cmdReadyDelayMs ?? 800;
  els.cfgLineDelay.value = cfg.lineDelayMs ?? 30;
  els.cfgConfirmTap.checked = Boolean(cfg.requireConfirmTap);
}

function selectScriptForRunner(entry) {
  if (!entry || typeof entry.filename !== 'string') {
    return;
  }
  state.runnerFilename = entry.filename;
  const nextParams = {};
  if (Array.isArray(entry.params)) {
    for (const p of entry.params) {
      if (p && typeof p.name === 'string') {
        nextParams[p.name] = typeof p.defaultValue === 'string' ? p.defaultValue : '';
      }
    }
  }
  state.runnerParamValues = nextParams;
  state.runnerAppendEnter = entry.mode === 'drive' || entry.mode === 'hid_b64';
  state.runnerAllowMultiline = false;
  state.runnerErrorText = '';
  renderedRunnerSignature = '';
  renderCatalog();
  renderScriptRunner();
  els.runnerCard?.scrollIntoView?.({ behavior: 'smooth', block: 'nearest' });
}

function renderScriptRunner() {
  const entry = state.scripts.find((s) => s.filename === state.runnerFilename) || null;
  if (!state.connected || !entry) {
    if (!state.connected) {
      state.runnerFilename = '';
      state.runnerParamValues = {};
      renderedRunnerSignature = '';
    }
    els.runnerEmpty.hidden = false;
    els.runnerForm.hidden = true;
    els.submitRunnerBtn.disabled = true;
    return;
  }

  const active = isRunActive(state.activeRun);
  const canRun =
    state.connected &&
    state.status?.mode === 'RUN' &&
    isSdHealthy() &&
    !active &&
    !state.submitting &&
    !state.modeChanging;

  els.runnerEmpty.hidden = true;
  els.runnerForm.hidden = false;

  const displayName = entry.name || entry.filename;
  els.runnerScriptName.textContent = displayName;
  els.runnerOsBadge.textContent = formatOsLabel(entry.os);
  els.runnerModeBadge.textContent = entry.mode || 'hid_raw';
  els.runnerAdminBadge.hidden = !entry.admin;
  els.runnerAutoUacBadge.hidden = !entry.autoApproveUac;
  els.runnerScriptFilename.textContent = `/scripts/${entry.filename} • openShell: ${
    entry.openShell || 'active_window'
  } • keepOpen: ${entry.keepOpen ? 'true' : 'false'}`;
  els.runnerScriptDesc.textContent = entry.description || 'No description.';

  // Prominent opt-in Auto-UAC disclosure banner
  els.runnerAutoUacBanner.hidden = !entry.autoApproveUac;
  if (entry.autoApproveUac) {
    els.runnerAutoUacTitle.textContent = `${displayName} — Includes automatic UAC approval`;
  }

  // Dynamic parameter inputs (rebuild only when selected script or param schema changes)
  const declaredParams = Array.isArray(entry.params) ? entry.params : [];
  const signature = JSON.stringify({
    filename: entry.filename,
    params: declaredParams.map((p) => ({
      name: p.name,
      label: p.label,
      type: p.type,
      placeholder: p.placeholder,
      required: Boolean(p.required),
    })),
  });

  els.runnerParamsSection.hidden = declaredParams.length === 0;
  if (signature !== renderedRunnerSignature) {
    renderedRunnerSignature = signature;
    els.runnerParamsContainer.textContent = '';

    for (const p of declaredParams) {
      const fieldWrap = document.createElement('label');
      fieldWrap.className = 'param-field';

      const labelRow = document.createElement('span');
      labelRow.className = 'field-label';
      labelRow.textContent = p.label || p.name;
      if (p.required) {
        const reqSpan = document.createElement('span');
        reqSpan.className = 'param-required';
        reqSpan.textContent = ' *';
        labelRow.appendChild(reqSpan);
      }

      const input = document.createElement('input');
      input.type = 'text';
      input.autocomplete = 'off';
      input.autocapitalize = 'off';
      input.spellcheck = false;
      input.dataset.paramName = p.name;
      input.placeholder = typeof p.placeholder === 'string' ? p.placeholder : '';
      input.required = Boolean(p.required);
      const currentVal = Object.prototype.hasOwnProperty.call(state.runnerParamValues, p.name)
        ? state.runnerParamValues[p.name]
        : (typeof p.defaultValue === 'string' ? p.defaultValue : '');
      state.runnerParamValues[p.name] = currentVal;
      input.value = currentVal;

      input.addEventListener('input', () => {
        state.runnerParamValues[p.name] = input.value;
        state.runnerErrorText = '';
        els.runnerError.hidden = true;
        els.runnerError.textContent = '';
      });

      fieldWrap.append(labelRow, input);
      els.runnerParamsContainer.appendChild(fieldWrap);
    }
  }

  const paramInputs = els.runnerParamsContainer.querySelectorAll('input[data-param-name]');
  for (const input of paramInputs) {
    input.disabled = state.submitting || state.modeChanging;
  }

  els.runnerAppendEnter.checked = Boolean(state.runnerAppendEnter);
  els.runnerAppendEnter.disabled = state.submitting || state.modeChanging;
  els.runnerEnterHint.textContent =
    `Explicitly controls whether Enter is sent after typing (independent of keepOpen=${
      entry.keepOpen ? 'true' : 'false'
    }).`;

  const isHidRaw = entry.mode === 'hid_raw';
  els.runnerMultilineRow.hidden = !isHidRaw;
  els.runnerAllowMultiline.checked = isHidRaw && Boolean(state.runnerAllowMultiline);
  els.runnerAllowMultiline.disabled = !isHidRaw || state.submitting || state.modeChanging;

  els.runnerError.hidden = !state.runnerErrorText;
  els.runnerError.textContent = state.runnerErrorText;

  els.submitRunnerBtn.disabled = !canRun;
  els.submitRunnerBtn.textContent = entry.autoApproveUac
    ? 'Queue / Run Script (Includes Automatic UAC Approval)'
    : 'Queue / Run Script';
}

function updateQuickTypeUi() {
  const text = els.quickTypeInput.value;
  const allowMultiline = Boolean(els.quickTypeAllowMultiline.checked);
  const byteLen = utf8Encoder.encode(text).length;

  els.quickTypeCounter.textContent = `${byteLen} / ${MAX_QUICK_TYPE_BYTES} ASCII bytes`;
  els.quickTypeCounter.className = 'byte-counter';
  if (byteLen > MAX_QUICK_TYPE_BYTES) {
    els.quickTypeCounter.classList.add('is-over');
  } else if (byteLen >= Math.floor(MAX_QUICK_TYPE_BYTES * 0.85)) {
    els.quickTypeCounter.classList.add('is-warn');
  }

  if (text.length === 0) {
    els.quickTypeError.hidden = true;
    els.quickTypeError.textContent = '';
    return true;
  }

  const check = validateQuickTypeText(text, allowMultiline);
  if (!check.valid) {
    els.quickTypeError.hidden = false;
    els.quickTypeError.textContent = check.error;
    return false;
  }

  els.quickTypeError.hidden = true;
  els.quickTypeError.textContent = '';
  return true;
}

function matchesCatalogFilter(item) {
  const f = state.catalogFilter;
  let filterOk = true;
  if (f === 'windows' || f === 'linux') {
    filterOk = item.os === f;
  } else if (f === 'hid_macro' || f === 'hid_raw') {
    filterOk = item.mode === f;
  }
  if (!filterOk) {
    return false;
  }
  const q = state.catalogSearch.trim().toLowerCase();
  if (!q) {
    return true;
  }
  const hay = `${item.filename || ''} ${item.name || ''} ${item.description || ''}`.toLowerCase();
  return hay.includes(q);
}

function buildCatalogTree(scripts) {
  const root = { files: [], dirs: new Map() };
  for (const item of scripts) {
    const rel = String(item.filename || '');
    const parts = rel.split('/');
    let cur = root;
    for (let i = 0; i < parts.length - 1; i += 1) {
      const seg = parts[i];
      if (!cur.dirs.has(seg)) {
        cur.dirs.set(seg, { files: [], dirs: new Map() });
      }
      cur = cur.dirs.get(seg);
    }
    cur.files.push(item);
  }
  return root;
}

function countTreeScripts(node) {
  let count = node.files.length;
  for (const child of node.dirs.values()) {
    count += countTreeScripts(child);
  }
  return count;
}

function createCatalogItemElement(item, activePath, canRunCatalog) {
  const scriptPath = `/scripts/${item.filename}`;
  const li = document.createElement('li');
  li.className = 'catalog-item';
  if (activePath === scriptPath || state.runnerFilename === item.filename) {
    li.classList.add('is-selected');
  }

  const header = document.createElement('div');
  header.className = 'catalog-item-header';

  const title = document.createElement('strong');
  title.textContent = item.name || item.filename;

  const tags = document.createElement('div');
  tags.className = 'catalog-tags';

  const osTag = document.createElement('span');
  osTag.className = 'chip';
  osTag.textContent = formatOsLabel(item.os);

  const modeTag = document.createElement('span');
  modeTag.className = 'chip';
  modeTag.textContent = item.mode || 'hid_raw';

  tags.append(osTag, modeTag);

  if (item.admin) {
    const adminTag = document.createElement('span');
    adminTag.className = 'badge badge-warn';
    adminTag.textContent = 'Admin';
    tags.appendChild(adminTag);
  }

  if (item.autoApproveUac) {
    const autoUacTag = document.createElement('span');
    autoUacTag.className = 'badge badge-danger';
    autoUacTag.textContent = 'Auto-UAC';
    tags.appendChild(autoUacTag);
  }

  header.append(title, tags);

  const fileLine = document.createElement('div');
  fileLine.className = 'catalog-file';
  fileLine.textContent = `${scriptPath} • ${item.sizeBytes ?? 0} B`;

  const desc = document.createElement('p');
  desc.className = 'catalog-desc';
  desc.textContent = item.description || 'No description.';

  const actions = document.createElement('div');
  actions.className = 'catalog-item-actions';

  const runBtn = document.createElement('button');
  runBtn.type = 'button';
  runBtn.className = 'btn btn-small btn-primary';
  runBtn.textContent = state.runnerFilename === item.filename ? 'Selected to Run' : 'Run';
  runBtn.disabled = !canRunCatalog;
  runBtn.addEventListener('click', (e) => {
    e.stopPropagation();
    selectScriptForRunner(item);
  });

  const openBtn = document.createElement('button');
  openBtn.type = 'button';
  openBtn.className = 'btn btn-small btn-secondary';
  openBtn.textContent = isBleEditMode() ? 'Edit Script' : 'Open / Edit';
  openBtn.disabled = isAnyEditOperationBusy() || isUsbWriteMode() || !isSdHealthy();
  openBtn.addEventListener('click', (e) => {
    e.stopPropagation();
    setActiveTab('files');
    loadFileIntoEditor(scriptPath);
  });

  const sidecarPath = deriveSidecarPath(scriptPath);
  const sidecarBtn = document.createElement('button');
  sidecarBtn.type = 'button';
  sidecarBtn.className = 'btn btn-small btn-secondary';
  sidecarBtn.textContent = 'Sidecar .json';
  sidecarBtn.disabled = isAnyEditOperationBusy() || isUsbWriteMode() || !isSdHealthy();
  sidecarBtn.addEventListener('click', (e) => {
    e.stopPropagation();
    setActiveTab('files');
    loadSidecarIntoEditor(sidecarPath, item.name || item.filename);
  });

  actions.append(runBtn, openBtn, sidecarBtn);
  li.append(header, fileLine, desc, actions);
  li.addEventListener('click', () => {
    if (canRunCatalog) {
      selectScriptForRunner(item);
    } else if (!isAnyEditOperationBusy() && !isUsbWriteMode() && isSdHealthy()) {
      setActiveTab('files');
      loadFileIntoEditor(scriptPath);
    }
  });
  return li;
}

function renderCatalogTreeNode(node, container, prefix, activePath, canRunCatalog, forceOpen) {
  const dirNames = Array.from(node.dirs.keys()).sort((a, b) => a.localeCompare(b));
  for (const dirName of dirNames) {
    const childNode = node.dirs.get(dirName);
    const folderPath = prefix ? `${prefix}/${dirName}` : dirName;

    const liWrap = document.createElement('li');
    const details = document.createElement('details');
    details.className = 'folder-group';
    details.open = forceOpen || state.openFolders.has(folderPath);
    details.addEventListener('toggle', () => {
      if (details.open) {
        state.openFolders.add(folderPath);
      } else {
        state.openFolders.delete(folderPath);
      }
    });

    const summary = document.createElement('summary');
    summary.className = 'folder-summary';

    const left = document.createElement('span');
    left.className = 'folder-summary-left';
    left.textContent = dirName;

    const countChip = document.createElement('span');
    countChip.className = 'chip';
    countChip.textContent = String(countTreeScripts(childNode));

    summary.append(left, countChip);

    const childrenList = document.createElement('ul');
    childrenList.className = 'catalog-list folder-children';
    renderCatalogTreeNode(childNode, childrenList, folderPath, activePath, canRunCatalog, forceOpen);

    details.append(summary, childrenList);
    liWrap.appendChild(details);
    container.appendChild(liWrap);
  }

  for (const item of node.files) {
    container.appendChild(createCatalogItemElement(item, activePath, canRunCatalog));
  }
}

function renderCatalog() {
  els.catalogList.textContent = '';
  const filteredScripts = state.scripts.filter(matchesCatalogFilter);
  const isFiltered = state.catalogFilter !== 'all' || state.catalogSearch.trim().length > 0;
  els.catalogCount.textContent = isFiltered
    ? `${filteredScripts.length}/${state.scripts.length}`
    : String(state.scripts.length);

  if (els.catalogFilterBar) {
    for (const chip of els.catalogFilterBar.querySelectorAll('.filter-chip')) {
      chip.classList.toggle('is-active', chip.dataset.filter === state.catalogFilter);
    }
  }

  if (!state.connected) {
    els.catalogEmpty.hidden = false;
    els.catalogEmpty.textContent =
      'Connect to browse scripts on the microSD card. Click Run to configure and queue a script, or Open / Edit to inspect it in the editor.';
    return;
  }

  if (state.scripts.length === 0) {
    els.catalogEmpty.hidden = false;
    els.catalogEmpty.textContent = state.status?.sdHealthy
      ? 'No supported scripts found in /scripts/ on the microSD card.'
      : 'No microSD catalog available (Quick Input does not require a microSD card).';
    return;
  }

  if (filteredScripts.length === 0) {
    els.catalogEmpty.hidden = false;
    els.catalogEmpty.textContent = 'No scripts match this filter/search. Clear search or tap "All".';
    return;
  }

  els.catalogEmpty.hidden = true;
  const activePath = els.editorPathInput.value.trim();
  const canRunCatalog =
    state.connected &&
    state.status?.mode === 'RUN' &&
    isSdHealthy() &&
    !isRunActive(state.activeRun) &&
    !state.submitting &&
    !state.modeChanging;

  const tree = buildCatalogTree(filteredScripts);
  const forceOpen = state.catalogSearch.trim().length > 0;
  renderCatalogTreeNode(tree, els.catalogList, '', activePath, canRunCatalog, forceOpen);
}

function renderDeviceInfo() {
  const activeChunk = bleClient.isConnected()
    ? (state.status?.chunkMaxBytes ?? bleClient.getChunkMaxBytes())
    : BLE_BASELINE_CHUNK_BYTES;
  const maxSupported = state.status?.maxSupportedChunkBytes ?? BLE_BASELINE_CHUNK_BYTES;
  const negotiatedMtu = state.status?.negotiatedMtu;

  els.infoBleName.textContent = state.status?.bleName || state.deviceName || '--';
  els.infoChunkSize.textContent = `${activeChunk} B`;
  els.infoNegotiatedMtu.textContent = negotiatedMtu !== undefined ? `${negotiatedMtu}` : '--';
  els.infoMaxChunk.textContent = `${maxSupported} B`;
  els.infoWireLimit.textContent = `${state.status?.maxWireBytes ?? MAX_WIRE_MESSAGE_BYTES_M2} B`;
  els.infoFileLimit.textContent = `${state.status?.maxFileBytes ?? MAX_EDITABLE_FILE_BYTES} B`;
  els.infoVolumeLabel.textContent = state.config?.volumeLabel || '--';
  els.infoKeyDelay.textContent =
    state.config?.keyDelayMs !== undefined ? `${state.config.keyDelayMs} ms` : '--';
  const effectiveConfirmTap =
    state.status?.requireConfirmTap ?? state.config?.requireConfirmTap;
  els.infoConfirmTap.textContent =
    effectiveConfirmTap !== undefined
      ? (effectiveConfirmTap ? 'Required' : 'Bypassed')
      : '--';

  const canNegotiateLarger =
    state.connected &&
    Number.isInteger(maxSupported) &&
    maxSupported > BLE_BASELINE_CHUNK_BYTES;

  els.largerFramesToggle.checked = state.connected && state.largerFramesEnabled;
  els.largerFramesToggle.disabled = !canNegotiateLarger || isAnyEditOperationBusy();

  if (!state.connected) {
    els.frameSizeHint.textContent =
      '20 B baseline active by default on every new BLE connection. Enable after connect when maxSupportedChunkBytes > 20.';
  } else if (!canNegotiateLarger) {
    els.frameSizeHint.textContent =
      '20 B baseline active (device/link reports maxSupportedChunkBytes <= 20 B; larger frames unavailable).';
  } else if (state.largerFramesEnabled && activeChunk > BLE_BASELINE_CHUNK_BYTES) {
    els.frameSizeHint.textContent =
      `Negotiated larger frames active (${activeChunk} B per write; resets to 20 B automatically on disconnect).`;
  } else {
    els.frameSizeHint.textContent =
      `20 B baseline active. Check to opt in up to ${maxSupported} B per frame (MTU ${negotiatedMtu ?? '--'}).`;
  }
}

function updateLabelValidationUi() {
  const val = els.labelInput.value;
  const byteLen = utf8Encoder.encode(val).length;
  els.labelCounter.textContent = `${byteLen} / ${MAX_TEST_LABEL_BYTES} ASCII bytes`;

  if (val.length === 0) {
    els.labelError.hidden = true;
    els.labelError.textContent = '';
    return true;
  }

  const check = validateTestLabel(val);
  if (!check.valid) {
    els.labelError.hidden = false;
    els.labelError.textContent = check.error;
    return false;
  }
  els.labelError.hidden = true;
  els.labelError.textContent = '';
  return true;
}

function renderUsbWriteControls() {
  const connected = state.connected;
  const sdOk = isSdHealthy();
  const inBleEdit = isBleEditMode();
  const inUsbWrite = isUsbWriteMode();
  const inSdFault = isSdFaultMode();
  const activeRun = isRunActive(state.activeRun);
  const busy = isAnyEditOperationBusy();
  const usbWriteEnabled = state.status?.usbWriteEnabled !== false;
  const hostSafeEjected = Boolean(state.status?.hostSafeEjected);
  const ss = state.status?.mscStartStop;

  if (!connected) {
    els.usbWriteChip.textContent = 'Disconnected';
    els.usbWriteChip.className = 'badge badge-muted';
    els.toggleUsbWriteBtn.textContent = 'Enter USB_WRITE';
    els.toggleUsbWriteBtn.disabled = true;
    els.usbWriteBanner.hidden = true;
    els.usbSafeEjectStatus.textContent = '--';
    els.usbWriteGateStatus.textContent = '--';
    els.usbStartstopTelemetry.textContent = '--';
    els.usbWriteError.hidden = true;
    els.usbWriteError.textContent = '';
    return;
  }

  els.usbWriteGateStatus.textContent = usbWriteEnabled
    ? 'Enabled (ENABLE_USB_WRITE=1)'
    : 'Disabled in Firmware (ENABLE_USB_WRITE=0)';

  if (ss && typeof ss.count === 'number') {
    els.usbStartstopTelemetry.textContent =
      ss.count > 0
        ? `count=${ss.count} (power=${ss.powerCondition ?? 0}, start=${Boolean(ss.start)}, loadEject=${Boolean(ss.loadEject)})`
        : 'count=0 (no Start/Stop event yet)';
  } else {
    els.usbStartstopTelemetry.textContent = '--';
  }

  if (inUsbWrite) {
    if (hostSafeEjected) {
      els.usbWriteChip.textContent = 'Safe Eject Observed';
      els.usbWriteChip.className = 'badge badge-ok';
      els.usbSafeEjectStatus.textContent = 'Ejected — Ready to reclaim RUN mode';
      els.usbWriteBanner.hidden = false;
      els.usbWriteBanner.className = 'banner banner-ok';
      els.usbWriteBanner.textContent =
        'Host safe-eject observed via TinyUSB onStartStop! Click "Reclaim Drive & Return to RUN" to remount VFS, rescan /scripts/, and re-attach read-only USB MSC.';
    } else {
      els.usbWriteChip.textContent = 'USB_WRITE Active';
      els.usbWriteChip.className = 'badge badge-warn';
      els.usbSafeEjectStatus.textContent = 'Awaiting PC Safe Eject ("Eject TDONGLE")';
      els.usbWriteBanner.hidden = false;
      els.usbWriteBanner.className = 'banner banner-warn';
      els.usbWriteBanner.textContent =
        'USB_WRITE Active: TDONGLE is mounted Read-Write on the host PC and ESP32 VFS is unmounted. Safely eject drive on PC first ("Eject TDONGLE" / "Safely Remove Hardware") before reclaiming RUN mode.';
    }
    els.toggleUsbWriteBtn.textContent = state.modeChanging
      ? 'Reclaiming RUN...'
      : 'Reclaim Drive & Return to RUN';
    els.toggleUsbWriteBtn.disabled = activeRun || busy;
  } else if (inSdFault) {
    els.usbWriteChip.textContent = 'SD_FAULT';
    els.usbWriteChip.className = 'badge badge-danger';
    els.usbSafeEjectStatus.textContent = 'Detached (SD Fault)';
    els.usbWriteBanner.hidden = false;
    els.usbWriteBanner.className = 'banner banner-danger';
    els.usbWriteBanner.textContent =
      `microSD is in SD_FAULT (${state.status?.sdStatus || 'UNAVAILABLE'}). Re-insert a healthy FAT32 TDONGLE card and click "Retry MicroSD Mount (RUN)".`;
    els.toggleUsbWriteBtn.textContent = state.modeChanging
      ? 'Remounting...'
      : 'Retry MicroSD Mount (RUN)';
    els.toggleUsbWriteBtn.disabled = activeRun || busy;
  } else {
    els.usbWriteChip.textContent = inBleEdit ? 'Blocked (In BLE_EDIT)' : 'Read-Only (RUN)';
    els.usbWriteChip.className = inBleEdit ? 'badge badge-warn' : 'badge badge-ok';
    els.usbSafeEjectStatus.textContent = hostSafeEjected ? 'Ejected' : 'Mounted Read-Only';
    els.usbWriteBanner.hidden = true;
    els.toggleUsbWriteBtn.textContent = state.modeChanging
      ? 'Entering USB_WRITE...'
      : 'Enter USB_WRITE';
    els.toggleUsbWriteBtn.disabled =
      !usbWriteEnabled || !sdOk || inBleEdit || activeRun || busy;
  }

  if (inUsbWrite || inSdFault) {
    if (els.usbWriteDetails) {
      els.usbWriteDetails.open = true;
    }
  }

  els.usbWriteError.hidden = !state.usbWriteErrorText;
  els.usbWriteError.textContent = state.usbWriteErrorText;
}

function renderAll() {
  renderCompatBanner();
  renderConnectionAndStatus();
  renderRunState();
  renderCatalog();
  renderScriptRunner();
  renderDeviceInfo();
  updateEditorControls();
  renderUsbWriteControls();
  renderTabs();
  updateQuickTypeUi();
  updateLabelValidationUi();
}

function handleActionProgress(evt) {
  const prev = state.activeRun;
  const incomingRunId = evt.runId || prev?.runId || '';
  const sameRun = Boolean(prev && prev.runId && incomingRunId === prev.runId);
  const stage = evt.stage || 'idle';
  const approvalKeystrokeSent =
    (sameRun && Boolean(prev.approvalKeystrokeSent)) || stage === 'approval_keystroke_sent';

  state.activeRun = {
    runId: incomingRunId,
    actionId: evt.actionId || (sameRun ? prev.actionId : 'type_test_label'),
    label: sameRun && prev.label ? prev.label : (evt.actionId || 'type_test_label'),
    stage,
    percent: Number(evt.percent) || 0,
    includesAutoUac:
      typeof evt.includesAutoUac === 'boolean'
        ? evt.includesAutoUac
        : Boolean(sameRun && prev.includesAutoUac),
    approvalKeystrokeSent,
    detail: evt.detail || '',
  };

  if (stage === 'approval_keystroke_sent') {
    addLog(
      `[${state.activeRun.runId}] Approval keystroke sent (reported separately from HID reports sent; verify UAC elevation outcome on host PC).`,
      'warn',
    );
  } else {
    const level =
      stage === 'aborted' || stage === 'error'
        ? 'warn'
        : stage === 'hid_reports_sent'
          ? 'ok'
          : 'info';
    addLog(
      `[${state.activeRun.runId}] ${stage} (${state.activeRun.percent}%): ${evt.detail || ''}`,
      level,
    );
  }
  renderConnectionAndStatus();
  renderRunState();
  renderCatalog();
  renderScriptRunner();
  updateEditorControls();
}

function handleModeChanged(evt) {
  const newMode = evt.mode || 'RUN';
  const prevEjected = Boolean(state.status?.hostSafeEjected);
  if (!state.status) {
    state.status = {
      mode: newMode,
      usbWriteEnabled: evt.usbWriteEnabled,
      hostSafeEjected: Boolean(evt.hostSafeEjected),
      mscStartStop: evt.mscStartStop || null,
    };
  } else {
    state.status = {
      ...state.status,
      mode: newMode,
      sdHealthy: typeof evt.sdHealthy === 'boolean' ? evt.sdHealthy : state.status.sdHealthy,
      sdStatus: typeof evt.sdStatus === 'string' ? evt.sdStatus : state.status.sdStatus,
      usbWriteEnabled:
        typeof evt.usbWriteEnabled === 'boolean'
          ? evt.usbWriteEnabled
          : state.status.usbWriteEnabled,
      hostSafeEjected:
        typeof evt.hostSafeEjected === 'boolean'
          ? evt.hostSafeEjected
          : state.status.hostSafeEjected,
      mscStartStop: evt.mscStartStop || state.status.mscStartStop,
      editable: newMode === 'BLE_EDIT',
    };
  }
  if (state.status.hostSafeEjected || newMode === 'RUN') {
    state.usbWriteErrorText = '';
  }
  if (newMode === 'USB_WRITE' && state.status.hostSafeEjected && !prevEjected) {
    const ss = state.status.mscStartStop;
    const ssDetail = ss
      ? ` (count=${ss.count}, power=${ss.powerCondition}, start=${ss.start}, loadEject=${ss.loadEject})`
      : '';
    addLog(`Host safe-eject observed${ssDetail} — ready to reclaim RUN mode.`, 'ok');
  } else {
    addLog(
      `Mode changed to ${newMode} (SD: ${state.status.sdStatus || (state.status.sdHealthy ? 'OK' : 'UNAVAILABLE')}).`,
      newMode === 'SD_FAULT'
        ? 'error'
        : newMode === 'BLE_EDIT' || newMode === 'USB_WRITE'
          ? 'warn'
          : 'ok',
    );
  }
  renderAll();

  if (newMode === 'RUN' && bleClient.isConnected() && !state.modeChanging) {
    const epoch = state.sessionEpoch;
    refreshDeviceState().catch((err) => {
      if (!isStaleSession(epoch)) {
        addLog(`Post-RUN refresh failed: ${err.message}`, 'warn');
      }
    });
  }
}

function handleDisconnect(info) {
  const hadActive = isRunActive(state.activeRun);
  const wasEditing = isBleEditMode() || state.editBusy || state.modeChanging;
  const wasUsbWrite = isUsbWriteMode();

  state.sessionEpoch += 1;
  state.connected = false;
  state.connecting = false;
  state.submitting = false;
  state.modeChanging = false;
  state.editBusy = false;
  state.mtuChanging = false;
  state.largerFramesEnabled = false;
  state.status = null;
  state.config = null;
  state.scripts = [];
  state.activeRun = null;
  state.runnerFilename = '';
  state.runnerParamValues = {};
  state.runnerErrorText = '';
  renderedRunnerSignature = '';
  state.editorStatusText = 'Disconnected — chunk size reset to 20 B baseline.';
  state.editorErrorText = '';
  state.configStatusText = '';
  state.usbWriteErrorText = '';

  els.largerFramesToggle.checked = false;
  populateConfigForm(null);

  const notes = [];
  if (hadActive) {
    notes.push('Active run cleared');
  }
  if (wasUsbWrite) {
    notes.push('USB_WRITE remains mounted on host PC until safely ejected');
  } else if (wasEditing) {
    notes.push('BLE_EDIT state cleared (dongle auto-returns to RUN)');
  }
  notes.push('chunk size reset to 20 B; nothing will be replayed on reconnect');

  addLog(`${info?.message || 'Disconnected'}. ${notes.join('; ')}.`, 'warn');
  renderAll();
}

async function refreshDeviceState() {
  if (!bleClient.isConnected()) {
    return;
  }
  const epoch = state.sessionEpoch;
  const status = await bleClient.getStatus();
  if (isStaleSession(epoch)) {
    return;
  }
  state.status = status;
  state.largerFramesEnabled = Boolean(
    (status.chunkMaxBytes ?? BLE_BASELINE_CHUNK_BYTES) > BLE_BASELINE_CHUNK_BYTES &&
      bleClient.getChunkMaxBytes() > BLE_BASELINE_CHUNK_BYTES,
  );
  if (status.activeRun) {
    const prev = state.activeRun;
    const sameRun = Boolean(prev && prev.runId && status.activeRun.runId === prev.runId);
    state.activeRun = {
      ...status.activeRun,
      label: sameRun && prev.label ? prev.label : status.activeRun.actionId,
      approvalKeystrokeSent:
        (sameRun && Boolean(prev.approvalKeystrokeSent)) ||
        status.activeRun.stage === 'approval_keystroke_sent',
    };
  } else if (isRunActive(state.activeRun)) {
    state.activeRun = null;
  }

  const [scriptsRes, configRes] = await Promise.all([
    bleClient.listScripts().catch((err) => {
      if (!isStaleSession(epoch)) {
        addLog(`Failed to load script catalog: ${err.message}`, 'warn');
      }
      return { scripts: [] };
    }),
    bleClient.getConfig().catch((err) => {
      if (!isStaleSession(epoch)) {
        addLog(`Failed to load device config: ${err.message}`, 'warn');
      }
      return null;
    }),
  ]);
  if (isStaleSession(epoch)) {
    return;
  }

  state.scripts = Array.isArray(scriptsRes?.scripts) ? scriptsRes.scripts : [];
  if (state.runnerFilename && !state.scripts.some((s) => s.filename === state.runnerFilename)) {
    state.runnerFilename = '';
    state.runnerParamValues = {};
    renderedRunnerSignature = '';
  }
  state.config = configRes;
  populateConfigForm(configRes);
  renderAll();
}

async function handleConnectClick() {
  if (state.connecting || state.connected) {
    return;
  }
  state.connecting = true;
  state.largerFramesEnabled = false;
  els.largerFramesToggle.checked = false;
  renderConnectionAndStatus();

  try {
    const info = await bleClient.connect();
    state.sessionEpoch += 1;
    state.connected = true;
    state.connecting = false;
    state.deviceName = info.name;
    state.editorStatusText = 'Connected at 20 B baseline. Select a script to preview or enter BLE_EDIT.';
    await refreshDeviceState();
  } catch (err) {
    if (bleClient.isConnected()) {
      try {
        await bleClient.disconnect();
      } catch {
        // Ignore teardown error while surfacing original connect failure.
      }
    }
    state.connected = false;
    state.connecting = false;
    addLog(`Connection failed: ${err.message}`, 'error');
    renderAll();
  }
}

async function handleDisconnectClick() {
  await bleClient.disconnect();
}

async function handleRefreshClick() {
  if (!bleClient.isConnected()) {
    return;
  }
  const epoch = state.sessionEpoch;
  try {
    await refreshDeviceState();
    if (isStaleSession(epoch)) {
      return;
    }
    addLog('Status and microSD catalog refreshed.');
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    addLog(`Refresh failed: ${err.message}`, 'error');
  }
}

async function handleStopClick() {
  if (!bleClient.isConnected()) {
    return;
  }
  const epoch = state.sessionEpoch;
  const targetRunId = state.activeRun?.runId || '';
  try {
    const res = await bleClient.abortRun(targetRunId);
    if (isStaleSession(epoch)) {
      return;
    }
    addLog(
      res.aborted
        ? `Remote STOP acknowledged for run ${targetRunId || '(active)'}.`
        : 'Remote STOP sent (no active run remained).',
      'warn',
    );
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    addLog(`STOP failed: ${err.message}`, 'error');
  }
}

async function handleSubmitLabel(event) {
  event.preventDefault();
  if (!bleClient.isConnected() || state.submitting || isBleEditMode() || isUsbWriteMode()) {
    return;
  }

  const label = els.labelInput.value;
  const check = validateTestLabel(label);
  if (!check.valid) {
    els.labelError.hidden = false;
    els.labelError.textContent = check.error;
    return;
  }

  const epoch = state.sessionEpoch;
  state.submitting = true;
  renderConnectionAndStatus();

  try {
    const res = await bleClient.submitAction('type_test_label', { label });
    if (isStaleSession(epoch)) {
      return;
    }
    const initialStage = res.stage || 'awaiting_button';
    const awaitingConfirm = initialStage === 'awaiting_button';
    state.activeRun = {
      runId: res.runId,
      actionId: res.actionId,
      label: 'type_test_label',
      stage: initialStage,
      percent: 0,
      includesAutoUac: false,
      approvalKeystrokeSent: false,
      detail: awaitingConfirm
        ? 'Awaiting physical button confirmation'
        : 'Typing HID keystrokes...',
    };
    addLog(
      awaitingConfirm
        ? `Submitted type_test_label (run ${res.runId}); press GPIO0 on dongle to confirm.`
        : `Started type_test_label immediately (run ${res.runId}, physical button bypassed).`,
      'info',
    );
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    addLog(`Submit rejected: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.submitting = false;
    renderConnectionAndStatus();
    renderRunState();
    renderCatalog();
    renderScriptRunner();
    updateEditorControls();
  }
}

async function handleSubmitCatalogScript(event) {
  event.preventDefault();
  if (
    !bleClient.isConnected() ||
    state.submitting ||
    state.modeChanging ||
    state.status?.mode !== 'RUN' ||
    !isSdHealthy() ||
    isRunActive(state.activeRun)
  ) {
    return;
  }

  const entry = state.scripts.find((s) => s.filename === state.runnerFilename);
  if (!entry) {
    state.runnerErrorText = 'Select a script from the MicroSD Catalog first.';
    renderScriptRunner();
    return;
  }

  const paramsPayload = {};
  const declaredParams = Array.isArray(entry.params) ? entry.params : [];
  for (const p of declaredParams) {
    const val = String(state.runnerParamValues[p.name] ?? p.defaultValue ?? '');
    if (p.required && val.trim().length === 0) {
      state.runnerErrorText = `Missing required parameter: ${p.label || p.name}`;
      renderScriptRunner();
      return;
    }
    paramsPayload[p.name] = val;
  }

  const appendEnter = Boolean(state.runnerAppendEnter);
  const allowMultiline = entry.mode === 'hid_raw' ? Boolean(state.runnerAllowMultiline) : false;

  const epoch = state.sessionEpoch;
  state.submitting = true;
  state.runnerErrorText = '';
  renderConnectionAndStatus();
  renderCatalog();
  renderScriptRunner();

  try {
    const res = await bleClient.submitCatalogScript({
      filename: entry.filename,
      params: paramsPayload,
      appendEnter,
      allowMultiline,
    });
    if (isStaleSession(epoch)) {
      return;
    }
    const includesAutoUac = Boolean(res.includesAutoUac);
    const displayName = entry.name || entry.filename;
    const initialStage = res.stage || 'awaiting_button';
    const awaitingConfirm = initialStage === 'awaiting_button';
    state.activeRun = {
      runId: res.runId,
      actionId: res.actionId || 'run_catalog_script',
      label: displayName,
      stage: initialStage,
      percent: 0,
      includesAutoUac,
      approvalKeystrokeSent: false,
      detail: includesAutoUac
        ? 'Includes automatic UAC approval — awaiting physical button confirmation'
        : awaitingConfirm
          ? 'Awaiting physical button confirmation'
          : initialStage === 'delivering_shell'
            ? 'Delivering shell launch shortcut...'
            : 'Typing HID keystrokes...',
    };
    addLog(
      includesAutoUac
        ? `Submitted ${displayName} (${entry.filename}, run ${res.runId}) — Includes automatic UAC approval; press GPIO0 on dongle to confirm.`
        : awaitingConfirm
          ? `Submitted ${displayName} (${entry.filename}, run ${res.runId}); press GPIO0 on dongle to confirm.`
          : `Started ${displayName} (${entry.filename}, run ${res.runId}, stage=${initialStage}).`,
      includesAutoUac ? 'warn' : 'info',
    );
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.runnerErrorText = err.message;
    addLog(`Catalog script submit rejected: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.submitting = false;
    renderConnectionAndStatus();
    renderRunState();
    renderCatalog();
    renderScriptRunner();
    updateEditorControls();
  }
}

async function handleSubmitQuickType(event) {
  event.preventDefault();
  if (
    !bleClient.isConnected() ||
    state.submitting ||
    state.modeChanging ||
    isBleEditMode() ||
    isUsbWriteMode() ||
    isRunActive(state.activeRun)
  ) {
    return;
  }

  const text = els.quickTypeInput.value;
  const appendEnter = Boolean(els.quickTypeAppendEnter.checked);
  const allowMultiline = Boolean(els.quickTypeAllowMultiline.checked);

  const check = validateQuickTypeText(text, allowMultiline);
  if (!check.valid) {
    els.quickTypeError.hidden = false;
    els.quickTypeError.textContent = check.error;
    return;
  }

  const epoch = state.sessionEpoch;
  state.submitting = true;
  els.quickTypeError.hidden = true;
  els.quickTypeError.textContent = '';
  renderConnectionAndStatus();
  renderCatalog();
  renderScriptRunner();

  try {
    const res = await bleClient.submitQuickType({
      text,
      appendEnter,
      allowMultiline,
    });
    if (isStaleSession(epoch)) {
      return;
    }
    state.activeRun = {
      runId: res.runId,
      actionId: res.actionId || 'quick_type',
      label: 'Quick Type',
      stage: res.stage || 'awaiting_button',
      percent: 0,
      includesAutoUac: false,
      approvalKeystrokeSent: false,
      detail:
        res.stage === 'awaiting_button'
          ? 'Awaiting physical button confirmation'
          : 'Typing HID keystrokes...',
    };
    addLog(
      `Submitted quick_type (run ${res.runId}, appendEnter=${appendEnter}, allowMultiline=${allowMultiline}).`,
      'info',
    );
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    els.quickTypeError.hidden = false;
    els.quickTypeError.textContent = err.message;
    addLog(`Quick Type rejected: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.submitting = false;
    renderConnectionAndStatus();
    renderRunState();
    renderCatalog();
    renderScriptRunner();
    updateEditorControls();
  }
}

async function handleSendKeyCombo(combo) {
  if (
    !bleClient.isConnected() ||
    state.submitting ||
    state.modeChanging ||
    isBleEditMode() ||
    isUsbWriteMode() ||
    isRunActive(state.activeRun)
  ) {
    return;
  }

  const trimmed = String(combo || '').trim();
  if (!trimmed) {
    els.quickKeysError.hidden = false;
    els.quickKeysError.textContent = 'Enter a key or combo such as CTRL+ALT+DELETE or GUI+L.';
    return;
  }

  const epoch = state.sessionEpoch;
  state.submitting = true;
  els.quickKeysError.hidden = true;
  els.quickKeysError.textContent = '';
  renderConnectionAndStatus();
  renderCatalog();
  renderScriptRunner();

  try {
    const res = await bleClient.submitKeyCombo(trimmed);
    if (isStaleSession(epoch)) {
      return;
    }
    const initialStage = res.stage || 'awaiting_button';
    state.activeRun = {
      runId: res.runId,
      actionId: res.actionId || 'send_key_combo',
      label: `Key Combo: ${trimmed}`,
      stage: initialStage,
      percent: 0,
      includesAutoUac: false,
      approvalKeystrokeSent: false,
      detail:
        initialStage === 'awaiting_button'
          ? 'Awaiting physical button confirmation'
          : `Sending ${trimmed}...`,
    };
    addLog(`Submitted send_key_combo (${trimmed}, run ${res.runId}).`, 'info');
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    els.quickKeysError.hidden = false;
    els.quickKeysError.textContent = err.message;
    addLog(`Key combo rejected (${trimmed}): ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.submitting = false;
    renderConnectionAndStatus();
    renderRunState();
    renderCatalog();
    renderScriptRunner();
    updateEditorControls();
  }
}

async function handleToggleEditMode() {
  if (!bleClient.isConnected() || !isSdHealthy() || isUsbWriteMode() || isAnyEditOperationBusy()) {
    return;
  }
  const epoch = state.sessionEpoch;
  const targetMode = isBleEditMode() ? 'RUN' : 'BLE_EDIT';
  state.modeChanging = true;
  state.editorErrorText = '';
  renderAll();

  try {
    const res = await bleClient.setMode(targetMode);
    if (isStaleSession(epoch)) {
      return;
    }
    state.status = {
      ...(state.status || {}),
      mode: res.mode || targetMode,
      sdHealthy: typeof res.sdHealthy === 'boolean' ? res.sdHealthy : state.status?.sdHealthy,
      sdStatus: typeof res.sdStatus === 'string' ? res.sdStatus : state.status?.sdStatus,
      editable: (res.mode || targetMode) === 'BLE_EDIT',
    };
    addLog(
      targetMode === 'BLE_EDIT'
        ? 'Entered BLE_EDIT mode (USB Mass Storage detached on host PC).'
        : 'Returned to RUN mode (read-only USB Mass Storage remounted).',
      targetMode === 'BLE_EDIT' ? 'warn' : 'ok',
    );
    await refreshDeviceState();
    if (isStaleSession(epoch)) {
      return;
    }
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editorErrorText = `Mode change failed: ${err.message}`;
    addLog(`set_mode(${targetMode}) failed: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.modeChanging = false;
    renderAll();
  }
}

async function handleToggleUsbWrite() {
  if (!bleClient.isConnected() || isBleEditMode() || isAnyEditOperationBusy()) {
    return;
  }
  const inUsbWrite = isUsbWriteMode();
  const inSdFault = isSdFaultMode();
  if (!inUsbWrite && !inSdFault && !isSdHealthy()) {
    return;
  }

  const epoch = state.sessionEpoch;
  const targetMode = inUsbWrite || inSdFault ? 'RUN' : 'USB_WRITE';
  state.modeChanging = true;
  state.usbWriteErrorText = '';
  renderAll();

  try {
    const res = await bleClient.setMode(targetMode);
    if (isStaleSession(epoch)) {
      return;
    }
    state.status = {
      ...(state.status || {}),
      mode: res.mode || targetMode,
      sdHealthy: typeof res.sdHealthy === 'boolean' ? res.sdHealthy : state.status?.sdHealthy,
      sdStatus: typeof res.sdStatus === 'string' ? res.sdStatus : state.status?.sdStatus,
      usbWriteEnabled:
        typeof res.usbWriteEnabled === 'boolean'
          ? res.usbWriteEnabled
          : state.status?.usbWriteEnabled,
      hostSafeEjected: Boolean(res.hostSafeEjected),
      mscStartStop: res.mscStartStop || state.status?.mscStartStop,
      editable: false,
    };
    addLog(
      targetMode === 'USB_WRITE'
        ? 'Entered USB_WRITE mode (TDONGLE mounted Read-Write on PC; safely eject before reclaiming RUN).'
        : 'Reclaimed microSD card and returned to RUN mode (read-only USB MSC remounted; catalog rescanned).',
      targetMode === 'USB_WRITE' ? 'warn' : 'ok',
    );
    await refreshDeviceState();
    if (isStaleSession(epoch)) {
      return;
    }
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.usbWriteErrorText =
      err.code === 'SAFE_EJECT_REQUIRED' ? 'Safely eject drive on PC first' : err.message;
    addLog(`set_mode(${targetMode}) refused: ${err.message}`, 'warn');
    try {
      const freshStatus = await bleClient.getStatus();
      if (!isStaleSession(epoch)) {
        state.status = freshStatus;
      }
    } catch {
      // Best-effort status sync (e.g., if transition entered SD_FAULT).
    }
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.modeChanging = false;
    renderAll();
  }
}

async function loadFileIntoEditor(path) {
  if (!bleClient.isConnected() || !isSdHealthy() || isUsbWriteMode() || isAnyEditOperationBusy()) {
    return;
  }
  const trimmed = path.trim();
  if (!isSafeEditablePath(trimmed)) {
    state.editorErrorText = 'Invalid editable path.';
    updateEditorControls();
    return;
  }

  const epoch = state.sessionEpoch;
  state.editBusy = true;
  state.editorErrorText = '';
  state.selectedPath = trimmed;
  els.editorPathInput.value = trimmed;
  state.editorStatusText = `Reading ${trimmed}...`;
  renderAll();

  try {
    const res = await bleClient.readFile(trimmed);
    if (isStaleSession(epoch)) {
      return;
    }
    let decodedText;
    try {
      decodedText = utf8Decoder.decode(res.bytes);
    } catch {
      state.editorErrorText = 'File is not valid UTF-8 and cannot be safely edited in the text editor.';
      state.editorStatusText = `Skipped non-UTF-8 file ${res.path}.`;
      addLog(`read_file(${trimmed}) rejected: file is not valid UTF-8.`, 'error');
      return;
    }
    els.editorContent.value = decodedText;
    state.editorStatusText = `Loaded ${res.path} (${res.sizeBytes} B) — ${
      isBleEditMode() ? 'editable' : 'read-only preview'
    }.`;
    addLog(`Read ${res.path} (${res.sizeBytes} B).`);
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editorErrorText = `Read failed: ${err.message}`;
    state.editorStatusText = `Could not load ${trimmed}.`;
    addLog(`read_file(${trimmed}) failed: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editBusy = false;
    renderAll();
  }
}

async function loadSidecarIntoEditor(sidecarPath, fallbackName = 'New Script') {
  if (!bleClient.isConnected() || !isSdHealthy() || isUsbWriteMode() || isAnyEditOperationBusy()) {
    return;
  }
  const epoch = state.sessionEpoch;
  state.editBusy = true;
  state.editorErrorText = '';
  state.selectedPath = sidecarPath;
  els.editorPathInput.value = sidecarPath;
  state.editorStatusText = `Loading sidecar ${sidecarPath}...`;
  renderAll();

  try {
    const res = await bleClient.readFile(sidecarPath);
    if (isStaleSession(epoch)) {
      return;
    }
    let decodedText;
    try {
      decodedText = utf8Decoder.decode(res.bytes);
    } catch {
      state.editorErrorText = 'File is not valid UTF-8 and cannot be safely edited in the text editor.';
      state.editorStatusText = `Skipped non-UTF-8 sidecar ${res.path}.`;
      addLog(`read_file(${sidecarPath}) rejected: sidecar is not valid UTF-8.`, 'error');
      return;
    }
    els.editorContent.value = decodedText;
    state.editorStatusText = `Loaded sidecar ${res.path} (${res.sizeBytes} B).`;
    addLog(`Read sidecar ${res.path} (${res.sizeBytes} B).`);
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    if (err.code === 'FILE_NOT_FOUND' || err.code === 'NOT_FOUND') {
      const template = {
        name: fallbackName,
        description: '',
        os: 'any',
        mode: 'hid_raw',
        openShell: 'active_window',
        admin: false,
        autoApproveUac: false,
        keepOpen: false,
        confirmButton: true,
        params: [],
      };
      els.editorContent.value = `${JSON.stringify(template, null, 2)}\n`;
      state.editorStatusText = isBleEditMode()
        ? `No existing ${sidecarPath}; starter template loaded (click Save File to create).`
        : `No sidecar found at ${sidecarPath}. Enter BLE_EDIT to create one.`;
      addLog(`Sidecar ${sidecarPath} not found; loaded starter template.`, 'info');
    } else {
      state.editorErrorText = `Sidecar load failed: ${err.message}`;
      addLog(`read_file(${sidecarPath}) failed: ${err.message}`, 'error');
    }
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editBusy = false;
    renderAll();
  }
}

function handleNewScriptClick() {
  const defaultPath = '/scripts/new-script.txt';
  state.selectedPath = defaultPath;
  els.editorPathInput.value = defaultPath;
  els.editorContent.value = '';
  state.editorErrorText = '';
  state.editorStatusText = isBleEditMode()
    ? 'Ready to create a new script in /scripts/.'
    : 'Enter BLE_EDIT to save a new script.';
  renderAll();
  els.editorPathInput.focus();
}

async function handleLocalFileUpload(event) {
  const input = event.target;
  const file = input.files?.[0];
  input.value = '';
  if (!file) {
    return;
  }
  if (!isBleEditMode() || !isSdHealthy() || isAnyEditOperationBusy()) {
    return;
  }

  const epoch = state.sessionEpoch;
  const candidatePath = `/scripts/${file.name}`;
  if (!isSafeEditablePath(candidatePath)) {
    state.editorErrorText =
      `Local file '${file.name}' cannot be uploaded: filename must match /scripts/<safe-name>.(ps1|bat|cmd|sh|txt|ducky|json) using ASCII letters, digits, '.', '_', or '-' only.`;
    addLog(state.editorErrorText, 'error');
    updateEditorControls();
    return;
  }

  const maxFileBytes = state.status?.maxFileBytes ?? MAX_EDITABLE_FILE_BYTES;
  if (file.size > maxFileBytes) {
    state.editorErrorText = `Local file '${file.name}' is ${file.size} bytes, exceeding the ${maxFileBytes}-byte limit.`;
    addLog(state.editorErrorText, 'error');
    updateEditorControls();
    return;
  }

  try {
    const buffer = await file.arrayBuffer();
    if (
      isStaleSession(epoch) ||
      !isBleEditMode() ||
      !isSdHealthy() ||
      isAnyEditOperationBusy()
    ) {
      return;
    }
    const bytes = new Uint8Array(buffer);
    if (bytes.length > maxFileBytes) {
      state.editorErrorText = `Local file '${file.name}' exceeds ${maxFileBytes}-byte limit.`;
      updateEditorControls();
      return;
    }

    let decodedText;
    try {
      decodedText = utf8Decoder.decode(bytes);
    } catch {
      state.editorErrorText =
        `Local file '${file.name}' is not valid UTF-8 and cannot be safely edited in the text editor.`;
      addLog(state.editorErrorText, 'error');
      updateEditorControls();
      return;
    }

    els.editorPathInput.value = candidatePath;
    state.selectedPath = candidatePath;
    els.editorContent.value = decodedText;
    state.editorErrorText = '';
    state.editorStatusText = `Loaded local file '${file.name}' (${bytes.length} B). Click Save File to write to microSD.`;
    addLog(`Loaded local file '${file.name}' (${bytes.length} B) into editor.`);
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editorErrorText = `Failed reading local file: ${err.message}`;
    addLog(state.editorErrorText, 'error');
  }
  if (!isStaleSession(epoch)) {
    renderAll();
  }
}

async function handleSaveFile() {
  if (!isBleEditMode() || !isSdHealthy() || isAnyEditOperationBusy()) {
    return;
  }
  const path = els.editorPathInput.value.trim();
  const content = els.editorContent.value;
  if (!isSafeEditablePath(path)) {
    state.editorErrorText = 'Invalid editable path.';
    updateEditorControls();
    return;
  }
  const byteLen = utf8Encoder.encode(content).length;
  if (byteLen > MAX_EDITABLE_FILE_BYTES) {
    state.editorErrorText = `File exceeds ${MAX_EDITABLE_FILE_BYTES}-byte maximum.`;
    updateEditorControls();
    return;
  }

  const epoch = state.sessionEpoch;
  state.editBusy = true;
  state.editorErrorText = '';
  state.editorStatusText = `Writing ${path} (${byteLen} B at ${bleClient.getChunkMaxBytes()} B/chunk)...`;
  renderAll();

  try {
    const res = await bleClient.writeFile(path, content);
    if (isStaleSession(epoch)) {
      return;
    }
    state.editorStatusText = `Saved ${res.path} (${res.sizeBytes} B) atomically.`;
    addLog(`Saved ${res.path} (${res.sizeBytes} B).`, 'ok');
    await refreshDeviceState();
    if (isStaleSession(epoch)) {
      return;
    }
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editorErrorText = `Save failed: ${err.message}`;
    state.editorStatusText = `Failed to save ${path}.`;
    addLog(`write_file(${path}) failed: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editBusy = false;
    renderAll();
  }
}

async function handleDeleteFile() {
  if (!isBleEditMode() || !isSdHealthy() || isAnyEditOperationBusy()) {
    return;
  }
  const path = els.editorPathInput.value.trim();
  if (!isDeletablePath(path)) {
    state.editorErrorText = 'Only /scripts/<name> files can be deleted (protected files are blocked).';
    updateEditorControls();
    return;
  }

  const epoch = state.sessionEpoch;
  const confirmed = window.confirm(`Delete ${path} from the microSD card?`);
  if (!confirmed) {
    return;
  }
  if (
    isStaleSession(epoch) ||
    !isBleEditMode() ||
    !isSdHealthy() ||
    isAnyEditOperationBusy()
  ) {
    return;
  }

  state.editBusy = true;
  state.editorErrorText = '';
  state.editorStatusText = `Deleting ${path}...`;
  renderAll();

  try {
    await bleClient.deleteFile(path);
    if (isStaleSession(epoch)) {
      return;
    }
    els.editorContent.value = '';
    state.editorStatusText = `Deleted ${path}.`;
    addLog(`Deleted ${path}.`, 'warn');
    await refreshDeviceState();
    if (isStaleSession(epoch)) {
      return;
    }
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editorErrorText = `Delete failed: ${err.message}`;
    addLog(`delete_file(${path}) failed: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editBusy = false;
    renderAll();
  }
}

async function handleSaveConfig(event) {
  event.preventDefault();
  if (!isBleEditMode() || !isSdHealthy() || isAnyEditOperationBusy()) {
    return;
  }

  const configPayload = {
    deviceName: els.cfgDeviceName.value.trim() || 'ScriptKnife',
    volumeLabel: els.cfgVolumeLabel.value.trim() || 'TDONGLE',
    keyDelayMs: parseIntOr(els.cfgKeyDelay.value, 8),
    shellDelayMs: parseIntOr(els.cfgShellDelay.value, 600),
    uacDelayMs: parseIntOr(els.cfgUacDelay.value, 1500),
    cmdReadyDelayMs: parseIntOr(els.cfgCmdReadyDelay.value, 800),
    lineDelayMs: parseIntOr(els.cfgLineDelay.value, 30),
    requireConfirmTap: Boolean(els.cfgConfirmTap.checked),
  };

  const epoch = state.sessionEpoch;
  state.editBusy = true;
  state.configStatusText = 'Saving /config.json...';
  renderAll();

  try {
    const res = await bleClient.setConfig(configPayload);
    if (isStaleSession(epoch)) {
      return;
    }
    const saved = res?.config || configPayload;
    state.config = saved;
    populateConfigForm(saved);
    state.configStatusText = 'Saved /config.json successfully.';
    addLog('Saved dongle configuration (/config.json).', 'ok');
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.configStatusText = `Save failed: ${err.message}`;
    addLog(`set_config failed: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.editBusy = false;
    renderAll();
  }
}

async function handleLargerFramesToggle() {
  if (!bleClient.isConnected() || isAnyEditOperationBusy()) {
    els.largerFramesToggle.checked = state.largerFramesEnabled;
    return;
  }

  const epoch = state.sessionEpoch;
  const wantLarger = Boolean(els.largerFramesToggle.checked);
  state.mtuChanging = true;
  renderAll();

  try {
    const res = await bleClient.configureNegotiatedChunkSize(state.status, wantLarger);
    if (isStaleSession(epoch)) {
      return;
    }
    if (state.status) {
      state.status = {
        ...state.status,
        chunkMaxBytes: res.chunkMaxBytes,
        negotiatedMtu: res.negotiatedMtu ?? state.status.negotiatedMtu,
        maxSupportedChunkBytes: res.maxSupportedChunkBytes ?? state.status.maxSupportedChunkBytes,
      };
    }
    state.largerFramesEnabled = !res.fallback && res.chunkMaxBytes > BLE_BASELINE_CHUNK_BYTES;
    if (wantLarger && res.fallback) {
      addLog(
        `Negotiated larger frames unavailable (${res.error?.message || 'MTU <= 23'}); using 20 B baseline.`,
        'warn',
      );
    } else if (state.largerFramesEnabled) {
      addLog(`Negotiated larger frames enabled: ${res.chunkMaxBytes} B per chunk.`, 'ok');
    } else {
      addLog('Switched back to 20 B baseline frame size.');
    }
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    state.largerFramesEnabled = false;
    addLog(`Frame size change failed (${err.message}); using 20 B baseline.`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.mtuChanging = false;
    renderAll();
  }
}

async function registerServiceWorker() {
  if (!('serviceWorker' in navigator)) {
    els.swStatus.textContent = 'Offline Cache: Unsupported';
    els.swStatus.className = 'badge badge-muted';
    return;
  }

  try {
    const hadController = Boolean(navigator.serviceWorker.controller);
    let reloadingForSwUpdate = false;
    const reg = await navigator.serviceWorker.register('./sw.js', { scope: './' });
    const updateBadge = () => {
      if (navigator.serviceWorker.controller || reg.active) {
        els.swStatus.textContent = 'Offline Cache: Ready';
        els.swStatus.className = 'badge badge-ok';
      } else {
        els.swStatus.textContent = 'Offline Cache: Installing...';
        els.swStatus.className = 'badge badge-warn';
      }
    };
    updateBadge();
    reg.installing?.addEventListener('statechange', updateBadge);
    reg.waiting?.addEventListener('statechange', updateBadge);
    reg.addEventListener('updatefound', () => {
      reg.installing?.addEventListener('statechange', updateBadge);
    });
    navigator.serviceWorker.addEventListener('controllerchange', () => {
      updateBadge();
      if (hadController && !reloadingForSwUpdate && !bleClient.isConnected()) {
        reloadingForSwUpdate = true;
        window.location.reload();
      }
    });
  } catch (err) {
    els.swStatus.textContent = 'Offline Cache: Disabled';
    els.swStatus.className = 'badge badge-warn';
    addLog(`Service Worker registration skipped: ${err.message}`, 'warn');
  }
}

els.connectBtn.addEventListener('click', handleConnectClick);
els.disconnectBtn.addEventListener('click', handleDisconnectClick);
els.refreshBtn.addEventListener('click', handleRefreshClick);
els.stopBtn.addEventListener('click', handleStopClick);
els.testForm.addEventListener('submit', handleSubmitLabel);
els.labelInput.addEventListener('input', updateLabelValidationUi);

els.runnerForm.addEventListener('submit', handleSubmitCatalogScript);
els.runnerAppendEnter.addEventListener('change', () => {
  state.runnerAppendEnter = Boolean(els.runnerAppendEnter.checked);
  state.runnerErrorText = '';
  renderScriptRunner();
});
els.runnerAllowMultiline.addEventListener('change', () => {
  state.runnerAllowMultiline = Boolean(els.runnerAllowMultiline.checked);
  state.runnerErrorText = '';
  renderScriptRunner();
});

els.quickTypeForm.addEventListener('submit', handleSubmitQuickType);
els.quickTypeInput.addEventListener('input', updateQuickTypeUi);
els.quickTypeAllowMultiline.addEventListener('change', updateQuickTypeUi);

els.quickKeysGrid.addEventListener('click', (event) => {
  const btn = event.target.closest('.quick-key-btn');
  if (!btn || btn.disabled) {
    return;
  }
  handleSendKeyCombo(btn.dataset.combo || '');
});
els.customComboForm.addEventListener('submit', (event) => {
  event.preventDefault();
  handleSendKeyCombo(els.customComboInput.value);
});

els.toggleEditModeBtn.addEventListener('click', handleToggleEditMode);
els.toggleUsbWriteBtn.addEventListener('click', handleToggleUsbWrite);
els.loadFileBtn.addEventListener('click', () => loadFileIntoEditor(els.editorPathInput.value));
els.loadSidecarBtn.addEventListener('click', () =>
  loadSidecarIntoEditor(deriveSidecarPath(els.editorPathInput.value.trim())),
);
els.newScriptBtn.addEventListener('click', handleNewScriptClick);
els.editorFileUpload.addEventListener('change', handleLocalFileUpload);
els.editorPathInput.addEventListener('input', () => {
  state.editorErrorText = '';
  updateEditorControls();
});
els.editorContent.addEventListener('input', () => {
  state.editorErrorText = '';
  updateEditorControls();
});
els.saveFileBtn.addEventListener('click', handleSaveFile);
els.deleteFileBtn.addEventListener('click', handleDeleteFile);
els.configForm.addEventListener('submit', handleSaveConfig);
els.largerFramesToggle.addEventListener('change', handleLargerFramesToggle);
els.liveConfirmTapToggle.addEventListener('change', async () => {
  if (!bleClient.isConnected() || state.confirmTapChanging || isRunActive(state.activeRun)) {
    renderConnectionAndStatus();
    return;
  }
  const desired = Boolean(els.liveConfirmTapToggle.checked);
  const epoch = state.sessionEpoch;
  state.confirmTapChanging = true;
  renderConnectionAndStatus();

  try {
    const res = await bleClient.setConfirmTap(desired);
    if (isStaleSession(epoch)) {
      return;
    }
    const applied = Boolean(res.requireConfirmTap);
    if (state.status) {
      state.status.requireConfirmTap = applied;
    }
    if (state.config) {
      state.config.requireConfirmTap = applied;
    }
    els.cfgConfirmTap.checked = applied;
    addLog(
      applied
        ? 'Physical GPIO0 button confirmation ENABLED.'
        : `Physical GPIO0 button confirmation DISABLED for this session${
            res.persisted ? ' (and saved to /config.json)' : ' (save in BLE_EDIT Config Editor to persist across reboots)'
          }.`,
      applied ? 'info' : 'warn',
    );
  } catch (err) {
    if (isStaleSession(epoch)) {
      return;
    }
    addLog(`Failed to update physical button confirmation setting: ${err.message}`, 'error');
  } finally {
    if (isStaleSession(epoch)) {
      return;
    }
    state.confirmTapChanging = false;
    renderAll();
  }
});

els.clearLogBtn.addEventListener('click', () => {
  state.logs = [];
  state.unreadAlerts = 0;
  renderTabs();
  renderLogs();
});

for (const btn of els.tabButtons) {
  btn.addEventListener('click', () => {
    setActiveTab(btn.dataset.tab);
  });
  btn.addEventListener('keydown', (event) => {
    if (event.key !== 'ArrowRight' && event.key !== 'ArrowLeft') {
      return;
    }
    const idx = els.tabButtons.indexOf(btn);
    if (idx < 0) {
      return;
    }
    const delta = event.key === 'ArrowRight' ? 1 : -1;
    const next = els.tabButtons[(idx + delta + els.tabButtons.length) % els.tabButtons.length];
    setActiveTab(next.dataset.tab);
    next.focus();
  });
}

if (els.catalogFilterBar) {
  els.catalogFilterBar.addEventListener('click', (event) => {
    const chip = event.target.closest('.filter-chip');
    if (!chip) {
      return;
    }
    state.catalogFilter = chip.dataset.filter || 'all';
    renderCatalog();
  });
}

if (els.catalogSearchInput) {
  els.catalogSearchInput.addEventListener('input', () => {
    state.catalogSearch = els.catalogSearchInput.value;
    renderCatalog();
  });
}

renderLogs();
renderAll();
registerServiceWorker();
