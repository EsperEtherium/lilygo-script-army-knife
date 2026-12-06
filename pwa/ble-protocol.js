// Pure ES Module for Milestone 2 Web Bluetooth framing (20B baseline + opt-in negotiated MTU),
// strict Base64/path helpers, raw-byte UTF-8 reassembly, and disconnect-safe command transport.
// Zero external dependencies; works completely offline in browsers and Node.js.

export const BLE_UUIDS = Object.freeze({
  SERVICE: '4f9a0001-7c3b-4e82-9a1d-5b6c7d8e9f00',
  CTRL_TX: '4f9a0002-7c3b-4e82-9a1d-5b6c7d8e9f00',
  CTRL_RX: '4f9a0003-7c3b-4e82-9a1d-5b6c7d8e9f00',
});

export const BLE_FRAME_HEADER_BYTES = 4;
export const BLE_BASELINE_CHUNK_BYTES = 20;
export const BLE_MAX_NEGOTIATED_CHUNK_BYTES = 180;
export const BLE_FRAME_FLAG_START = 0x01;
export const BLE_FRAME_FLAG_END = 0x02;

export const MAX_WIRE_MESSAGE_BYTES_M1 = 4096;
export const MAX_WIRE_MESSAGE_BYTES_M2 = 24576;
export const MAX_EDITABLE_FILE_BYTES = 12288;
export const BLE_REASSEMBLY_TIMEOUT_MS = 5000;
export const MAX_QUICK_TYPE_BYTES = 4096;
export const MAX_TEST_LABEL_BYTES = 64;

export const FILE_COMMAND_TIMEOUT_MS = 30000;

export const FRAME_ERROR_CODES = Object.freeze({
  MALFORMED: 'FRAME_MALFORMED',
  SEQ_ERROR: 'FRAME_SEQ_ERROR',
  TOO_LARGE: 'FRAME_TOO_LARGE',
  TIMEOUT: 'FRAME_TIMEOUT',
});

const ALLOWED_FLAG_MASK = BLE_FRAME_FLAG_START | BLE_FRAME_FLAG_END;
const MAX_SCRIPT_FILENAME_BYTES = 192;
const MAX_SCRIPT_PATH_SEGMENTS = 5;
const SCRIPTS_PREFIX = '/scripts/';
const EDITABLE_EXTENSIONS = new Set(['.ps1', '.bat', '.cmd', '.sh', '.txt', '.ducky', '.json']);
const PROTECTED_PATHS = new Set(['/config.json', '/.scriptknife-media.json']);
const BASE64_ALPHABET = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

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

function decodeBase64Char(code) {
  if (code >= 0x41 && code <= 0x5a) {
    return code - 0x41; // 'A'-'Z'
  }
  if (code >= 0x61 && code <= 0x7a) {
    return 26 + (code - 0x61); // 'a'-'z'
  }
  if (code >= 0x30 && code <= 0x39) {
    return 52 + (code - 0x30); // '0'-'9'
  }
  if (code === 0x2b) {
    return 62; // '+'
  }
  if (code === 0x2f) {
    return 63; // '/'
  }
  return -1;
}

export function bytesToBase64(bytes) {
  const raw = toUint8Array(bytes);
  if (!raw) {
    throw new BleProtocolError('Input must be a Uint8Array or ArrayBuffer', 'INVALID_PARAMS');
  }
  const len = raw.length;
  if (len === 0) {
    return '';
  }

  const out = [];
  let i = 0;
  while (i + 3 <= len) {
    const triple = (raw[i] << 16) | (raw[i + 1] << 8) | raw[i + 2];
    out.push(
      BASE64_ALPHABET[(triple >> 18) & 0x3f],
      BASE64_ALPHABET[(triple >> 12) & 0x3f],
      BASE64_ALPHABET[(triple >> 6) & 0x3f],
      BASE64_ALPHABET[triple & 0x3f],
    );
    i += 3;
  }

  const rem = len - i;
  if (rem === 1) {
    const b0 = raw[i];
    out.push(
      BASE64_ALPHABET[(b0 >> 2) & 0x3f],
      BASE64_ALPHABET[(b0 << 4) & 0x3f],
      '=',
      '=',
    );
  } else if (rem === 2) {
    const pair = (raw[i] << 8) | raw[i + 1];
    out.push(
      BASE64_ALPHABET[(pair >> 10) & 0x3f],
      BASE64_ALPHABET[(pair >> 4) & 0x3f],
      BASE64_ALPHABET[(pair << 2) & 0x3f],
      '=',
    );
  }

  return out.join('');
}

