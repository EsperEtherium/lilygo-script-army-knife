// Pure ES Module for Milestone 1 Web Bluetooth 20-byte framing,
// raw-byte UTF-8 reassembly, and disconnect-safe command transport.
// Zero external dependencies; works completely offline.

export const BLE_UUIDS = Object.freeze({
  SERVICE: '4f9a0001-7c3b-4e82-9a1d-5b6c7d8e9f00',
  CTRL_TX: '4f9a0002-7c3b-4e82-9a1d-5b6c7d8e9f00',
  CTRL_RX: '4f9a0003-7c3b-4e82-9a1d-5b6c7d8e9f00',
});

export const BLE_FRAME_HEADER_BYTES = 4;
export const BLE_BASELINE_CHUNK_BYTES = 20;
export const BLE_FRAME_FLAG_START = 0x01;
export const BLE_FRAME_FLAG_END = 0x02;

export const MAX_WIRE_MESSAGE_BYTES_M1 = 4096;
export const BLE_REASSEMBLY_TIMEOUT_MS = 5000;
export const MAX_TEST_LABEL_BYTES = 64;

export const FRAME_ERROR_CODES = Object.freeze({
  MALFORMED: 'FRAME_MALFORMED',
  SEQ_ERROR: 'FRAME_SEQ_ERROR',
  TOO_LARGE: 'FRAME_TOO_LARGE',
  TIMEOUT: 'FRAME_TIMEOUT',
});

const ALLOWED_FLAG_MASK = BLE_FRAME_FLAG_START | BLE_FRAME_FLAG_END;
const textEncoder = new TextEncoder();
const textDecoderFatal = new TextDecoder('utf-8', { fatal: true });

export class BleProtocolError extends Error {
  constructor(message, code) {
    super(message);
    this.name = 'BleProtocolError';
    this.code = code;
  }
}

export class BleCommandError extends Error {
  constructor(message, code, commandId = null) {
    super(message);
    this.name = 'BleCommandError';
    this.code = code;
    this.commandId = commandId;
  }
}

function toUint8Array(input) {
  if (input instanceof Uint8Array) {
    return input;
  }
  if (ArrayBuffer.isView(input)) {
    return new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
  }
  if (input instanceof ArrayBuffer) {
    return new Uint8Array(input);
  }
  return null;
}

export function validateTestLabel(label) {
  if (typeof label !== 'string') {
    return { valid: false, error: "Parameter 'label' must be a string" };
  }
  if (label.length === 0) {
    return { valid: false, error: "Parameter 'label' must not be empty" };
  }
  const utf8Bytes = textEncoder.encode(label);
  if (utf8Bytes.length > MAX_TEST_LABEL_BYTES) {
    return { valid: false, error: "Parameter 'label' exceeds 64-byte maximum" };
  }
  for (let i = 0; i < utf8Bytes.length; i += 1) {
    const b = utf8Bytes[i];
    if (b === 0x0a || b === 0x0d || b === 0x00) {
      return { valid: false, error: "Parameter 'label' must be single-line without control breaks" };
    }
    if (b < 0x20 || b > 0x7e) {
      return { valid: false, error: "Parameter 'label' must contain printable ASCII (0x20..0x7E) only" };
    }
  }
  return { valid: true };
}

