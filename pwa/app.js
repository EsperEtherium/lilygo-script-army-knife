import {
  BLE_BASELINE_CHUNK_BYTES,
  MAX_TEST_LABEL_BYTES,
  MAX_WIRE_MESSAGE_BYTES_M1,
  ScriptKnifeBleClient,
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
  infoWireLimit: document.getElementById('info-wire-limit'),
  infoVolumeLabel: document.getElementById('info-volume-label'),
  infoKeyDelay: document.getElementById('info-key-delay'),
  infoConfirmTap: document.getElementById('info-confirm-tap'),

  eventLog: document.getElementById('event-log'),
  clearLogBtn: document.getElementById('clear-log-btn'),
};

const state = {
  connected: false,
  connecting: false,
  submitting: false,
  deviceName: '',
  status: null,
  config: null,
  scripts: [],
  activeRun: null,
  logs: [],
};

const utf8Encoder = new TextEncoder();

const bleClient = new ScriptKnifeBleClient({
  onConnect: (info) => {
    addLog(`Connected to ${info.name}`);
  },
  onEvent: (evt) => {
    handleActionProgress(evt);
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
  if (state.logs.length > 40) {
    state.logs.length = 40;
  }
  renderLogs();
}

function isRunActive(run) {
  return Boolean(run && ACTIVE_STAGES.has(run.stage));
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
  els.refreshBtn.disabled = !state.connected || state.submitting;
  els.stopBtn.disabled = !state.connected || !active;
  els.submitLabelBtn.disabled = !state.connected || state.submitting || active;

  // SD Health Banner
  if (!state.connected || !state.status) {
    els.sdBanner.hidden = true;
  } else if (state.status.sdHealthy) {
    els.sdBanner.hidden = false;
    els.sdBanner.className = 'banner banner-ok';
    els.sdBanner.textContent = `microSD ready (${state.status.sdStatus || 'OK'}) — Read-only USB drive active; ${state.status.scriptCount ?? state.scripts.length} script(s) indexed.`;
  } else {
    const fault = state.status.sdStatus || 'NO SD CARD';
    els.sdBanner.hidden = false;
    els.sdBanner.className = 'banner banner-danger';
    els.sdBanner.textContent = `microSD unavailable (${fault}) — Read-only catalog disabled, but type_test_label remains fully operational.`;
  }
}

function renderRunState() {
  const run = state.activeRun;
  if (!run) {
    els.runStageBadge.textContent = STAGE_LABELS.idle;
    els.runStageBadge.className = 'badge badge-muted';
    els.runMeta.textContent = state.connected
      ? 'No active run. Submit a test label below.'
      : 'Connect to a paired ScriptKnife dongle to start.';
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

function renderCatalog() {
  els.catalogList.textContent = '';
  els.catalogCount.textContent = String(state.scripts.length);

  if (!state.connected) {
    els.catalogEmpty.hidden = false;
    els.catalogEmpty.textContent = 'Connect to view read-only scripts on the microSD card.';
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
  for (const item of state.scripts) {
    const li = document.createElement('li');
    li.className = 'catalog-item';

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
    fileLine.textContent = `${item.filename} • ${item.sizeBytes ?? 0} B • Read-only in M1`;

    const desc = document.createElement('p');
    desc.className = 'catalog-desc';
    desc.textContent = item.description || 'No description.';

    li.append(header, fileLine, desc);
    els.catalogList.appendChild(li);
  }
}

function renderDeviceInfo() {
  els.infoBleName.textContent = state.status?.bleName || state.deviceName || '--';
  els.infoChunkSize.textContent = `${state.status?.chunkMaxBytes ?? BLE_BASELINE_CHUNK_BYTES} B`;
  els.infoWireLimit.textContent = `${state.status?.maxWireBytes ?? MAX_WIRE_MESSAGE_BYTES_M1} B`;
  els.infoVolumeLabel.textContent = state.config?.volumeLabel || '--';
  els.infoKeyDelay.textContent = state.config?.keyDelayMs !== undefined ? `${state.config.keyDelayMs} ms` : '--';
  els.infoConfirmTap.textContent = state.config?.requireConfirmTap !== undefined
    ? (state.config.requireConfirmTap ? 'Required' : 'Bypassed')
    : '--';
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
}

function handleDisconnect(info) {
  const hadActive = isRunActive(state.activeRun);
  state.connected = false;
  state.connecting = false;
  state.submitting = false;
  state.status = null;
  state.config = null;
  state.scripts = [];
  state.activeRun = null;

  const extra = hadActive ? ' Active run cleared (will NOT replay on reconnect).' : '';
  addLog(`${info?.message || 'Disconnected'}.${extra}`, 'warn');
  renderAll();
}

async function refreshDeviceState() {
  if (!bleClient.isConnected()) {
    return;
  }
  const status = await bleClient.getStatus();
  state.status = status;
  state.activeRun = status.activeRun || state.activeRun;
  if (!status.activeRun && isRunActive(state.activeRun)) {
    state.activeRun = null;
  }

  const [scriptsRes, configRes] = await Promise.all([
    bleClient.listScripts().catch((err) => {
      addLog(`Failed to load script catalog: ${err.message}`, 'warn');
      return { scripts: [] };
    }),
    bleClient.getConfig().catch((err) => {
      addLog(`Failed to load device config: ${err.message}`, 'warn');
      return null;
    }),
  ]);

  state.scripts = Array.isArray(scriptsRes?.scripts) ? scriptsRes.scripts : [];
  state.config = configRes;
  renderAll();
}

async function handleConnectClick() {
  if (state.connecting || state.connected) {
    return;
  }
  state.connecting = true;
  renderConnectionAndStatus();

  try {
    const info = await bleClient.connect();
    state.connected = true;
    state.connecting = false;
    state.deviceName = info.name;
    await refreshDeviceState();
  } catch (err) {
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
  try {
    await refreshDeviceState();
    addLog('Status and microSD catalog refreshed.');
  } catch (err) {
    addLog(`Refresh failed: ${err.message}`, 'error');
  }
}

async function handleStopClick() {
  if (!bleClient.isConnected()) {
    return;
  }
  const targetRunId = state.activeRun?.runId || '';
  try {
    const res = await bleClient.abortRun(targetRunId);
    addLog(
      res.aborted
        ? `Remote STOP acknowledged for run ${targetRunId || '(active)'}.`
        : 'Remote STOP sent (no active run remained).',
      'warn',
    );
  } catch (err) {
    addLog(`STOP failed: ${err.message}`, 'error');
  }
}

async function handleSubmitLabel(event) {
  event.preventDefault();
  if (!bleClient.isConnected() || state.submitting) {
    return;
  }

  const label = els.labelInput.value;
  const check = validateTestLabel(label);
  if (!check.valid) {
    els.labelError.hidden = false;
    els.labelError.textContent = check.error;
    return;
  }

  state.submitting = true;
  renderConnectionAndStatus();

  try {
    const res = await bleClient.submitAction('type_test_label', { label });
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
    addLog(`Submit rejected: ${err.message}`, 'error');
  } finally {
    state.submitting = false;
    renderConnectionAndStatus();
    renderRunState();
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
els.clearLogBtn.addEventListener('click', () => {
  state.logs = [];
  renderLogs();
});

renderLogs();
renderAll();
registerServiceWorker();