export function base64ToBytes(b64) {
  if (typeof b64 !== 'string') {
    throw new BleProtocolError('Base64 input must be a string', 'INVALID_BASE64');
  }
  const len = b64.length;
  if (len === 0) {
    return new Uint8Array(0);
  }
  if (len % 4 !== 0) {
    throw new BleProtocolError('Base64 input length must be a multiple of 4', 'INVALID_BASE64');
  }

  let padding = 0;
  if (b64.charCodeAt(len - 1) === 0x3d) {
    padding += 1;
    if (b64.charCodeAt(len - 2) === 0x3d) {
      padding += 1;
    }
  }

  const decodedLen = (len / 4) * 3 - padding;
  const out = new Uint8Array(decodedLen);
  let outPos = 0;

  for (let i = 0; i < len; i += 4) {
    const isLastQuantum = i + 4 === len;
    const c0 = b64.charCodeAt(i);
    const c1 = b64.charCodeAt(i + 1);
    const c2 = b64.charCodeAt(i + 2);
    const c3 = b64.charCodeAt(i + 3);

    const v0 = decodeBase64Char(c0);
    const v1 = decodeBase64Char(c1);
    if (v0 < 0 || v1 < 0) {
      throw new BleProtocolError('Malformed Base64 character', 'INVALID_BASE64');
    }

    if (c2 === 0x3d) {
      if (!isLastQuantum || c3 !== 0x3d) {
        throw new BleProtocolError('Invalid Base64 padding', 'INVALID_BASE64');
      }
      if ((v1 & 0x0f) !== 0) {
        throw new BleProtocolError('Non-canonical Base64 padding bits', 'INVALID_BASE64');
      }
      out[outPos] = (v0 << 2) | (v1 >> 4);
      outPos += 1;
      continue;
    }

    const v2 = decodeBase64Char(c2);
    if (v2 < 0) {
      throw new BleProtocolError('Malformed Base64 character', 'INVALID_BASE64');
    }

    if (c3 === 0x3d) {
      if (!isLastQuantum) {
        throw new BleProtocolError('Invalid Base64 padding', 'INVALID_BASE64');
      }
      if ((v2 & 0x03) !== 0) {
        throw new BleProtocolError('Non-canonical Base64 padding bits', 'INVALID_BASE64');
      }
      out[outPos] = (v0 << 2) | (v1 >> 4);
      out[outPos + 1] = ((v1 & 0x0f) << 4) | (v2 >> 2);
      outPos += 2;
      continue;
    }

    const v3 = decodeBase64Char(c3);
    if (v3 < 0) {
      throw new BleProtocolError('Malformed Base64 character', 'INVALID_BASE64');
    }

    out[outPos] = (v0 << 2) | (v1 >> 4);
    out[outPos + 1] = ((v1 & 0x0f) << 4) | (v2 >> 2);
    out[outPos + 2] = ((v2 & 0x03) << 6) | v3;
    outPos += 3;
  }

  return out;
}

export function utf8ToBase64(str) {
  if (typeof str !== 'string') {
    throw new BleProtocolError('UTF-8 input must be a string', 'INVALID_PARAMS');
  }
  return bytesToBase64(textEncoder.encode(str));
}

export function base64ToUtf8(b64) {
  const bytes = base64ToBytes(b64);
  try {
    return textDecoderFatal.decode(bytes);
  } catch {
    throw new BleProtocolError('Decoded Base64 is not valid UTF-8', 'INVALID_UTF8');
  }
}

function isSafePathSegment(seg) {
  if (typeof seg !== 'string' || seg.length === 0 || seg.length > 64) {
    return false;
  }
  const first = seg[0];
  const last = seg[seg.length - 1];
  if (first === '.' || first === '-' || last === '.') {
    return false;
  }
  if (seg.includes('..')) {
    return false;
  }
  for (let i = 0; i < seg.length; i += 1) {
    const c = seg.charCodeAt(i);
    const isUpper = c >= 0x41 && c <= 0x5a;
    const isLower = c >= 0x61 && c <= 0x7a;
    const isDigit = c >= 0x30 && c <= 0x39;
    const isAllowedPunct = c === 0x2e || c === 0x5f || c === 0x2d; // . _ -
    if (!isUpper && !isLower && !isDigit && !isAllowedPunct) {
      return false;
    }
  }
  return true;
}