export function encodeFrames(
  msgId,
  payloadStr,
  chunkMaxBytes = BLE_BASELINE_CHUNK_BYTES,
  maxWireBytes = MAX_WIRE_MESSAGE_BYTES_M1,
) {
  if (!Number.isInteger(msgId) || msgId < 0 || msgId > 0xff) {
    throw new BleProtocolError(`Invalid msgId: ${msgId}`, FRAME_ERROR_CODES.MALFORMED);
  }
  if (!Number.isInteger(chunkMaxBytes) || chunkMaxBytes <= BLE_FRAME_HEADER_BYTES) {
    throw new BleProtocolError(
      `chunkMaxBytes (${chunkMaxBytes}) must exceed ${BLE_FRAME_HEADER_BYTES}`,
      FRAME_ERROR_CODES.MALFORMED,
    );
  }
  if (!Number.isInteger(maxWireBytes) || maxWireBytes < 0) {
    throw new BleProtocolError(`Invalid maxWireBytes: ${maxWireBytes}`, FRAME_ERROR_CODES.MALFORMED);
  }

  let payloadBytes;
  if (typeof payloadStr === 'string') {
    payloadBytes = textEncoder.encode(payloadStr);
  } else {
    const view = toUint8Array(payloadStr);
    if (!view) {
      throw new BleProtocolError('Payload must be a UTF-8 string or byte buffer', FRAME_ERROR_CODES.MALFORMED);
    }
    payloadBytes = view;
  }

  if (payloadBytes.length > maxWireBytes) {
    throw new BleProtocolError(
      `Payload (${payloadBytes.length} B) exceeds wire limit (${maxWireBytes} B)`,
      FRAME_ERROR_CODES.TOO_LARGE,
    );
  }

  const maxPayloadPerChunk = chunkMaxBytes - BLE_FRAME_HEADER_BYTES;
  const totalBytes = payloadBytes.length;
  const chunkCount = totalBytes === 0 ? 1 : Math.ceil(totalBytes / maxPayloadPerChunk);

  if (chunkCount > 0x10000) {
    throw new BleProtocolError('Payload requires more than 65536 chunks', FRAME_ERROR_CODES.TOO_LARGE);
  }

  const frames = [];
  let offset = 0;
  for (let i = 0; i < chunkCount; i += 1) {
    const remaining = totalBytes - offset;
    const sliceLen = Math.min(remaining, maxPayloadPerChunk);

    let flags = 0;
    if (i === 0) {
      flags |= BLE_FRAME_FLAG_START;
    }
    if (i + 1 === chunkCount) {
      flags |= BLE_FRAME_FLAG_END;
    }

    const frame = new Uint8Array(BLE_FRAME_HEADER_BYTES + sliceLen);
    frame[0] = msgId & 0xff;
    frame[1] = flags;
    frame[2] = i & 0xff;
    frame[3] = (i >> 8) & 0xff;
    if (sliceLen > 0) {
      frame.set(payloadBytes.subarray(offset, offset + sliceLen), BLE_FRAME_HEADER_BYTES);
    }
    frames.push(frame);
    offset += sliceLen;
  }

  return frames;
}

export class FrameDecoder {
  #maxWireBytes;
  #timeoutMs;
  #active = false;
  #currentMsgId = 0;
  #expectedSeq = 0;
  #lastChunkMs = 0;
  #chunks = [];
  #totalBytes = 0;

  constructor(
    maxWireBytes = MAX_WIRE_MESSAGE_BYTES_M1,
    timeoutMs = BLE_REASSEMBLY_TIMEOUT_MS,
  ) {
    this.#maxWireBytes = maxWireBytes;
    this.#timeoutMs = timeoutMs;
  }

  reset() {
    this.#active = false;
    this.#currentMsgId = 0;
    this.#expectedSeq = 0;
    this.#lastChunkMs = 0;
    this.#chunks = [];
    this.#totalBytes = 0;
  }

  isActive() {
    return this.#active;
  }

  get maxWireBytes() {
    return this.#maxWireBytes;
  }

  setMaxWireBytes(maxWireBytes) {
    this.#maxWireBytes = maxWireBytes;
  }

