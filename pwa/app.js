import {
  BLE_BASELINE_CHUNK_BYTES,
  MAX_EDITABLE_FILE_BYTES,
  MAX_TEST_LABEL_BYTES,
  MAX_WIRE_MESSAGE_BYTES_M2,
  ScriptKnifeBleClient,
  isDeletablePath,
  isSafeEditablePath,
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
  approval_keystroke_sent: 'Approval Keystroke Sent',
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
  runStageBadge: document.getElementById('run-stage-badge'),
  runMeta: document.getElementById('run-meta'),
  runProgressBar: document.getElementById('run-progress-bar'),
  runProgressText: document.getElementById('run-progress-text'),
  runDetail: document.getElementById('run-detail'),
  runOutcomeNote: document.getElementById('run-outcome-note'),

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

  testForm: document.getElementById('test-label-form'),
  labelInput: document.getElementById('test-label-input'),
  labelCounter: document.getElementById('label-counter'),
  labelError: document.getElementById('label-error'),
  submitLabelBtn: document.getElementById('submit-label-btn'),

  catalogList: document.getElementById('catalog-list'),
  catalogEmpty: document.getElementById('catalog-empty'),
  catalogCount: document.getElementById('catalog-count'),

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
  largerFramesEnabled: false,
  deviceName: '',
  status: null,
  config: null,
  scripts: [],
  activeRun: null,
  selectedPath: '/scripts/sample-readme.txt',
  editorStatusText: 'Connect to browse or edit files.',
  editorErrorText: '',
  configStatusText: '',
  logs: [],
};

const utf8Encoder = new TextEncoder();
const utf8Decoder = new TextDecoder('utf-8', { fatal: true });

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
  renderLogs();
}

function isRunActive(run) {
  return Boolean(run && ACTIVE_STAGES.has(run.stage));
}

function isBleEditMode() {
  return Boolean(state.connected && state.status?.mode === 'BLE_EDIT');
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
  const name = path.slice('/scripts/'.length);
  const dot = name.lastIndexOf('.');
  const stem = dot > 0 ? name.slice(0, dot) : name;
  return `/scripts/${stem || 'new-script'}.json`;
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
  els.submitLabelBtn.disabled =
    !state.connected || state.submitting || active || inBleEdit || state.modeChanging;

  // SD Health Banner
  if (!state.connected || !state.status) {
    els.sdBanner.hidden = true;
  } else if (state.status.sdHealthy) {
    els.sdBanner.hidden = false;
    if (inBleEdit) {
      els.sdBanner.className = 'banner banner-warn';
      els.sdBanner.textContent = `microSD in BLE_EDIT (${state.status.sdStatus || 'OK'}) — USB drive detached on PC; ${state.status.scriptCount ?? state.scripts.length} script(s) indexed.`;
    } else {
      els.sdBanner.className = 'banner banner-ok';
      els.sdBanner.textContent = `microSD ready (${state.status.sdStatus || 'OK'}) — Read-only USB drive active; ${state.status.scriptCount ?? state.scripts.length} script(s) indexed.`;
    }
  } else {
    const fault = state.status.sdStatus || 'NO SD CARD';
    els.sdBanner.hidden = false;
    els.sdBanner.className = 'banner banner-danger';
    els.sdBanner.textContent = `microSD unavailable (${fault}) — Catalog & BLE_EDIT disabled, but type_test_label remains fully operational.`;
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
      els.runMeta.textContent = 'HID actions paused while BLE_EDIT mode is active. Return to RUN to run actions.';
    } else {
      els.runMeta.textContent = 'No active run. Submit a test label below.';
    }
    els.runProgressBar.style.width = '0%';
    els.runProgressText.textContent = '0%';
    els.runDetail.textContent = 'Waiting for action.';
    els.runOutcomeNote.hidden = true;
    els.runCard.dataset.stage = 'idle';
    return;
  }

  const stage = run.stage || 'idle';
  const pct = Math.max(0, Math.min(100, Number(run.percent) || 0));
  els.runStageBadge.textContent = STAGE_LABELS[stage] || stage;
  els.runCard.dataset.stage = stage;

  if (stage === 'hid_reports_sent') {
    els.runStageBadge.className = 'badge badge-ok';
  } else if (stage === 'aborted' || stage === 'error') {
    els.runStageBadge.className = 'badge badge-danger';
  } else if (stage === 'awaiting_button') {
    els.runStageBadge.className = 'badge badge-warn';
  } else if (stage === 'typing') {
    els.runStageBadge.className = 'badge badge-info';
  } else {
    els.runStageBadge.className = 'badge badge-muted';
  }

  els.runMeta.textContent = `Action: ${run.actionId || 'type_test_label'} • Run ID: ${run.runId || '--'}`;
  els.runProgressBar.style.width = `${pct}%`;
  els.runProgressText.textContent = `${pct}%`;

  if (stage === 'awaiting_button') {
    els.runDetail.textContent =
      'Press GPIO0 physically on the T-Dongle-S3 to confirm (if already held, release and press freshly).';
    els.runOutcomeNote.hidden = true;
  } else if (stage === 'hid_reports_sent') {
    els.runDetail.textContent = run.detail || 'HID reports sent';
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
  } else if (!sdOk) {
    els.editorModeChip.textContent = 'SD Unavailable';
    els.editorModeChip.className = 'badge badge-danger';
  } else {
    els.editorModeChip.textContent = 'Read-Only Preview';
    els.editorModeChip.className = 'badge badge-ok';
  }

  els.toggleEditModeBtn.textContent = inBleEdit
    ? (state.modeChanging ? 'Returning to RUN...' : 'Exit BLE_EDIT (Return to RUN)')
    : (state.modeChanging ? 'Entering BLE_EDIT...' : 'Enter BLE_EDIT');
  els.toggleEditModeBtn.disabled = !connected || !sdOk || activeRun || busy;

  els.bleEditBanner.hidden = !inBleEdit;

  els.editorPathInput.disabled = !connected || !sdOk || busy;
  els.loadFileBtn.disabled = !connected || !sdOk || busy || !pathValid;
  els.loadSidecarBtn.disabled = !connected || !sdOk || busy;
  els.newScriptBtn.disabled = !connected || !sdOk || busy;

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
    errorMsg = 'Path must be /config.json or /scripts/<name>.(ps1|bat|cmd|sh|txt|json).';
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