export function isSafeScriptFilename(name) {
  if (typeof name !== 'string' || name.length === 0 || name.length > MAX_SCRIPT_FILENAME_BYTES) {
    return false;
  }
  if (name.startsWith('/') || name.endsWith('/') || name.includes('\\') || name.includes('..')) {
    return false;
  }
  const segments = name.split('/');
  if (segments.length === 0 || segments.length > MAX_SCRIPT_PATH_SEGMENTS) {
    return false;
  }
  for (const seg of segments) {
    if (!isSafePathSegment(seg)) {
      return false;
    }
  }
  return true;
}

export function isSafeEditablePath(path) {
  if (typeof path !== 'string') {
    return false;
  }
  if (path === '/config.json') {
    return true;
  }
  if (path.length <= SCRIPTS_PREFIX.length || !path.startsWith(SCRIPTS_PREFIX)) {
    return false;
  }
  const name = path.slice(SCRIPTS_PREFIX.length);
  if (!isSafeScriptFilename(name)) {
    return false;
  }
  const slash = name.lastIndexOf('/');
  const baseStart = slash >= 0 ? slash + 1 : 0;
  const dot = name.lastIndexOf('.');
  if (dot <= baseStart || dot + 1 >= name.length) {
    return false;
  }
  const ext = name.slice(dot).toLowerCase();
  return EDITABLE_EXTENSIONS.has(ext);
}