  feed(data, nowMs = Date.now()) {
    const bytes = toUint8Array(data);
    if (!bytes || bytes.length < BLE_FRAME_HEADER_BYTES) {
      this.reset();
      return { status: 'error', error: FRAME_ERROR_CODES.MALFORMED };
    }

    const msgId = bytes[0];
    const flags = bytes[1];
    const seq = bytes[2] | (bytes[3] << 8);

    if ((flags & ~ALLOWED_FLAG_MASK) !== 0) {
      this.reset();
      return { status: 'error', error: FRAME_ERROR_CODES.MALFORMED };
    }

    const isStart = (flags & BLE_FRAME_FLAG_START) !== 0;
    const isEnd = (flags & BLE_FRAME_FLAG_END) !== 0;
    const payload = bytes.subarray(BLE_FRAME_HEADER_BYTES);
    const payloadLen = payload.length;

    if (
      this.#active &&
      this.#timeoutMs > 0 &&
      (nowMs - this.#lastChunkMs) >= this.#timeoutMs
    ) {
      if (!isStart) {
        this.reset();
        return { status: 'error', error: FRAME_ERROR_CODES.TIMEOUT };
      }
      this.reset();
    }

    if (!this.#active) {
      if (!isStart) {
        this.reset();
        return { status: 'error', error: FRAME_ERROR_CODES.MALFORMED };
      }
      if (seq !== 0) {
        this.reset();
        return { status: 'error', error: FRAME_ERROR_CODES.SEQ_ERROR };
      }
      if (payloadLen > this.#maxWireBytes) {
        this.reset();
        return { status: 'error', error: FRAME_ERROR_CODES.TOO_LARGE };
      }

      this.#active = true;
      this.#currentMsgId = msgId;
      this.#expectedSeq = 1;
      this.#lastChunkMs = nowMs;
      this.#chunks = payloadLen > 0 ? [new Uint8Array(payload)] : [];
      this.#totalBytes = payloadLen;
    } else {
      if (isStart) {
        this.reset();
        return { status: 'error', error: FRAME_ERROR_CODES.MALFORMED };
      }
      if (msgId !== this.#currentMsgId || seq !== this.#expectedSeq) {
        this.reset();
        return { status: 'error', error: FRAME_ERROR_CODES.SEQ_ERROR };
      }
      if (payloadLen > this.#maxWireBytes || this.#totalBytes > this.#maxWireBytes - payloadLen) {
        this.reset();
        return { status: 'error', error: FRAME_ERROR_CODES.TOO_LARGE };
      }
      if (!isEnd && this.#expectedSeq === 0xffff) {
        this.reset();
        return { status: 'error', error: FRAME_ERROR_CODES.SEQ_ERROR };
      }

      if (payloadLen > 0) {
        this.#chunks.push(new Uint8Array(payload));
      }
      this.#totalBytes += payloadLen;
      this.#expectedSeq = (this.#expectedSeq + 1) & 0xffff;
      this.#lastChunkMs = nowMs;
    }

    if (isEnd) {
      const assembled = new Uint8Array(this.#totalBytes);
      let offset = 0;
      for (const chunk of this.#chunks) {
        assembled.set(chunk, offset);
        offset += chunk.length;
      }
      this.reset();

      let decodedStr;
      try {
        decodedStr = textDecoderFatal.decode(assembled);
      } catch {
        return { status: 'error', error: FRAME_ERROR_CODES.MALFORMED };
      }
      return { status: 'complete', payload: decodedStr };
    }

    return { status: 'incomplete' };
  }

  checkTimeout(nowMs = Date.now()) {
    if (!this.#active) {
      return { timedOut: false, error: null };
    }
    if (this.#timeoutMs > 0 && (nowMs - this.#lastChunkMs) >= this.#timeoutMs) {
      this.reset();
      return { timedOut: true, error: FRAME_ERROR_CODES.TIMEOUT };
    }
    return { timedOut: false, error: null };
  }

  remainingTimeoutMs(nowMs = Date.now()) {
    if (!this.#active || this.#timeoutMs <= 0) {
      return 0;
    }
    return Math.max(0, this.#timeoutMs - (nowMs - this.#lastChunkMs));
  }
}

export class ScriptKnifeBleClient {
  #bluetooth;
  #chunkMaxBytes;
  #maxWireBytes;
  #reassemblyTimeoutMs;
  #commandTimeoutMs;
  #nowFn;
  #onEvent;
  #onFrameError;
  #onDisconnect;
  #onConnect;

  #decoder;
  #device = null;
  #txChar = null;
  #rxChar = null;
  #connected = false;
  #connecting = false;
  #sessionGeneration = 0;
  #nextCmdId = 1;
  #nextMsgId = 1;
  #writeQueue = Promise.resolve();
  #pendingResponses = new Map();
  #rxTimeoutTimer = null;

  #boundOnDisconnected = () => {
    this.#cleanupConnection({
      code: 'BLE_DISCONNECTED',
      message: 'Bluetooth LE connection closed',
      userInitiated: false,
    });
  };