function renderCatalog() {
  els.catalogList.textContent = '';
  els.catalogCount.textContent = String(state.scripts.length);

  if (!state.connected) {
    els.catalogEmpty.hidden = false;
    els.catalogEmpty.textContent =
      'Connect to browse scripts on the microSD card. Click any script to open in the editor.';
    return;
  }

  if (state.scripts.length === 0) {
    els.catalogEmpty.hidden = false;
    els.catalogEmpty.textContent = state.status?.sdHealthy
      ? 'No supported scripts found in /scripts/ on the microSD card.'
      : 'No microSD catalog available (type_test_label does not require a microSD card).';
    return;
  }

  els.catalogEmpty.hidden = true;
  const activePath = els.editorPathInput.value.trim();

  for (const item of state.scripts) {
    const scriptPath = `/scripts/${item.filename}`;
    const li = document.createElement('li');
    li.className = 'catalog-item';
    if (activePath === scriptPath) {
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
    osTag.textContent = item.os || 'any';

    const modeTag = document.createElement('span');
    modeTag.className = 'chip';
    modeTag.textContent = item.mode || 'hid_raw';

    tags.append(osTag, modeTag);
    header.append(title, tags);

    const fileLine = document.createElement('div');
    fileLine.className = 'catalog-file';
    fileLine.textContent = `${scriptPath} • ${item.sizeBytes ?? 0} B • ${
      isBleEditMode() ? 'Click to edit' : 'Click to preview'
    }`;

    const desc = document.createElement('p');
    desc.className = 'catalog-desc';
    desc.textContent = item.description || 'No description.';

    const actions = document.createElement('div');
    actions.className = 'catalog-item-actions';

    const openBtn = document.createElement('button');
    openBtn.type = 'button';
    openBtn.className = 'btn btn-small btn-secondary';
    openBtn.textContent = isBleEditMode() ? 'Edit Script' : 'Preview Script';
    openBtn.disabled = isAnyEditOperationBusy();
    openBtn.addEventListener('click', (e) => {
      e.stopPropagation();
      loadFileIntoEditor(scriptPath);
    });

    const sidecarPath = deriveSidecarPath(scriptPath);
    const sidecarBtn = document.createElement('button');
    sidecarBtn.type = 'button';
    sidecarBtn.className = 'btn btn-small btn-secondary';
    sidecarBtn.textContent = 'Sidecar .json';
    sidecarBtn.disabled = isAnyEditOperationBusy();
    sidecarBtn.addEventListener('click', (e) => {
      e.stopPropagation();
      loadSidecarIntoEditor(sidecarPath, item.name || item.filename);
    });

    actions.append(openBtn, sidecarBtn);
    li.append(header, fileLine, desc, actions);
    li.addEventListener('click', () => {
      if (!isAnyEditOperationBusy()) {
        loadFileIntoEditor(scriptPath);
      }
    });
    els.catalogList.appendChild(li);
  }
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
  els.infoConfirmTap.textContent =
    state.config?.requireConfirmTap !== undefined
      ? (state.config.requireConfirmTap ? 'Required' : 'Bypassed')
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

function renderAll() {
  renderCompatBanner();
  renderConnectionAndStatus();
  renderRunState();
  renderCatalog();
  renderDeviceInfo();
  updateEditorControls();
  updateLabelValidationUi();
}

function handleActionProgress(evt) {
  state.activeRun = {
    runId: evt.runId || state.activeRun?.runId || '',
    actionId: evt.actionId || state.activeRun?.actionId || 'type_test_label',
    stage: evt.stage || 'idle',
    percent: Number(evt.percent) || 0,
    includesAutoUac: Boolean(evt.includesAutoUac),
    detail: evt.detail || '',
  };

  const level =
    evt.stage === 'aborted' || evt.stage === 'error'
      ? 'warn'
      : evt.stage === 'hid_reports_sent'
        ? 'ok'
        : 'info';
  addLog(
    `[${state.activeRun.runId}] ${evt.stage} (${state.activeRun.percent}%): ${evt.detail || ''}`,
    level,
  );
  renderConnectionAndStatus();
  renderRunState();
  updateEditorControls();
}

function handleModeChanged(evt) {
  const newMode = evt.mode || 'RUN';
  if (!state.status) {
    state.status = { mode: newMode };
  } else {
    state.status = {
      ...state.status,
      mode: newMode,
      sdHealthy: typeof evt.sdHealthy === 'boolean' ? evt.sdHealthy : state.status.sdHealthy,
      sdStatus: typeof evt.sdStatus === 'string' ? evt.sdStatus : state.status.sdStatus,
      editable: newMode === 'BLE_EDIT',
    };
  }
  addLog(
    `Mode changed to ${newMode} (SD: ${state.status.sdStatus || (state.status.sdHealthy ? 'OK' : 'UNAVAILABLE')}).`,
    newMode === 'SD_FAULT' ? 'error' : newMode === 'BLE_EDIT' ? 'warn' : 'ok',
  );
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
  state.editorStatusText = 'Disconnected — chunk size reset to 20 B baseline.';
  state.editorErrorText = '';
  state.configStatusText = '';

  els.largerFramesToggle.checked = false;
  populateConfigForm(null);

  const notes = [];
  if (hadActive) {
    notes.push('Active run cleared');
  }
  if (wasEditing) {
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
  state.activeRun = status.activeRun || state.activeRun;
  if (!status.activeRun && isRunActive(state.activeRun)) {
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
  if (!bleClient.isConnected() || state.submitting || isBleEditMode()) {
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
    state.activeRun = {
      runId: res.runId,
      actionId: res.actionId,
      stage: res.stage || 'awaiting_button',
      percent: 0,
      includesAutoUac: false,
      detail: 'Awaiting physical button confirmation',
    };
    addLog(`Submitted type_test_label (run ${res.runId}); press GPIO0 on dongle to confirm.`, 'info');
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
    updateEditorControls();
  }
}

async function handleToggleEditMode() {
  if (!bleClient.isConnected() || !isSdHealthy() || isAnyEditOperationBusy()) {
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

async function loadFileIntoEditor(path) {
  if (!bleClient.isConnected() || !isSdHealthy() || isAnyEditOperationBusy()) {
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
  if (!bleClient.isConnected() || !isSdHealthy() || isAnyEditOperationBusy()) {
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
      `Local file '${file.name}' cannot be uploaded: filename must match /scripts/<safe-name>.(ps1|bat|cmd|sh|txt|json) using ASCII letters, digits, '.', '_', or '-' only.`;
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
    navigator.serviceWorker.addEventListener('controllerchange', updateBadge);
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

els.toggleEditModeBtn.addEventListener('click', handleToggleEditMode);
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

els.clearLogBtn.addEventListener('click', () => {
  state.logs = [];
  renderLogs();
});

renderLogs();
renderAll();
registerServiceWorker();