export function isDeletablePath(path) {
  if (!isSafeEditablePath(path)) {
    return false;
  }
  return path.length > SCRIPTS_PREFIX.length && path.startsWith(SCRIPTS_PREFIX);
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

export function validateQuickTypeText(text, allowMultiline = false) {
  if (typeof text !== 'string') {
    return { valid: false, error: "Parameter 'text' must be a string" };
  }
  if (text.length === 0) {
    return { valid: false, error: "Parameter 'text' must not be empty" };
  }
  const utf8Bytes = textEncoder.encode(text);
  if (utf8Bytes.length > MAX_QUICK_TYPE_BYTES) {
    return {
      valid: false,
      error: `Parameter 'text' exceeds ${MAX_QUICK_TYPE_BYTES}-byte maximum`,
    };
  }

  if (!allowMultiline) {
    for (let i = 0; i < utf8Bytes.length; i += 1) {
      const b = utf8Bytes[i];
      if (b === 0x00) {
        return { valid: false, error: "Parameter 'text' must not contain NUL bytes" };
      }
      if (b === 0x0a || b === 0x0d) {
        return {
          valid: false,
          error: 'Multiline text requires explicit allowMultiline=true',
        };
      }
      if (b < 0x20 || b > 0x7e) {
        return {
          valid: false,
          error: "Parameter 'text' must contain printable ASCII (0x20..0x7E) only",
        };
      }
    }
    return { valid: true, normalized: text };
  }

  let normalized = '';
  for (let i = 0; i < utf8Bytes.length; i += 1) {
    const b = utf8Bytes[i];
    if (b === 0x00) {
      return { valid: false, error: "Parameter 'text' must not contain NUL bytes" };
    }
    if (b === 0x0d) {
      if (i + 1 < utf8Bytes.length && utf8Bytes[i + 1] === 0x0a) {
        i += 1;
      }
      normalized += '\n';
      continue;
    }
    if (b === 0x0a) {
      normalized += '\n';
      continue;
    }
    if (b < 0x20 || b > 0x7e) {
      return {
        valid: false,
        error: "Parameter 'text' must contain printable ASCII (0x20..0x7E) and line breaks only",
      };
    }
    normalized += String.fromCharCode(b);
  }

  let end = normalized.length;
  while (end > 0 && normalized.charCodeAt(end - 1) === 0x0a) {
    end -= 1;
  }
  normalized = normalized.slice(0, end);

  if (normalized.length === 0) {
    return {
      valid: false,
      error: "Parameter 'text' must not be empty after stripping trailing line breaks",
    };
  }

  return { valid: true, normalized };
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
    maxWireBytes = MAX_WIRE_MESSAGE_BYTES_M2,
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

  getChunkMaxBytes() {
    return this.#chunkMaxBytes;
  }

  getMaxWireBytes() {
    return this.#maxWireBytes;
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
      this.#chunkMaxBytes = BLE_BASELINE_CHUNK_BYTES;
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
      this.#chunkMaxBytes = BLE_BASELINE_CHUNK_BYTES;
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
    this.#chunkMaxBytes = BLE_BASELINE_CHUNK_BYTES;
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

    if (parsed.event === 'frame_error') {
      this.#onFrameError?.(parsed);
      return;
    }
    if (typeof parsed.event === 'string' && parsed.event.length > 0) {
      this.#onEvent?.(parsed);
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

  async sendCommand(cmd, params = {}, options = {}) {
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
    const effectiveTimeoutMs =
      typeof options.timeoutMs === 'number'
        ? options.timeoutMs
        : this.#commandTimeoutMs;

    return new Promise((resolve, reject) => {
      const entry = {
        id,
        resolve,
        reject,
        cancelled: false,
        timer: null,
      };

      if (effectiveTimeoutMs > 0) {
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
        }, effectiveTimeoutMs);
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

  #fileTransferTimeoutMs() {
    if (this.#commandTimeoutMs === 0) {
      return 0;
    }
    return Math.max(this.#commandTimeoutMs, FILE_COMMAND_TIMEOUT_MS);
  }

  getStatus() {
    return this.sendCommand('get_status', {});
  }

  async listScripts(pageLimit = 30) {
    const allScripts = [];
    let offset = 0;
    let total = 0;
    for (let guard = 0; guard < 32; guard += 1) {
      const res = await this.sendCommand('list_scripts', { offset, limit: pageLimit });
      const page = Array.isArray(res?.scripts) ? res.scripts : [];
      allScripts.push(...page);
      total = typeof res?.total === 'number' ? res.total : allScripts.length;
      if (!res?.hasMore || page.length === 0) {
        break;
      }
      offset += page.length;
    }
    return { scripts: allScripts, total };
  }

  getConfig() {
    return this.sendCommand('get_config', {});
  }

  abortRun(runId = '') {
    return this.sendCommand('abort_run', { runId: typeof runId === 'string' ? runId : '' });
  }

  async setMode(mode) {
    if (mode !== 'RUN' && mode !== 'BLE_EDIT' && mode !== 'USB_WRITE') {
      throw new BleProtocolError(
        `Invalid mode: ${String(mode)} (expected 'RUN', 'BLE_EDIT', or 'USB_WRITE')`,
        'INVALID_PARAMS',
      );
    }
    return this.sendCommand('set_mode', { mode });
  }

  async readFile(path) {
    if (!isSafeEditablePath(path)) {
      throw new BleProtocolError(`Invalid editable file path: ${String(path)}`, 'INVALID_PATH');
    }
    const data = await this.sendCommand(
      'read_file',
      { path },
      { timeoutMs: this.#fileTransferTimeoutMs() },
    );
    if (typeof data?.contentBase64 !== 'string') {
      throw new BleProtocolError(
        'Device read_file response missing contentBase64',
        'INVALID_RESPONSE',
      );
    }
    const contentBase64 = data.contentBase64;
    const bytes = base64ToBytes(contentBase64);
    return {
      path: typeof data?.path === 'string' ? data.path : path,
      sizeBytes: typeof data?.sizeBytes === 'number' ? data.sizeBytes : bytes.length,
      contentBase64,
      bytes,
    };
  }

  async writeFile(path, content) {
    if (!isSafeEditablePath(path)) {
      throw new BleProtocolError(`Invalid editable file path: ${String(path)}`, 'INVALID_PATH');
    }
    let rawBytes;
    if (typeof content === 'string') {
      rawBytes = textEncoder.encode(content);
    } else {
      const view = toUint8Array(content);
      if (!view) {
        throw new BleProtocolError('File content must be a UTF-8 string or Uint8Array', 'INVALID_PARAMS');
      }
      rawBytes = view;
    }
    if (rawBytes.length > MAX_EDITABLE_FILE_BYTES) {
      throw new BleProtocolError(
        `File exceeds ${MAX_EDITABLE_FILE_BYTES}-byte maximum`,
        'FILE_TOO_LARGE',
      );
    }
    const contentBase64 = bytesToBase64(rawBytes);
    return this.sendCommand(
      'write_file',
      { path, contentBase64 },
      { timeoutMs: this.#fileTransferTimeoutMs() },
    );
  }

  async deleteFile(path) {
    if (typeof path === 'string' && PROTECTED_PATHS.has(path)) {
      throw new BleProtocolError(`Protected path cannot be deleted: ${path}`, 'PROTECTED_PATH');
    }
    if (!isDeletablePath(path)) {
      throw new BleProtocolError(`Invalid deletable file path: ${String(path)}`, 'INVALID_PATH');
    }
    return this.sendCommand('delete_file', { path });
  }

  async setConfig(config) {
    if (!config || typeof config !== 'object' || Array.isArray(config)) {
      throw new BleProtocolError("Parameter 'config' must be an object", 'INVALID_PARAMS');
    }
    return this.sendCommand('set_config', { config });
  }

  async setChunkSize(chunkMaxBytes) {
    if (
      !Number.isInteger(chunkMaxBytes) ||
      chunkMaxBytes < BLE_BASELINE_CHUNK_BYTES ||
      chunkMaxBytes > BLE_MAX_NEGOTIATED_CHUNK_BYTES
    ) {
      throw new BleProtocolError(
        `chunkMaxBytes must be an integer in [${BLE_BASELINE_CHUNK_BYTES}, ${BLE_MAX_NEGOTIATED_CHUNK_BYTES}]`,
        'INVALID_PARAMS',
      );
    }
    const data = await this.sendCommand('set_chunk_size', { chunkMaxBytes });
    const applied = Number(data?.chunkMaxBytes);
    if (
      !Number.isInteger(applied) ||
      applied < BLE_BASELINE_CHUNK_BYTES ||
      applied > BLE_MAX_NEGOTIATED_CHUNK_BYTES
    ) {
      throw new BleProtocolError(
        `Device returned invalid chunkMaxBytes: ${data?.chunkMaxBytes}`,
        'INVALID_RESPONSE',
      );
    }
    this.#chunkMaxBytes = applied;
    return data;
  }

  async configureNegotiatedChunkSize(statusData, enableLargerFrames = false) {
    const maxSupported = statusData?.maxSupportedChunkBytes;
    const canUseLarger =
      Boolean(enableLargerFrames) &&
      Boolean(statusData) &&
      Number.isInteger(maxSupported) &&
      maxSupported > BLE_BASELINE_CHUNK_BYTES;

    if (!canUseLarger) {
      if (this.#chunkMaxBytes > BLE_BASELINE_CHUNK_BYTES && this.isConnected()) {
        try {
          await this.setChunkSize(BLE_BASELINE_CHUNK_BYTES);
        } catch {
          // Best-effort reset on firmware; always force local baseline.
        }
      }
      this.#chunkMaxBytes = BLE_BASELINE_CHUNK_BYTES;
      return { chunkMaxBytes: BLE_BASELINE_CHUNK_BYTES, fallback: true };
    }

    const target = Math.min(maxSupported, BLE_MAX_NEGOTIATED_CHUNK_BYTES);
    try {
      const data = await this.setChunkSize(target);
      return {
        chunkMaxBytes: this.#chunkMaxBytes,
        negotiatedMtu: data.negotiatedMtu,
        maxSupportedChunkBytes: data.maxSupportedChunkBytes,
        fallback: false,
      };
    } catch (error) {
      this.#chunkMaxBytes = BLE_BASELINE_CHUNK_BYTES;
      return {
        chunkMaxBytes: BLE_BASELINE_CHUNK_BYTES,
        fallback: true,
        error,
      };
    }
  }

  async submitAction(actionIdOrOptions, params = {}, options = {}) {
    let actionId;
    let actionParams;
    let filename;
    let appendEnter;
    let allowMultiline;
    let autoApproveUac;
    let topLevelText;

    if (
      actionIdOrOptions &&
      typeof actionIdOrOptions === 'object' &&
      !Array.isArray(actionIdOrOptions)
    ) {
      actionId = actionIdOrOptions.actionId;
      actionParams = actionIdOrOptions.params ?? {};
      filename = actionIdOrOptions.filename;
      appendEnter = actionIdOrOptions.appendEnter ?? false;
      allowMultiline = actionIdOrOptions.allowMultiline ?? false;
      autoApproveUac = actionIdOrOptions.autoApproveUac ?? false;
      topLevelText = actionIdOrOptions.text;
    } else {
      actionId = actionIdOrOptions;
      actionParams = params ?? {};
      filename = options?.filename;
      appendEnter = options?.appendEnter ?? false;
      allowMultiline = options?.allowMultiline ?? false;
      autoApproveUac = options?.autoApproveUac ?? false;
      topLevelText = undefined;
    }

    if (typeof appendEnter !== 'boolean') {
      throw new BleCommandError("Field 'appendEnter' must be a boolean", 'INVALID_PARAMS');
    }
    if (typeof allowMultiline !== 'boolean') {
      throw new BleCommandError("Field 'allowMultiline' must be a boolean", 'INVALID_PARAMS');
    }
    if (typeof autoApproveUac !== 'boolean') {
      throw new BleCommandError("Field 'autoApproveUac' must be a boolean", 'INVALID_PARAMS');
    }
    if (!actionParams || typeof actionParams !== 'object' || Array.isArray(actionParams)) {
      throw new BleCommandError("Field 'params' must be a plain object", 'INVALID_PARAMS');
    }

    if (actionId === 'type_test_label') {
      if (appendEnter) {
        throw new BleCommandError('type_test_label does not allow appendEnter', 'INVALID_PARAMS');
      }
      if (allowMultiline) {
        throw new BleCommandError('type_test_label does not allow multiline input', 'INVALID_PARAMS');
      }
      if (autoApproveUac) {
        throw new BleCommandError('type_test_label does not allow autoApproveUac', 'INVALID_PARAMS');
      }
      const label = actionParams.label ?? '';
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

    if (actionId === 'quick_type') {
      if (autoApproveUac) {
        throw new BleCommandError('quick_type never allows autoApproveUac', 'INVALID_PARAMS');
      }
      for (const key of Object.keys(actionParams)) {
        if (key !== 'text') {
          throw new BleCommandError(`Unsupported parameter for quick_type: ${key}`, 'INVALID_PARAMS');
        }
      }
      const text = Object.prototype.hasOwnProperty.call(actionParams, 'text')
        ? actionParams.text
        : (topLevelText ?? '');
      const validation = validateQuickTypeText(text, allowMultiline);
      if (!validation.valid) {
        throw new BleCommandError(validation.error, 'INVALID_PARAMS');
      }

      return this.sendCommand('submit_action', {
        actionId: 'quick_type',
        appendEnter,
        allowMultiline,
        params: { text },
      });
    }

    if (actionId === 'send_key_combo') {
      if (autoApproveUac) {
        throw new BleCommandError('send_key_combo never allows autoApproveUac', 'INVALID_PARAMS');
      }
      const combo = typeof actionParams.combo === 'string' ? actionParams.combo.trim() : '';
      if (combo.length === 0 || combo.length > 64) {
        throw new BleCommandError(
          "Parameter 'combo' must be a non-empty string (1..64 chars)",
          'INVALID_PARAMS',
        );
      }
      return this.sendCommand('submit_action', {
        actionId: 'send_key_combo',
        appendEnter: false,
        allowMultiline: false,
        params: { combo },
      });
    }

    if (actionId === 'run_catalog_script') {
      if (typeof filename !== 'string' || !isSafeScriptFilename(filename)) {
        throw new BleCommandError(
          `Invalid script filename: ${String(filename)}`,
          'INVALID_PARAMS',
        );
      }
      const cleanParams = {};
      for (const [key, val] of Object.entries(actionParams)) {
        if (typeof key !== 'string' || key.length === 0) {
          throw new BleCommandError('Script parameter names must be non-empty strings', 'INVALID_PARAMS');
        }
        if (typeof val !== 'string') {
          throw new BleCommandError(
            `Script parameter '${key}' value must be a string`,
            'INVALID_PARAMS',
          );
        }
        cleanParams[key] = val;
      }

      return this.sendCommand('submit_action', {
        actionId: 'run_catalog_script',
        filename,
        appendEnter,
        allowMultiline,
        params: cleanParams,
      });
    }

    throw new BleCommandError(
      `Action not allowlisted: ${String(actionId)}`,
      'UNSUPPORTED_ACTION',
    );
  }

  submitCatalogScript({
    filename,
    params = {},
    appendEnter = false,
    allowMultiline = false,
  } = {}) {
    return this.submitAction({
      actionId: 'run_catalog_script',
      filename,
      params,
      appendEnter,
      allowMultiline,
    });
  }

  submitQuickType({
    text,
    appendEnter = false,
    allowMultiline = false,
  } = {}) {
    return this.submitAction({
      actionId: 'quick_type',
      params: { text },
      appendEnter,
      allowMultiline,
    });
  }

  submitKeyCombo(combo) {
    return this.submitAction({
      actionId: 'send_key_combo',
      params: { combo },
      appendEnter: false,
      allowMultiline: false,
    });
  }

  setConfirmTap(requireConfirmTap) {
    if (typeof requireConfirmTap !== 'boolean') {
      return Promise.reject(
        new BleProtocolError("Field 'requireConfirmTap' must be a boolean", 'INVALID_PARAMS'),
      );
    }
    return this.sendCommand('set_confirm_tap', { requireConfirmTap });
  }
}