  #boundOnRxChanged = (event) => {
    this.#handleRxNotification(event);
  };

  constructor({
    bluetooth = globalThis.navigator?.bluetooth,
    chunkMaxBytes = BLE_BASELINE_CHUNK_BYTES,
    maxWireBytes = MAX_WIRE_MESSAGE_BYTES_M1,
    reassemblyTimeoutMs = BLE_REASSEMBLY_TIMEOUT_MS,
    commandTimeoutMs = 15000,
    nowFn = () => Date.now(),
    onEvent = null,
    onFrameError = null,
    onDisconnect = null,
    onConnect = null,
  } = {}) {
    this.#bluetooth = bluetooth;
    this.#chunkMaxBytes = chunkMaxBytes;
    this.#maxWireBytes = maxWireBytes;
    this.#reassemblyTimeoutMs = reassemblyTimeoutMs;
    this.#commandTimeoutMs = commandTimeoutMs;
    this.#nowFn = nowFn;
    this.#onEvent = onEvent;
    this.#onFrameError = onFrameError;
    this.#onDisconnect = onDisconnect;
    this.#onConnect = onConnect;
    this.#decoder = new FrameDecoder(maxWireBytes, reassemblyTimeoutMs);
  }

  static isWebBluetoothSupported(nav = globalThis.navigator, win = globalThis.window) {
    if (!nav || !nav.bluetooth || typeof nav.bluetooth.requestDevice !== 'function') {
      return false;
    }
    if (win && win.isSecureContext === false) {
      return false;
    }
    return true;
  }

  isConnected() {
    return this.#connected && Boolean(this.#device?.gatt?.connected);
  }

  getDeviceName() {
    return this.#device?.name || '';
  }

  async connect() {
    if (this.#connecting) {
      throw new BleProtocolError('Connection attempt already in progress', 'CONNECT_IN_PROGRESS');
    }
    if (!this.#bluetooth || typeof this.#bluetooth.requestDevice !== 'function') {
      throw new BleProtocolError(
        'Web Bluetooth is not available on this browser or origin',
        'WEB_BLUETOOTH_UNSUPPORTED',
      );
    }

    if (this.#connected || this.#device) {
      await this.disconnect();
    }

    this.#connecting = true;
    let device = null;
    let rxChar = null;

    try {
      device = await this.#bluetooth.requestDevice({
        filters: [{ services: [BLE_UUIDS.SERVICE] }],
        optionalServices: [BLE_UUIDS.SERVICE],
      });

      device.addEventListener('gattserverdisconnected', this.#boundOnDisconnected);
      const server = await device.gatt.connect();
      const service = await server.getPrimaryService(BLE_UUIDS.SERVICE);
      const txChar = await service.getCharacteristic(BLE_UUIDS.CTRL_TX);
      rxChar = await service.getCharacteristic(BLE_UUIDS.CTRL_RX);

      rxChar.addEventListener('characteristicvaluechanged', this.#boundOnRxChanged);
      await rxChar.startNotifications();

      this.#sessionGeneration += 1;
      this.#device = device;
      this.#txChar = txChar;
      this.#rxChar = rxChar;
      this.#connected = true;
      this.#decoder.reset();
      this.#writeQueue = Promise.resolve();

      const info = {
        name: device.name || 'ScriptKnife',
        id: device.id || '',
      };
      this.#onConnect?.(info);
      return info;
    } catch (err) {
      if (rxChar) {
        rxChar.removeEventListener?.('characteristicvaluechanged', this.#boundOnRxChanged);
      }
      if (device) {
        device.removeEventListener?.('gattserverdisconnected', this.#boundOnDisconnected);
        try {
          if (device.gatt?.connected) {
            device.gatt.disconnect();
          }
        } catch {
          // Ignore teardown error while surfacing original connect failure.
        }
      }
      this.#decoder.reset();
      this.#device = null;
      this.#txChar = null;
      this.#rxChar = null;
      this.#connected = false;
      throw err;
    } finally {
      this.#connecting = false;
    }
  }

  async disconnect() {
    const dev = this.#device;
    const wasConnected = this.#connected || Boolean(dev?.gatt?.connected);
    this.#cleanupConnection({
      code: 'BLE_DISCONNECTED',
      message: 'Disconnected by user',
      userInitiated: true,
    });
    if (dev?.gatt?.connected) {
      dev.gatt.disconnect();
    }
    return wasConnected;
  }

  #clearRxTimeoutTimer() {
    if (this.#rxTimeoutTimer !== null) {
      clearTimeout(this.#rxTimeoutTimer);
      this.#rxTimeoutTimer = null;
    }
  }

  #armRxTimeoutTimer(delayMs = this.#reassemblyTimeoutMs) {
    this.#clearRxTimeoutTimer();
    if (!this.#decoder.isActive() || this.#reassemblyTimeoutMs <= 0) {
      return;
    }
    const timer = setTimeout(() => {
      this.#rxTimeoutTimer = null;
      if (!this.#decoder.isActive()) {
        return;
      }
      const now = this.#nowFn();
      const res = this.#decoder.checkTimeout(now);
      if (res.timedOut) {
        this.#onFrameError?.({
          event: 'frame_error',
          code: res.error,
          local: true,
        });
      } else {
        this.#armRxTimeoutTimer(Math.max(1, this.#decoder.remainingTimeoutMs(now)));
      }
    }, Math.max(1, delayMs));
    timer.unref?.();
    this.#rxTimeoutTimer = timer;
  }

  #cleanupConnection({ code, message, userInitiated }) {
    const wasActive = this.#connected || this.#pendingResponses.size > 0 || this.#device !== null;
    this.#sessionGeneration += 1;
    this.#connected = false;
    this.#clearRxTimeoutTimer();
    this.#decoder.reset();

    if (this.#rxChar) {
      this.#rxChar.removeEventListener?.('characteristicvaluechanged', this.#boundOnRxChanged);
    }
    if (this.#device) {
      this.#device.removeEventListener?.('gattserverdisconnected', this.#boundOnDisconnected);
    }

    this.#rxChar = null;
    this.#txChar = null;
    this.#device = null;
    this.#writeQueue = Promise.resolve();

    // Reject all in-flight and queued commands and clear them so reconnect NEVER replays.
    for (const entry of this.#pendingResponses.values()) {
      entry.cancelled = true;
      if (entry.timer !== null) {
        clearTimeout(entry.timer);
      }
      entry.reject(new BleCommandError(message, code, entry.id));
    }
    this.#pendingResponses.clear();

    if (wasActive) {
      this.#onDisconnect?.({ code, message, userInitiated });
    }
  }

  #handleRxNotification(event) {
    const value = event?.target?.value;
    if (!value) {
      return;
    }

    this.#clearRxTimeoutTimer();
    const res = this.#decoder.feed(value, this.#nowFn());
    if (res.status === 'incomplete') {
      this.#armRxTimeoutTimer();
      return;
    }
    if (res.status === 'error') {
      this.#onFrameError?.({
        event: 'frame_error',
        code: res.error,
        local: true,
      });
      return;
    }

    let parsed;
    try {
      parsed = JSON.parse(res.payload);
    } catch {
      this.#onFrameError?.({
        event: 'frame_error',
        code: FRAME_ERROR_CODES.MALFORMED,
        local: true,
      });
      return;
    }

    if (!parsed || typeof parsed !== 'object') {
      return;
    }

    if (parsed.event === 'action_progress') {
      this.#onEvent?.(parsed);
      return;
    }
    if (parsed.event === 'frame_error') {
      this.#onFrameError?.(parsed);
      return;
    }

    if (typeof parsed.id === 'number') {
      const entry = this.#pendingResponses.get(parsed.id);
      if (!entry) {
        return;
      }
      this.#pendingResponses.delete(parsed.id);
      if (entry.timer !== null) {
        clearTimeout(entry.timer);
      }
      if (parsed.ok === true) {
        entry.resolve(parsed.data);
      } else {
        const errObj = parsed.error || {};
        entry.reject(
          new BleCommandError(
            errObj.message || 'Device command failed',
            errObj.code || 'DEVICE_ERROR',
            parsed.id,
          ),
        );
      }
    }
  }

  async sendCommand(cmd, params = {}) {
    if (!this.isConnected() || !this.#txChar) {
      throw new BleCommandError('Not connected to ScriptKnife dongle', 'BLE_DISCONNECTED');
    }

    const id = this.#nextCmdId;
    this.#nextCmdId += 1;

    const msgId = this.#nextMsgId;
    this.#nextMsgId = (this.#nextMsgId % 255) + 1;

    const payloadJson = JSON.stringify({ id, cmd, params });
    const frames = encodeFrames(msgId, payloadJson, this.#chunkMaxBytes, this.#maxWireBytes);
    const sessionGen = this.#sessionGeneration;

    return new Promise((resolve, reject) => {
      const entry = {
        id,
        resolve,
        reject,
        cancelled: false,
        timer: null,
      };

      if (this.#commandTimeoutMs > 0) {
        const timer = setTimeout(() => {
          const pending = this.#pendingResponses.get(id);
          if (!pending) {
            return;
          }
          pending.cancelled = true;
          this.#pendingResponses.delete(id);
          pending.reject(
            new BleCommandError(`Command '${cmd}' timed out waiting for BLE response`, 'COMMAND_TIMEOUT', id),
          );
        }, this.#commandTimeoutMs);
        timer.unref?.();
        entry.timer = timer;
      }

      this.#pendingResponses.set(id, entry);

      const writeTask = async () => {
        if (entry.cancelled || sessionGen !== this.#sessionGeneration || !this.isConnected() || !this.#txChar) {
          return;
        }
        const txChar = this.#txChar;
        if (typeof txChar.writeValueWithResponse !== 'function') {
          throw new BleProtocolError(
            'Browser GATT characteristic lacks writeValueWithResponse',
            'WEB_BLUETOOTH_UNSUPPORTED',
          );
        }
        for (const frame of frames) {
          if (entry.cancelled || sessionGen !== this.#sessionGeneration || !this.isConnected()) {
            return;
          }
          await txChar.writeValueWithResponse(frame);
        }
      };

      this.#writeQueue = this.#writeQueue.then(writeTask, writeTask).catch((err) => {
        const pending = this.#pendingResponses.get(id);
        if (pending && !pending.cancelled) {
          pending.cancelled = true;
          this.#pendingResponses.delete(id);
          if (pending.timer !== null) {
            clearTimeout(pending.timer);
          }
          pending.reject(err);
        }
      });
    });
  }

  getStatus() {
    return this.sendCommand('get_status', {});
  }

  listScripts() {
    return this.sendCommand('list_scripts', {});
  }

  getConfig() {
    return this.sendCommand('get_config', {});
  }

  abortRun(runId = '') {
    return this.sendCommand('abort_run', { runId: typeof runId === 'string' ? runId : '' });
  }

  async submitAction(actionId, params = {}, _options = {}) {
    if (actionId !== 'type_test_label') {
      throw new BleCommandError(
        `Unsupported action in Milestone 1: ${actionId}`,
        'UNSUPPORTED_ACTION',
      );
    }
    const label = params?.label ?? '';
    const validation = validateTestLabel(label);
    if (!validation.valid) {
      throw new BleCommandError(validation.error, 'INVALID_PARAMS');
    }

    return this.sendCommand('submit_action', {
      actionId: 'type_test_label',
      params: { label },
      appendEnter: false,
      allowMultiline: false,
    });
  }
}
