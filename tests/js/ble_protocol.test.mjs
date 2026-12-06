import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';

import {
  BLE_BASELINE_CHUNK_BYTES,
  BLE_MAX_NEGOTIATED_CHUNK_BYTES,
  BLE_REASSEMBLY_TIMEOUT_MS,
  BLE_UUIDS,
  FrameDecoder,
  MAX_EDITABLE_FILE_BYTES,
  MAX_QUICK_TYPE_BYTES,
  MAX_TEST_LABEL_BYTES,
  MAX_WIRE_MESSAGE_BYTES_M1,
  MAX_WIRE_MESSAGE_BYTES_M2,
  ScriptKnifeBleClient,
  base64ToBytes,
  base64ToUtf8,
  bytesToBase64,
  encodeFrames,
  isDeletablePath,
  isSafeEditablePath,
  isSafeScriptFilename,
  utf8ToBase64,
  validateQuickTypeText,
  validateTestLabel,
} from '../../pwa/ble-protocol.js';

const SAK_CONSTANTS_H = readFileSync(
  new URL('../../firmware/lib/sak_core/include/sak_constants.h', import.meta.url),
  'utf8',
);

const VECTORS = JSON.parse(
  readFileSync(new URL('../vectors/ble_framing_vectors.json', import.meta.url), 'utf8'),
);

function hexToBytes(hex) {
  assert.equal(hex.length % 2, 0, 'Hex string must have even length');
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < hex.length; i += 2) {
    out[i / 2] = Number.parseInt(hex.slice(i, i + 2), 16);
  }
  return out;
}

function bytesToHex(bytes) {
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}

function createOffsetDataView(bytes, paddingBefore = 7, paddingAfter = 5) {
  const backing = new Uint8Array(paddingBefore + bytes.length + paddingAfter);
  backing.fill(0xee);
  backing.set(bytes, paddingBefore);
  return new DataView(backing.buffer, paddingBefore, bytes.length);
}

class MockEventTarget {
  #listeners = new Map();

  addEventListener(type, fn) {
    if (!this.#listeners.has(type)) {
      this.#listeners.set(type, new Set());
    }
    this.#listeners.get(type).add(fn);
  }

  removeEventListener(type, fn) {
    this.#listeners.get(type)?.delete(fn);
  }

  dispatchEvent(event) {
    const handlers = this.#listeners.get(event.type);
    if (!handlers) {
      return;
    }
    for (const fn of [...handlers]) {
      fn(event);
    }
  }
}

class MockBleEnvironment {
  constructor({ deviceName = 'ScriptKnife-1A2B', peripheralHandler, maxWireBytes = MAX_WIRE_MESSAGE_BYTES_M2 } = {}) {
    this.deviceName = deviceName;
    this.peripheralHandler = peripheralHandler;
    this.maxWireBytes = maxWireBytes;
    this.activeChunkMaxBytes = BLE_BASELINE_CHUNK_BYTES;
    this.requestCalls = [];
    this.connectCount = 0;
    this.recordedWrites = [];
    this.sessionWrites = [];
    this.currentDevice = null;
    this.currentRxChar = null;
    this.txInFlight = false;
  }

  createBluetooth() {
    const env = this;
    return {
      async requestDevice(options) {
        env.requestCalls.push(options);
        const device = new MockBleDevice(env);
        env.currentDevice = device;
        return device;
      },
    };
  }

  emitRxNotification(bytes, { withOffset = true } = {}) {
    assert.ok(this.currentRxChar, 'RX characteristic not active');
    const view = withOffset
      ? createOffsetDataView(bytes, 5, 3)
      : new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    this.currentRxChar.value = view;
    this.currentRxChar.dispatchEvent({
      type: 'characteristicvaluechanged',
      target: this.currentRxChar,
    });
  }

  async sendPeripheralJson(obj, { chunkMaxBytes = this.activeChunkMaxBytes, msgId = 1, withOffset = true } = {}) {
    const frames = encodeFrames(msgId, JSON.stringify(obj), chunkMaxBytes, this.maxWireBytes);
    for (const frame of frames) {
      this.emitRxNotification(frame, { withOffset });
      await Promise.resolve();
    }
  }

  triggerPeripheralDisconnect() {
    if (!this.currentDevice) {
      return;
    }
    this.currentDevice.gatt.connected = false;
    this.currentDevice.dispatchEvent({
      type: 'gattserverdisconnected',
      target: this.currentDevice,
    });
  }
}

class MockBleDevice extends MockEventTarget {
  constructor(env) {
    super();
    this.env = env;
    this.name = env.deviceName;
    this.id = 'mock-tdongle-s3-id';
    this.gatt = new MockGattServer(env, this);
  }
}

class MockGattServer {
  constructor(env, device) {
    this.env = env;
    this.device = device;
    this.connected = false;
    this.service = new MockGattService(env);
  }

  async connect() {
    this.connected = true;
    this.env.connectCount += 1;
    this.env.activeChunkMaxBytes = BLE_BASELINE_CHUNK_BYTES;
    this.env.sessionWrites.push([]);
    this.service.resetSession();
    return this;
  }

  disconnect() {
    if (this.connected) {
      this.connected = false;
      this.device.dispatchEvent({
        type: 'gattserverdisconnected',
        target: this.device,
      });
    }
  }

  async getPrimaryService(uuid) {
    assert.equal(uuid, BLE_UUIDS.SERVICE);
    return this.service;
  }
}

class MockGattService {
  constructor(env) {
    this.env = env;
    this.rxDecoder = new FrameDecoder(env.maxWireBytes, BLE_REASSEMBLY_TIMEOUT_MS);
    this.txChar = new MockTxCharacteristic(env, this);
    this.rxChar = new MockRxCharacteristic();
    this.env.currentRxChar = this.rxChar;
  }

  resetSession() {
    this.rxDecoder.reset();
    this.rxChar = new MockRxCharacteristic();
    this.env.currentRxChar = this.rxChar;
  }

  async getCharacteristic(uuid) {
    if (uuid === BLE_UUIDS.CTRL_TX) {
      return this.txChar;
    }
    if (uuid === BLE_UUIDS.CTRL_RX) {
      return this.rxChar;
    }
    throw new Error(`Unexpected characteristic UUID: ${uuid}`);
  }
}

class MockTxCharacteristic {
  constructor(env, service) {
    this.env = env;
    this.service = service;
    this.uuid = BLE_UUIDS.CTRL_TX;
  }

  async writeValueWithResponse(value) {
    assert.equal(this.env.txInFlight, false, 'CTRL_TX chunks must be written sequentially');
    this.env.txInFlight = true;
    try {
      const bytes = value instanceof Uint8Array
        ? new Uint8Array(value)
        : new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
      assert.ok(
        bytes.length <= this.env.activeChunkMaxBytes,
        `Chunk ${bytes.length} exceeds active chunk max ${this.env.activeChunkMaxBytes} bytes`,
      );
      this.env.recordedWrites.push(bytes);
      this.env.sessionWrites[this.env.sessionWrites.length - 1].push(bytes);

      await Promise.resolve();

      const res = this.service.rxDecoder.feed(bytes, Date.now());
      if (res.status === 'complete' && this.env.peripheralHandler) {
        const msg = JSON.parse(res.payload);
        await this.env.peripheralHandler({
          msg,
          env: this.env,
          sessionIndex: this.env.sessionWrites.length,
        });
      }
    } finally {
      this.env.txInFlight = false;
    }
  }
}

class MockRxCharacteristic extends MockEventTarget {
  constructor() {
    super();
    this.uuid = BLE_UUIDS.CTRL_RX;
    this.notificationsStarted = false;
    this.value = null;
  }

  async startNotifications() {
    this.notificationsStarted = true;
    return this;
  }
}

test('BLE UUIDs and Milestone 1/2 constants match sak_constants.h', () => {
  const extractCppInt = (sym) => {
    const m = SAK_CONSTANTS_H.match(new RegExp(`\\b${sym}\\s*=\\s*(\\d+)\\s*;`));
    assert.ok(m, `Missing ${sym} in sak_constants.h`);
    return Number.parseInt(m[1], 10);
  };

  assert.equal(BLE_UUIDS.SERVICE, '4f9a0001-7c3b-4e82-9a1d-5b6c7d8e9f00');
  assert.equal(BLE_UUIDS.CTRL_TX, '4f9a0002-7c3b-4e82-9a1d-5b6c7d8e9f00');
  assert.equal(BLE_UUIDS.CTRL_RX, '4f9a0003-7c3b-4e82-9a1d-5b6c7d8e9f00');
  assert.equal(BLE_BASELINE_CHUNK_BYTES, extractCppInt('BLE_BASELINE_CHUNK_BYTES'));
  assert.equal(BLE_BASELINE_CHUNK_BYTES, 20);
  assert.equal(BLE_MAX_NEGOTIATED_CHUNK_BYTES, extractCppInt('BLE_MAX_NEGOTIATED_CHUNK_BYTES'));
  assert.equal(BLE_MAX_NEGOTIATED_CHUNK_BYTES, 180);
  assert.equal(MAX_WIRE_MESSAGE_BYTES_M1, extractCppInt('MAX_WIRE_MESSAGE_BYTES_M1'));
  assert.equal(MAX_WIRE_MESSAGE_BYTES_M1, 4096);
  assert.equal(MAX_WIRE_MESSAGE_BYTES_M2, extractCppInt('MAX_WIRE_MESSAGE_BYTES_M2'));
  assert.equal(MAX_WIRE_MESSAGE_BYTES_M2, 24576);
  assert.equal(MAX_EDITABLE_FILE_BYTES, extractCppInt('MAX_EDITABLE_FILE_BYTES'));
  assert.equal(MAX_EDITABLE_FILE_BYTES, 12288);
  assert.equal(BLE_REASSEMBLY_TIMEOUT_MS, extractCppInt('BLE_REASSEMBLY_TIMEOUT_MS'));
  assert.equal(BLE_REASSEMBLY_TIMEOUT_MS, 5000);
  assert.equal(MAX_QUICK_TYPE_BYTES, extractCppInt('MAX_QUICK_TYPE_BYTES'));
  assert.equal(MAX_QUICK_TYPE_BYTES, 4096);
  assert.equal(MAX_TEST_LABEL_BYTES, extractCppInt('MAX_TEST_LABEL_BYTES'));
  assert.equal(MAX_TEST_LABEL_BYTES, 64);
});

test('Shared framingCases vectors from tests/vectors/ble_framing_vectors.json', () => {
  assert.equal(VECTORS.schema, 1);
  assert.ok(Array.isArray(VECTORS.framingCases));
  assert.ok(VECTORS.framingCases.length >= 5);
  assert.ok(
    VECTORS.framingCases.some((tc) => tc.name === 'multi_chunk_180b_negotiated_m2' && tc.chunkMaxBytes === 180),
    'Expected shared 180-byte Milestone 2 framing vector',
  );

  for (const tc of VECTORS.framingCases) {
    if (tc.expectEncodeRejected) {
      assert.throws(
        () => encodeFrames(tc.msgId, tc.payload, tc.chunkMaxBytes, tc.maxWireBytes),
        (err) => err instanceof Error && (err.code === 'FRAME_TOO_LARGE' || /too large|wire/i.test(err.message)),
        `Expected encode rejection for ${tc.name}`,
      );

      // Produce oversized frames using higher limit, then verify decoder rejects with expectDecoderError
      const oversizedFrames = encodeFrames(tc.msgId, tc.payload, tc.chunkMaxBytes, tc.maxWireBytes * 2);
      const decoder = new FrameDecoder(tc.maxWireBytes, BLE_REASSEMBLY_TIMEOUT_MS);
      let sawError = null;
      for (let i = 0; i < oversizedFrames.length; i += 1) {
        const res = decoder.feed(oversizedFrames[i], 1000 + i);
        if (i + 1 < oversizedFrames.length) {
          assert.equal(res.status, 'incomplete', `${tc.name} chunk ${i}`);
        } else {
          assert.equal(res.status, 'error', `${tc.name} final chunk should error`);
          sawError = res.error;
        }
      }
      assert.equal(sawError, tc.expectDecoderError, `${tc.name} error mismatch`);

      // Decoder must recover cleanly for subsequent valid message
      const validFrames = encodeFrames(12, '{"ok":true}', BLE_BASELINE_CHUNK_BYTES, tc.maxWireBytes);
      assert.equal(validFrames.length, 1);
      const rec = decoder.feed(validFrames[0], 2100);
      assert.deepEqual(rec, { status: 'complete', payload: '{"ok":true}' });
      continue;
    }

    assert.equal(tc.expectOk, true, `Unexpected vector shape for ${tc.name}`);
    const frames = encodeFrames(tc.msgId, tc.payload, tc.chunkMaxBytes, tc.maxWireBytes);
    assert.ok(frames.length > 0, `${tc.name} expected non-empty frames`);

    if (tc.expectedFramesHex) {
      assert.equal(frames.length, tc.expectedFramesHex.length, `${tc.name} frame count`);
      for (let i = 0; i < frames.length; i += 1) {
        assert.ok(frames[i].length <= tc.chunkMaxBytes, `${tc.name} chunk ${i} <= ${tc.chunkMaxBytes}`);
        assert.equal(bytesToHex(frames[i]), tc.expectedFramesHex[i], `${tc.name} chunk ${i} hex`);
      }
    }

    if (tc.expectedChunkCount !== undefined) {
      assert.equal(frames.length, tc.expectedChunkCount, `${tc.name} chunk count`);
      for (const frame of frames) {
        assert.ok(frame.length <= tc.chunkMaxBytes);
      }
    }

    // Verify multi-byte UTF-8 split specifically in multi_chunk_20b_escaped_json
    if (tc.name === 'multi_chunk_20b_escaped_json') {
      assert.equal(frames[2][frames[2].length - 1], 0xc3);
      assert.equal(frames[3][4], 0xa9);
    }

    const decoder = new FrameDecoder(tc.maxWireBytes, BLE_REASSEMBLY_TIMEOUT_MS);
    for (let i = 0; i < frames.length; i += 1) {
      const res = decoder.feed(frames[i], 1000 + i * 10);
      if (i + 1 < frames.length) {
        assert.deepEqual(res, { status: 'incomplete' }, `${tc.name} chunk ${i}`);
      } else {
        assert.deepEqual(res, { status: 'complete', payload: tc.payload }, `${tc.name} final decoded payload`);
      }
    }
  }
});

test('Shared decoderStepCases vectors from tests/vectors/ble_framing_vectors.json', () => {
  assert.ok(Array.isArray(VECTORS.decoderStepCases));
  assert.ok(VECTORS.decoderStepCases.length >= 5);

  for (const tc of VECTORS.decoderStepCases) {
    const decoder = new FrameDecoder(tc.maxWireBytes, tc.timeoutMs);
    for (const step of tc.steps) {
      if (step.action === 'feed') {
        const res = decoder.feed(hexToBytes(step.frameHex), step.nowMs);
        assert.equal(res.status, step.expectStatus, `${tc.name} status`);
        if (step.expectStatus === 'complete') {
          assert.equal(res.payload, step.expectPayload, `${tc.name} payload`);
        } else if (step.expectStatus === 'error') {
          assert.equal(res.error, step.expectError, `${tc.name} error`);
        }
      } else if (step.action === 'checkTimeout') {
        const res = decoder.checkTimeout(step.nowMs);
        assert.equal(res.timedOut, step.expectTimedOut, `${tc.name} checkTimeout`);
        if (step.expectTimedOut) {
          assert.equal(res.error, step.expectError, `${tc.name} timeout error`);
        } else {
          assert.equal(res.error, null);
        }
      } else if (step.action === 'reset') {
        decoder.reset();
        assert.equal(decoder.isActive(), false);
      } else {
        assert.fail(`Unknown step action: ${step.action}`);
      }
    }
  }
});

test('FrameDecoder handles DataView offsets, invalid UTF-8 across chunks, empty frames, and malformed headers', () => {
  const decoder = new FrameDecoder(MAX_WIRE_MESSAGE_BYTES_M1, BLE_REASSEMBLY_TIMEOUT_MS);

  // Empty payload -> 1 frame (4 bytes), decodes to ''
  const emptyFrames = encodeFrames(7, '', BLE_BASELINE_CHUNK_BYTES, MAX_WIRE_MESSAGE_BYTES_M1);
  assert.equal(emptyFrames.length, 1);
  assert.equal(emptyFrames[0].length, 4);
  assert.deepEqual(decoder.feed(createOffsetDataView(emptyFrames[0]), 100), {
    status: 'complete',
    payload: '',
  });

  // Invalid UTF-8 split across chunks -> rejected with FRAME_MALFORMED on END and resets cleanly
  const badStart = new Uint8Array([0x10, 0x01, 0x00, 0x00, 0xc3]);
  const badEnd = new Uint8Array([0x10, 0x02, 0x01, 0x00, 0x28]);
  assert.deepEqual(decoder.feed(badStart, 200), { status: 'incomplete' });
  assert.deepEqual(decoder.feed(badEnd, 210), { status: 'error', error: 'FRAME_MALFORMED' });
  assert.equal(decoder.isActive(), false);

  // Continuation without START on idle decoder -> FRAME_MALFORMED
  assert.deepEqual(decoder.feed(new Uint8Array([0x01, 0x00, 0x00, 0x00, 0x61]), 300), {
    status: 'error',
    error: 'FRAME_MALFORMED',
  });

  // START with nonzero seq -> FRAME_SEQ_ERROR
  assert.deepEqual(decoder.feed(new Uint8Array([0x01, 0x01, 0x01, 0x00, 0x61]), 310), {
    status: 'error',
    error: 'FRAME_SEQ_ERROR',
  });

  // START mid-message -> FRAME_MALFORMED
  assert.deepEqual(decoder.feed(new Uint8Array([0x02, 0x01, 0x00, 0x00, 0x7b]), 400), {
    status: 'incomplete',
  });
  assert.deepEqual(decoder.feed(new Uint8Array([0x03, 0x03, 0x00, 0x00, 0x7b, 0x7d]), 410), {
    status: 'error',
    error: 'FRAME_MALFORMED',
  });

  // Unknown flag bits -> FRAME_MALFORMED
  assert.deepEqual(decoder.feed(new Uint8Array([0x04, 0x07, 0x00, 0x00, 0x7b, 0x7d]), 420), {
    status: 'error',
    error: 'FRAME_MALFORMED',
  });
});

test('validateTestLabel enforces single-line printable ASCII 1..64 bytes', () => {
  assert.deepEqual(validateTestLabel('Hello-Dongle-01'), { valid: true });
  assert.deepEqual(validateTestLabel('Z'.repeat(64)), { valid: true });

  assert.equal(validateTestLabel('').valid, false);
  assert.equal(validateTestLabel('a\nb').valid, false);
  assert.equal(validateTestLabel('a\rb').valid, false);
  assert.equal(validateTestLabel('a\0b').valid, false);
  assert.equal(validateTestLabel('bad\x1f').valid, false);
  assert.equal(validateTestLabel('bad\x7f').valid, false);
  assert.equal(validateTestLabel('café').valid, false);
  assert.equal(validateTestLabel('A'.repeat(65)).valid, false);
});

test('ScriptKnifeBleClient chunks commands sequentially via writeValueWithResponse and correlates responses & events', async () => {
  const receivedEvents = [];
  const receivedFrameErrors = [];
  const receivedCommands = [];

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      receivedCommands.push(msg);
      if (msg.cmd === 'get_status') {
        await env.sendPeripheralJson({
          id: msg.id,
          ok: true,
          data: {
            mode: 'RUN',
            sdHealthy: true,
            sdStatus: 'OK',
            bleName: 'ScriptKnife-1A2B',
            chunkMaxBytes: 20,
            maxWireBytes: 4096,
            scriptCount: 1,
            activeRun: null,
          },
        }, { msgId: 20 });
      } else if (msg.cmd === 'submit_action') {
        await env.sendPeripheralJson({
          id: msg.id,
          ok: true,
          data: {
            runId: '42-1',
            actionId: msg.params.actionId,
            stage: 'awaiting_button',
            includesAutoUac: false,
          },
        }, { msgId: 21 });
      }
    },
  });

  const client = new ScriptKnifeBleClient({
    bluetooth: env.createBluetooth(),
    onEvent: (evt) => receivedEvents.push(evt),
    onFrameError: (errEvt) => receivedFrameErrors.push(errEvt),
  });

  const info = await client.connect();
  assert.equal(info.name, 'ScriptKnife-1A2B');
  assert.equal(client.isConnected(), true);
  assert.deepEqual(env.requestCalls[0].filters, [{ services: [BLE_UUIDS.SERVICE] }]);

  const status = await client.getStatus();
  assert.equal(status.mode, 'RUN');
  assert.equal(status.chunkMaxBytes, 20);

  const label = 'Hello-World-0123456789';
  const submitRes = await client.submitAction('type_test_label', { label });
  assert.deepEqual(submitRes, {
    runId: '42-1',
    actionId: 'type_test_label',
    stage: 'awaiting_button',
    includesAutoUac: false,
  });

  assert.equal(receivedCommands[1].cmd, 'submit_action');
  assert.deepEqual(receivedCommands[1].params, {
    actionId: 'type_test_label',
    params: { label },
    appendEnter: false,
    allowMultiline: false,
  });

  // Verify multi-chunk CTRL_TX writes happened (> 1 frame for long submit_action)
  assert.ok(env.recordedWrites.length > 4);
  for (const chunk of env.recordedWrites) {
    assert.ok(chunk.length <= 20);
  }

  // Simulate asynchronous multi-chunk progress events & frame_error from dongle
  await env.sendPeripheralJson({
    event: 'action_progress',
    runId: '42-1',
    actionId: 'type_test_label',
    stage: 'typing',
    percent: 50,
    includesAutoUac: false,
    detail: 'Typing',
  }, { msgId: 22 });

  await env.sendPeripheralJson({
    event: 'action_progress',
    runId: '42-1',
    actionId: 'type_test_label',
    stage: 'hid_reports_sent',
    percent: 100,
    includesAutoUac: false,
    detail: 'HID reports sent',
  }, { msgId: 23 });

  await env.sendPeripheralJson({
    event: 'frame_error',
    code: 'FRAME_TIMEOUT',
  }, { msgId: 24 });

  assert.equal(receivedEvents.length, 2);
  assert.equal(receivedEvents[0].stage, 'typing');
  assert.equal(receivedEvents[1].stage, 'hid_reports_sent');
  assert.equal(receivedEvents[1].detail, 'HID reports sent');
  assert.deepEqual(receivedFrameErrors, [{ event: 'frame_error', code: 'FRAME_TIMEOUT' }]);

  await client.disconnect();
  assert.equal(client.isConnected(), false);
});

test('ScriptKnifeBleClient rejects in-flight submit_action on gattserverdisconnected and NEVER replays on reconnect', async () => {
  const sessionCommands = [];
  let disconnectCount = 0;

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg, sessionIndex }) => {
      sessionCommands.push({ sessionIndex, msg });
      if (sessionIndex === 1 && msg.cmd === 'submit_action') {
        // Deliberately withhold response, inject partial RX chunk, then drop BLE link
        const partialRx = encodeFrames(50, '{"id":99,"ok":true,"data":{"partial":true}}', 20, 4096)[0];
        env.emitRxNotification(partialRx);
        queueMicrotask(() => env.triggerPeripheralDisconnect());
        return;
      }
      if (sessionIndex === 2 && msg.cmd === 'get_status') {
        await env.sendPeripheralJson({
          id: msg.id,
          ok: true,
          data: {
            mode: 'RUN',
            sdHealthy: false,
            sdStatus: 'NO SD CARD',
            bleName: 'ScriptKnife-1A2B',
            chunkMaxBytes: 20,
            maxWireBytes: 4096,
            scriptCount: 0,
            activeRun: null,
          },
        }, { msgId: 60 });
      }
    },
  });

  const client = new ScriptKnifeBleClient({
    bluetooth: env.createBluetooth(),
    onDisconnect: () => {
      disconnectCount += 1;
    },
  });

  await client.connect();
  assert.equal(env.connectCount, 1);

  const inFlightSubmit = client.submitAction('type_test_label', { label: 'Never-Replay-This' });
  const queuedSecond = client.submitAction('type_test_label', { label: 'Queued-Never-Send' });

  await assert.rejects(
    inFlightSubmit,
    (err) => err instanceof Error && err.code === 'BLE_DISCONNECTED',
  );
  await assert.rejects(
    queuedSecond,
    (err) => err instanceof Error && err.code === 'BLE_DISCONNECTED',
  );
  assert.equal(disconnectCount, 1);
  assert.equal(client.isConnected(), false);

  // Reconnect as session 2: neither cancelled submit_action may be replayed!
  await client.connect();
  assert.equal(env.connectCount, 2);
  const status2 = await client.getStatus();
  assert.equal(status2.sdStatus, 'NO SD CARD');

  const session2Msgs = sessionCommands.filter((entry) => entry.sessionIndex === 2);
  assert.equal(session2Msgs.length, 1);
  assert.equal(session2Msgs[0].msg.cmd, 'get_status');
  assert.equal(
    sessionCommands.some((entry) => entry.sessionIndex === 2 && entry.msg.cmd === 'submit_action'),
    false,
    'Reconnect must NEVER replay cancelled submit_action',
  );

  await client.disconnect();
});

test('ScriptKnifeBleClient rejects unsupported actions and disconnected commands client-side', async () => {
  const env = new MockBleEnvironment();
  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });

  await assert.rejects(() => client.getStatus(), /not connected/i);

  await client.connect();
  await assert.rejects(
    () => client.submitAction('nonexistent_action', { label: 'test' }),
    /unsupported|allowlist/i,
  );
  assert.equal(env.recordedWrites.length, 0);
  await client.disconnect();
});

test('ScriptKnifeBleClient emits local FRAME_TIMEOUT when multi-chunk RX stalls and recovers cleanly', async () => {
  const frameErrors = [];
  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      if (msg.cmd === 'get_status') {
        await env.sendPeripheralJson({
          id: msg.id,
          ok: true,
          data: { mode: 'RUN', sdHealthy: true, sdStatus: 'OK' },
        }, { msgId: 77 });
      }
    },
  });

  const client = new ScriptKnifeBleClient({
    bluetooth: env.createBluetooth(),
    reassemblyTimeoutMs: 25,
    onFrameError: (errEvt) => frameErrors.push(errEvt),
  });

  await client.connect();
  // Inject only first chunk of a 2-chunk notification and let reassembly timer expire
  const partialChunk = encodeFrames(70, '{"event":"action_progress","detail":"stalled"}', 20, 4096)[0];
  env.emitRxNotification(partialChunk);

  await new Promise((resolve) => setTimeout(resolve, 75));
  assert.deepEqual(frameErrors, [{ event: 'frame_error', code: 'FRAME_TIMEOUT', local: true }]);

  // Client continues working cleanly on next complete message
  const status = await client.getStatus();
  assert.equal(status.mode, 'RUN');
  await client.disconnect();
});

test('Base64 and path validation helpers match firmware rules strictly', () => {
  // Binary round-trip across all 256 byte values
  const allBytes = new Uint8Array(256);
  for (let i = 0; i < 256; i += 1) {
    allBytes[i] = i;
  }
  const b64All = bytesToBase64(allBytes);
  assert.deepEqual(base64ToBytes(b64All), allBytes);

  // Empty & UTF-8 round-trip
  assert.equal(bytesToBase64(new Uint8Array(0)), '');
  assert.deepEqual(base64ToBytes(''), new Uint8Array(0));
  const utf8Sample = 'Write-Output "café — 🚀"\r\n';
  assert.equal(base64ToUtf8(utf8ToBase64(utf8Sample)), utf8Sample);

  // Strict malformed Base64 rejections matching firmware file_codec.cpp
  for (const bad of ['abc', 'ab$d', 'a=bc', '====', 'ab=c', 'ab==cd==', 'YWJ\n', 'AR==', 'YWF=']) {
    assert.throws(
      () => base64ToBytes(bad),
      (err) => err instanceof Error && err.code === 'INVALID_BASE64',
      `Expected INVALID_BASE64 for ${JSON.stringify(bad)}`,
    );
  }

  // Filename & path rules matching firmware script_catalog.cpp and file_codec.cpp
  assert.equal(isSafeScriptFilename('sample-readme.txt'), true);
  assert.equal(isSafeScriptFilename('win_diag_01.PS1'), true);
  assert.equal(isSafeScriptFilename('.hidden.ps1'), false);
  assert.equal(isSafeScriptFilename('-flag.ps1'), false);
  assert.equal(isSafeScriptFilename('trailing.'), false);
  assert.equal(isSafeScriptFilename('foo..bar.ps1'), false);
  assert.equal(isSafeScriptFilename('sub/file.ps1'), true);
  assert.equal(isSafeScriptFilename('windows/network/diag/file.ps1'), true);
  assert.equal(isSafeScriptFilename('a/b/c/d/e/too-deep.ps1'), false);
  assert.equal(isSafeScriptFilename('sub/../file.ps1'), false);
  assert.equal(isSafeScriptFilename('sub/.hidden.ps1'), false);
  assert.equal(isSafeScriptFilename('space name.ps1'), false);

  assert.equal(isSafeEditablePath('/config.json'), true);
  assert.equal(isSafeEditablePath('/scripts/test.ps1'), true);
  assert.equal(isSafeEditablePath('/scripts/test.json'), true);
  assert.equal(isSafeEditablePath('/scripts/test.SH'), true);
  assert.equal(isSafeEditablePath('/.scriptknife-media.json'), false);
  assert.equal(isSafeEditablePath('/scripts/payload.exe'), false);
  assert.equal(isSafeEditablePath('/scripts/../config.json'), false);

  assert.equal(isDeletablePath('/scripts/test.ps1'), true);
  assert.equal(isDeletablePath('/scripts/test.json'), true);
  assert.equal(isDeletablePath('/config.json'), false);
  assert.equal(isDeletablePath('/.scriptknife-media.json'), false);
  assert.equal(isDeletablePath('/scripts/'), false);
});

test('Milestone 2 exact 12288-byte file round-trip inside 24576-byte wire limit vs 12289-byte client rejection', async () => {
  const storage = new Map();
  let lastWireJsonLength = 0;

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      if (msg.cmd === 'write_file') {
        lastWireJsonLength = JSON.stringify(msg).length;
        const decoded = base64ToBytes(msg.params.contentBase64);
        assert.equal(decoded.length, MAX_EDITABLE_FILE_BYTES);
        storage.set(msg.params.path, decoded);
        await env.sendPeripheralJson(
          { id: msg.id, ok: true, data: { path: msg.params.path, sizeBytes: decoded.length } },
          { msgId: 30 },
        );
      } else if (msg.cmd === 'read_file') {
        const stored = storage.get(msg.params.path);
        assert.ok(stored, 'Expected stored file');
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              path: msg.params.path,
              sizeBytes: stored.length,
              contentBase64: bytesToBase64(stored),
            },
          },
          { msgId: 31 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({
    bluetooth: env.createBluetooth(),
  });
  await client.connect();
  assert.equal(client.getMaxWireBytes(), MAX_WIRE_MESSAGE_BYTES_M2);
  assert.equal(client.getChunkMaxBytes(), BLE_BASELINE_CHUNK_BYTES);

  // 12289-byte raw file MUST be rejected client-side BEFORE encoding or sending any BLE write.
  const tooBig = new Uint8Array(MAX_EDITABLE_FILE_BYTES + 1);
  tooBig.fill(0x41);
  await assert.rejects(
    () => client.writeFile('/scripts/too-big.txt', tooBig),
    (err) => err instanceof Error && err.code === 'FILE_TOO_LARGE',
  );
  assert.equal(env.recordedWrites.length, 0, 'Oversized file must emit zero BLE writes');

  // Exact 12288-byte binary buffer round-trips cleanly over 20B baseline within 24576B wire limit.
  const exact12k = new Uint8Array(MAX_EDITABLE_FILE_BYTES);
  for (let i = 0; i < exact12k.length; i += 1) {
    exact12k[i] = (i * 13 + 7) & 0xff;
  }
  const writeRes = await client.writeFile('/scripts/exact12k.txt', exact12k);
  assert.deepEqual(writeRes, { path: '/scripts/exact12k.txt', sizeBytes: 12288 });
  assert.ok(lastWireJsonLength > 16384 && lastWireJsonLength < MAX_WIRE_MESSAGE_BYTES_M2);
  assert.ok(env.recordedWrites.length > 1000, 'Expected >1000 20-byte chunks for 12KB write');

  const readRes = await client.readFile('/scripts/exact12k.txt');
  assert.equal(readRes.path, '/scripts/exact12k.txt');
  assert.equal(readRes.sizeBytes, 12288);
  assert.deepEqual(readRes.bytes, exact12k);

  await client.disconnect();
});

test('Milestone 2 negotiated chunkMaxBytes=180 round-trip, fallback on failure/unknown MTU, and reset on disconnect', async () => {
  let failSetChunkSize = false;
  const maxChunkSeenPerCmd = new Map();

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      if (msg.cmd === 'set_chunk_size') {
        if (failSetChunkSize) {
          await env.sendPeripheralJson(
            {
              id: msg.id,
              ok: false,
              error: { code: 'INVALID_PARAMS', message: 'Chunk size rejected' },
            },
            { msgId: 40 },
          );
          return;
        }
        env.activeChunkMaxBytes = msg.params.chunkMaxBytes;
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              chunkMaxBytes: msg.params.chunkMaxBytes,
              negotiatedMtu: 247,
              maxSupportedChunkBytes: 180,
            },
          },
          { msgId: 41 },
        );
      } else if (msg.cmd === 'write_file') {
        const sessionChunks = env.sessionWrites[env.sessionWrites.length - 1];
        const maxLen = Math.max(...sessionChunks.map((c) => c.length));
        maxChunkSeenPerCmd.set(msg.params.path, maxLen);
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              path: msg.params.path,
              sizeBytes: base64ToBytes(msg.params.contentBase64).length,
            },
          },
          { msgId: 42 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });
  await client.connect();
  assert.equal(client.getChunkMaxBytes(), 20);

  // Unknown or <=20 maxSupportedChunkBytes stays on 20B baseline with fallback=true.
  const unknownRes = await client.configureNegotiatedChunkSize({ negotiatedMtu: 23 }, true);
  assert.deepEqual(unknownRes, { chunkMaxBytes: 20, fallback: true });
  assert.equal(client.getChunkMaxBytes(), 20);

  const smallRes = await client.configureNegotiatedChunkSize(
    { negotiatedMtu: 23, maxSupportedChunkBytes: 20 },
    true,
  );
  assert.deepEqual(smallRes, { chunkMaxBytes: 20, fallback: true });
  assert.equal(client.getChunkMaxBytes(), 20);

  // When set_chunk_size fails, falls back cleanly to 20B.
  failSetChunkSize = true;
  const failedRes = await client.configureNegotiatedChunkSize(
    { negotiatedMtu: 247, maxSupportedChunkBytes: 180 },
    true,
  );
  assert.equal(failedRes.chunkMaxBytes, 20);
  assert.equal(failedRes.fallback, true);
  assert.ok(failedRes.error instanceof Error);
  assert.equal(client.getChunkMaxBytes(), 20);

  // When enabled and supported, upgrades to 180B and writes >20B frames.
  failSetChunkSize = false;
  const upgraded = await client.configureNegotiatedChunkSize(
    { negotiatedMtu: 247, maxSupportedChunkBytes: 180 },
    true,
  );
  assert.equal(upgraded.chunkMaxBytes, 180);
  assert.equal(upgraded.fallback, false);
  assert.equal(client.getChunkMaxBytes(), 180);

  const scriptBody = 'Write-Output "Hello-180B-Negotiated-Frames"\n'.repeat(20);
  const wRes = await client.writeFile('/scripts/fast-180b.ps1', scriptBody);
  assert.equal(wRes.path, '/scripts/fast-180b.ps1');
  assert.equal(maxChunkSeenPerCmd.get('/scripts/fast-180b.ps1'), 180);

  // Disconnect MUST reset chunkMaxBytes back to 20B baseline.
  env.triggerPeripheralDisconnect();
  assert.equal(client.isConnected(), false);
  assert.equal(client.getChunkMaxBytes(), 20);

  // Reconnect also starts at 20B baseline; opt-out resets to 20B.
  await client.connect();
  assert.equal(client.getChunkMaxBytes(), 20);
  await client.configureNegotiatedChunkSize({ negotiatedMtu: 247, maxSupportedChunkBytes: 180 }, true);
  assert.equal(client.getChunkMaxBytes(), 180);
  const optOut = await client.configureNegotiatedChunkSize(
    { negotiatedMtu: 247, maxSupportedChunkBytes: 180 },
    false,
  );
  assert.deepEqual(optOut, { chunkMaxBytes: 20, fallback: true });
  assert.equal(client.getChunkMaxBytes(), 20);

  await client.disconnect();
});

test('deleteFile blocks protected paths, setMode validates mode names, setConfig & mode_changed work cleanly', async () => {
  const receivedCommands = [];
  const receivedEvents = [];

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      receivedCommands.push(msg);
      if (msg.cmd === 'set_mode') {
        await env.sendPeripheralJson(
          { event: 'mode_changed', mode: msg.params.mode, sdHealthy: true, sdStatus: 'OK' },
          { msgId: 50 },
        );
        await env.sendPeripheralJson(
          { id: msg.id, ok: true, data: { mode: msg.params.mode, sdHealthy: true, sdStatus: 'OK' } },
          { msgId: 51 },
        );
      } else if (msg.cmd === 'delete_file') {
        await env.sendPeripheralJson(
          { id: msg.id, ok: true, data: { path: msg.params.path } },
          { msgId: 52 },
        );
      } else if (msg.cmd === 'set_config') {
        await env.sendPeripheralJson(
          { id: msg.id, ok: true, data: { config: msg.params.config } },
          { msgId: 53 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({
    bluetooth: env.createBluetooth(),
    onEvent: (evt) => receivedEvents.push(evt),
  });
  await client.connect();

  // Protected paths rejected client-side with PROTECTED_PATH and zero BLE writes.
  await assert.rejects(
    () => client.deleteFile('/config.json'),
    (err) => err instanceof Error && err.code === 'PROTECTED_PATH',
  );
  await assert.rejects(
    () => client.deleteFile('/.scriptknife-media.json'),
    (err) => err instanceof Error && err.code === 'PROTECTED_PATH',
  );
  await assert.rejects(
    () => client.deleteFile('/scripts/../evil.ps1'),
    (err) => err instanceof Error && err.code === 'INVALID_PATH',
  );

  // Invalid mode names rejected client-side with zero BLE writes.
  await assert.rejects(
    () => client.setMode('UNKNOWN'),
    (err) => err instanceof Error && err.code === 'INVALID_PARAMS',
  );
  assert.equal(env.recordedWrites.length, 0);

  // Valid setMode('BLE_EDIT'), setConfig, deleteFile succeed and mode_changed event is routed.
  const modeRes = await client.setMode('BLE_EDIT');
  assert.deepEqual(modeRes, { mode: 'BLE_EDIT', sdHealthy: true, sdStatus: 'OK' });
  assert.deepEqual(receivedEvents, [
    { event: 'mode_changed', mode: 'BLE_EDIT', sdHealthy: true, sdStatus: 'OK' },
  ]);

  const cfg = {
    deviceName: 'ScriptKnife-Lab',
    volumeLabel: 'TDONGLE',
    keyDelayMs: 10,
    shellDelayMs: 600,
    uacDelayMs: 1500,
    cmdReadyDelayMs: 800,
    lineDelayMs: 25,
    requireConfirmTap: true,
  };
  const cfgRes = await client.setConfig(cfg);
  assert.deepEqual(cfgRes, { config: cfg });
  assert.deepEqual(receivedCommands[1].params, { config: cfg });

  const delRes = await client.deleteFile('/scripts/temp.ps1');
  assert.deepEqual(delRes, { path: '/scripts/temp.ps1' });

  await client.disconnect();
});

test('Edit-mode BLE disconnect rejects in-flight writeFile, resets chunk size to 20B, and NEVER replays on reconnect', async () => {
  const sessionCommands = [];

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg, sessionIndex }) => {
      sessionCommands.push({ sessionIndex, msg });
      if (sessionIndex === 1 && msg.cmd === 'set_chunk_size') {
        env.activeChunkMaxBytes = msg.params.chunkMaxBytes;
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              chunkMaxBytes: msg.params.chunkMaxBytes,
              negotiatedMtu: 247,
              maxSupportedChunkBytes: 180,
            },
          },
          { msgId: 60 },
        );
        return;
      }
      if (sessionIndex === 1 && msg.cmd === 'write_file') {
        // Drop connection mid-edit before sending response.
        queueMicrotask(() => env.triggerPeripheralDisconnect());
        return;
      }
      if (sessionIndex === 2 && msg.cmd === 'get_status') {
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              mode: 'RUN',
              sdHealthy: true,
              sdStatus: 'OK',
              chunkMaxBytes: 20,
              maxWireBytes: 24576,
              maxFileBytes: 12288,
              negotiatedMtu: 247,
              maxSupportedChunkBytes: 180,
              editable: false,
            },
          },
          { msgId: 61 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });
  await client.connect();
  await client.setChunkSize(180);
  assert.equal(client.getChunkMaxBytes(), 180);

  const inFlightWrite = client.writeFile('/scripts/aborted.ps1', 'Write-Output "AbortMe"\n');
  const queuedSecondWrite = client.writeFile('/scripts/queued-never-send.ps1', 'Write-Output "Never"\n');

  await assert.rejects(
    inFlightWrite,
    (err) => err instanceof Error && err.code === 'BLE_DISCONNECTED',
  );
  await assert.rejects(
    queuedSecondWrite,
    (err) => err instanceof Error && err.code === 'BLE_DISCONNECTED',
  );
  assert.equal(client.isConnected(), false);
  assert.equal(client.getChunkMaxBytes(), 20);

  // Reconnect as session 2: chunk size starts at 20B and NO write_file is ever replayed.
  await client.connect();
  assert.equal(client.getChunkMaxBytes(), 20);
  const status2 = await client.getStatus();
  assert.equal(status2.mode, 'RUN');

  const session2Msgs = sessionCommands.filter((e) => e.sessionIndex === 2);
  assert.equal(session2Msgs.length, 1);
  assert.equal(session2Msgs[0].msg.cmd, 'get_status');
  assert.equal(
    sessionCommands.some((e) => e.sessionIndex === 2 && e.msg.cmd === 'write_file'),
    false,
    'Reconnect must NEVER replay cancelled write_file',
  );

  await client.disconnect();
});

test('readFile rejects responses missing string contentBase64 with INVALID_RESPONSE', async () => {
  let replyPayload = { path: '/scripts/test.txt', sizeBytes: 0 };

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      if (msg.cmd === 'read_file') {
        await env.sendPeripheralJson({ id: msg.id, ok: true, data: replyPayload }, { msgId: 70 });
      }
    },
  });

  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });
  await client.connect();

  await assert.rejects(
    () => client.readFile('/scripts/test.txt'),
    (err) => err instanceof Error && err.code === 'INVALID_RESPONSE',
  );

  replyPayload = { path: '/scripts/test.txt', sizeBytes: 4, contentBase64: 12345 };
  await assert.rejects(
    () => client.readFile('/scripts/test.txt'),
    (err) => err instanceof Error && err.code === 'INVALID_RESPONSE',
  );

  await client.disconnect();
});

test('validateQuickTypeText enforces single-line/multiline ASCII bounds and trailing newline stripping', () => {
  // Single-line valid cases
  assert.deepEqual(validateQuickTypeText('Hello world', false), {
    valid: true,
    normalized: 'Hello world',
  });
  assert.equal(validateQuickTypeText('A'.repeat(MAX_QUICK_TYPE_BYTES), false).valid, true);

  // Single-line rejections
  assert.equal(validateQuickTypeText('', false).valid, false);
  assert.equal(validateQuickTypeText('line1\nline2', false).valid, false);
  assert.equal(validateQuickTypeText('line1\rline2', false).valid, false);
  assert.equal(validateQuickTypeText('line1\r\nline2', false).valid, false);
  assert.equal(validateQuickTypeText('bad\0nul', false).valid, false);
  assert.equal(validateQuickTypeText('bad\x1fctrl', false).valid, false);
  assert.equal(validateQuickTypeText('bad\x7fdel', false).valid, false);
  assert.equal(validateQuickTypeText('café', false).valid, false);
  assert.equal(validateQuickTypeText('A'.repeat(MAX_QUICK_TYPE_BYTES + 1), false).valid, false);

  // Multiline valid cases (normalizes CRLF/CR to LF and strips trailing newlines)
  assert.deepEqual(validateQuickTypeText('line1\r\nline2\rline3\n\n', true), {
    valid: true,
    normalized: 'line1\nline2\nline3',
  });
  assert.equal(validateQuickTypeText('B'.repeat(MAX_QUICK_TYPE_BYTES), true).valid, true);

  // Multiline rejections (trailing newlines only, NUL, non-ASCII, > 4096 bytes)
  assert.equal(validateQuickTypeText('\n', true).valid, false);
  assert.equal(validateQuickTypeText('\r\n\r\n\n', true).valid, false);
  assert.equal(validateQuickTypeText('ok\0bad', true).valid, false);
  assert.equal(validateQuickTypeText('ok\n\tbad', true).valid, false);
  assert.equal(validateQuickTypeText('ok\ncafé', true).valid, false);
  assert.equal(validateQuickTypeText('B'.repeat(MAX_QUICK_TYPE_BYTES + 1), true).valid, false);
});

test('submitCatalogScript sends exact Milestone 3a payload and surfaces approval_keystroke_sent separately from hid_reports_sent', async () => {
  const receivedCommands = [];
  const receivedEvents = [];

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      receivedCommands.push(msg);
      if (msg.cmd === 'submit_action' && msg.params.actionId === 'run_catalog_script') {
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              runId: '99-1',
              actionId: 'run_catalog_script',
              stage: 'awaiting_button',
              includesAutoUac: true,
            },
          },
          { msgId: 80 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({
    bluetooth: env.createBluetooth(),
    onEvent: (evt) => receivedEvents.push(evt),
  });
  await client.connect();

  // Client-side validation rejects unsafe filenames, non-string param values, and send_uac_yes with zero BLE writes.
  await assert.rejects(
    () => client.submitCatalogScript({ filename: '../evil.ps1' }),
    (err) => err instanceof Error && err.code === 'INVALID_PARAMS',
  );
  await assert.rejects(
    () =>
      client.submitCatalogScript({
        filename: 'win-net-diag.ps1',
        params: { InterfaceAlias: 123 },
      }),
    (err) => err instanceof Error && err.code === 'INVALID_PARAMS',
  );
  await assert.rejects(
    () => client.submitAction('send_uac_yes', {}),
    (err) => err instanceof Error && err.code === 'UNSUPPORTED_ACTION',
  );
  assert.equal(env.recordedWrites.length, 0);

  const res = await client.submitCatalogScript({
    filename: 'win-net-diag.ps1',
    appendEnter: true,
    allowMultiline: false,
    params: { InterfaceAlias: 'Ethernet' },
  });

  assert.deepEqual(res, {
    runId: '99-1',
    actionId: 'run_catalog_script',
    stage: 'awaiting_button',
    includesAutoUac: true,
  });
  assert.equal(receivedCommands.length, 1);
  assert.equal(receivedCommands[0].cmd, 'submit_action');
  assert.deepEqual(receivedCommands[0].params, {
    actionId: 'run_catalog_script',
    filename: 'win-net-diag.ps1',
    appendEnter: true,
    allowMultiline: false,
    params: { InterfaceAlias: 'Ethernet' },
  });

  // Simulate multi-stage progress including separate approval_keystroke_sent and hid_reports_sent events.
  const stages = [
    { stage: 'delivering_shell', percent: 0, detail: 'Opening shell' },
    { stage: 'approval_keystroke_sent', percent: 0, detail: 'Approval keystroke sent' },
    { stage: 'typing', percent: 50, detail: 'Typing' },
    { stage: 'hid_reports_sent', percent: 100, detail: 'HID reports sent' },
  ];
  for (let i = 0; i < stages.length; i += 1) {
    await env.sendPeripheralJson(
      {
        event: 'action_progress',
        runId: '99-1',
        actionId: 'run_catalog_script',
        stage: stages[i].stage,
        percent: stages[i].percent,
        includesAutoUac: true,
        detail: stages[i].detail,
      },
      { msgId: 81 + i },
    );
  }

  assert.equal(receivedEvents.length, 4);
  assert.equal(receivedEvents[1].stage, 'approval_keystroke_sent');
  assert.equal(receivedEvents[1].detail, 'Approval keystroke sent');
  assert.equal(receivedEvents[1].includesAutoUac, true);
  assert.equal(receivedEvents[3].stage, 'hid_reports_sent');
  assert.equal(receivedEvents[3].detail, 'HID reports sent');
  assert.notEqual(receivedEvents[1].stage, receivedEvents[3].stage);

  await client.disconnect();
});

test('submitQuickType sends exact schema, rejects multiline when allowMultiline=false, and rejects autoApproveUac', async () => {
  const receivedCommands = [];
  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      receivedCommands.push(msg);
      if (msg.cmd === 'submit_action' && msg.params.actionId === 'quick_type') {
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              runId: '100-1',
              actionId: 'quick_type',
              stage: 'awaiting_button',
              includesAutoUac: false,
            },
          },
          { msgId: 90 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });
  await client.connect();

  await assert.rejects(
    () =>
      client.submitQuickType({
        text: 'line1\nline2',
        appendEnter: false,
        allowMultiline: false,
      }),
    (err) => err instanceof Error && err.code === 'INVALID_PARAMS',
  );
  await assert.rejects(
    () =>
      client.submitAction({
        actionId: 'quick_type',
        params: { text: 'Hello' },
        autoApproveUac: true,
      }),
    (err) => err instanceof Error && err.code === 'INVALID_PARAMS',
  );
  assert.equal(env.recordedWrites.length, 0);

  const res1 = await client.submitQuickType({
    text: 'Hello world',
    appendEnter: false,
    allowMultiline: false,
  });
  assert.equal(res1.includesAutoUac, false);
  assert.deepEqual(receivedCommands[0].params, {
    actionId: 'quick_type',
    appendEnter: false,
    allowMultiline: false,
    params: { text: 'Hello world' },
  });

  await client.submitQuickType({
    text: 'line1\r\nline2\n',
    appendEnter: true,
    allowMultiline: true,
  });
  assert.deepEqual(receivedCommands[1].params, {
    actionId: 'quick_type',
    appendEnter: true,
    allowMultiline: true,
    params: { text: 'line1\r\nline2\n' },
  });

  await client.disconnect();
});

test('Disconnect during run_catalog_script rejects in-flight command and NEVER replays on reconnect', async () => {
  const sessionCommands = [];

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg, sessionIndex }) => {
      sessionCommands.push({ sessionIndex, msg });
      if (sessionIndex === 1 && msg.cmd === 'submit_action') {
        queueMicrotask(() => env.triggerPeripheralDisconnect());
        return;
      }
      if (sessionIndex === 2 && msg.cmd === 'get_status') {
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              mode: 'RUN',
              sdHealthy: true,
              sdStatus: 'OK',
              chunkMaxBytes: 20,
              activeRun: null,
            },
          },
          { msgId: 95 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });
  await client.connect();

  const inFlight = client.submitCatalogScript({
    filename: 'win-net-diag.ps1',
    appendEnter: true,
    allowMultiline: false,
    params: { InterfaceAlias: 'Ethernet' },
  });
  const queued = client.submitCatalogScript({
    filename: 'linux-net-diag.sh',
    appendEnter: true,
    allowMultiline: false,
    params: { IFACE: 'eth0' },
  });

  await assert.rejects(
    inFlight,
    (err) => err instanceof Error && err.code === 'BLE_DISCONNECTED',
  );
  await assert.rejects(
    queued,
    (err) => err instanceof Error && err.code === 'BLE_DISCONNECTED',
  );
  assert.equal(client.isConnected(), false);

  await client.connect();
  const status2 = await client.getStatus();
  assert.equal(status2.mode, 'RUN');

  const session2Msgs = sessionCommands.filter((entry) => entry.sessionIndex === 2);
  assert.equal(session2Msgs.length, 1);
  assert.equal(session2Msgs[0].msg.cmd, 'get_status');
  assert.equal(
    sessionCommands.some((entry) => entry.sessionIndex === 2 && entry.msg.cmd === 'submit_action'),
    false,
    'Reconnect must NEVER replay cancelled run_catalog_script',
  );

  await client.disconnect();
});

test('setConfirmTap sends set_confirm_tap command and validates boolean input', async () => {
  const received = [];
  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      received.push(msg);
      if (msg.cmd === 'set_confirm_tap') {
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              requireConfirmTap: Boolean(msg.params.requireConfirmTap),
              persisted: false,
            },
          },
          { msgId: 96 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });
  await client.connect();

  await assert.rejects(
    () => client.setConfirmTap('no'),
    (err) => err instanceof Error && err.code === 'INVALID_PARAMS',
  );
  assert.equal(received.length, 0);

  const offRes = await client.setConfirmTap(false);
  assert.equal(offRes.requireConfirmTap, false);
  assert.deepEqual(received[0].params, { requireConfirmTap: false });

  const onRes = await client.setConfirmTap(true);
  assert.equal(onRes.requireConfirmTap, true);
  assert.deepEqual(received[1].params, { requireConfirmTap: true });

  await client.disconnect();
});

test('setMode supports USB_WRITE, surfaces SAFE_EJECT_REQUIRED before safe-eject, and reclaims RUN cleanly', async () => {
  let currentMode = 'RUN';
  let hostSafeEjected = false;
  const receivedEvents = [];

  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      if (msg.cmd === 'set_mode') {
        const target = msg.params.mode;
        if (currentMode === 'USB_WRITE' && target === 'RUN' && !hostSafeEjected) {
          await env.sendPeripheralJson(
            {
              id: msg.id,
              ok: false,
              error: {
                code: 'SAFE_EJECT_REQUIRED',
                message: 'Safely eject drive on PC first',
              },
            },
            { msgId: 97 },
          );
          return;
        }
        currentMode = target;
        if (target !== 'USB_WRITE') {
          hostSafeEjected = false;
        }
        const payload = {
          mode: currentMode,
          sdHealthy: true,
          sdStatus: 'OK',
          usbWriteEnabled: true,
          hostSafeEjected,
          mscStartStop: {
            count: hostSafeEjected ? 1 : 0,
            powerCondition: 0,
            start: false,
            loadEject: hostSafeEjected,
          },
        };
        await env.sendPeripheralJson(
          { event: 'mode_changed', ...payload },
          { msgId: 98 },
        );
        await env.sendPeripheralJson(
          { id: msg.id, ok: true, data: payload },
          { msgId: 99 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({
    bluetooth: env.createBluetooth(),
    onEvent: (evt) => receivedEvents.push(evt),
  });
  await client.connect();

  const enterRes = await client.setMode('USB_WRITE');
  assert.equal(enterRes.mode, 'USB_WRITE');
  assert.equal(enterRes.hostSafeEjected, false);

  await assert.rejects(
    () => client.setMode('RUN'),
    (err) =>
      err instanceof Error &&
      err.code === 'SAFE_EJECT_REQUIRED' &&
      err.message === 'Safely eject drive on PC first',
  );

  hostSafeEjected = true;
  await env.sendPeripheralJson(
    {
      event: 'mode_changed',
      mode: 'USB_WRITE',
      sdHealthy: true,
      sdStatus: 'OK',
      usbWriteEnabled: true,
      hostSafeEjected: true,
      mscStartStop: { count: 1, powerCondition: 0, start: false, loadEject: true },
    },
    { msgId: 100 },
  );

  const reclaimRes = await client.setMode('RUN');
  assert.equal(reclaimRes.mode, 'RUN');
  assert.equal(reclaimRes.hostSafeEjected, false);
  assert.equal(receivedEvents.some((e) => e.hostSafeEjected === true), true);

  await client.disconnect();
});

test('submitKeyCombo sends send_key_combo and .ducky files are allowed as editable paths', async () => {
  assert.equal(isSafeEditablePath('/scripts/demo-macro.ducky'), true);
  assert.equal(isDeletablePath('/scripts/demo-macro.ducky'), true);

  const received = [];
  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      received.push(msg);
      if (msg.cmd === 'submit_action' && msg.params.actionId === 'send_key_combo') {
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              runId: '105-1',
              actionId: 'send_key_combo',
              stage: 'typing',
              includesAutoUac: false,
            },
          },
          { msgId: 105 },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });
  await client.connect();

  await assert.rejects(
    () => client.submitKeyCombo('   '),
    (err) => err instanceof Error && err.code === 'INVALID_PARAMS',
  );
  assert.equal(received.length, 0);

  const res = await client.submitKeyCombo('CTRL+ALT+DELETE');
  assert.equal(res.actionId, 'send_key_combo');
  assert.deepEqual(received[0].params, {
    actionId: 'send_key_combo',
    appendEnter: false,
    allowMultiline: false,
    params: { combo: 'CTRL+ALT+DELETE' },
  });

  await client.disconnect();
});

test('listScripts auto-paginates across multiple pages for nested catalogs', async () => {
  const all = [
    { filename: 'windows/net/diag.ps1', name: 'diag' },
    { filename: 'linux/net/check.sh', name: 'check' },
    { filename: 'macos/demo.ducky', name: 'demo' },
  ];
  const pagesRequested = [];
  const env = new MockBleEnvironment({
    peripheralHandler: async ({ msg }) => {
      if (msg.cmd === 'list_scripts') {
        const offset = msg.params.offset ?? 0;
        const limit = msg.params.limit ?? 2;
        pagesRequested.push({ offset, limit });
        const slice = all.slice(offset, offset + limit);
        await env.sendPeripheralJson(
          {
            id: msg.id,
            ok: true,
            data: {
              scripts: slice,
              total: all.length,
              offset,
              hasMore: offset + slice.length < all.length,
            },
          },
          { msgId: 110 + pagesRequested.length },
        );
      }
    },
  });

  const client = new ScriptKnifeBleClient({ bluetooth: env.createBluetooth() });
  await client.connect();

  const res = await client.listScripts(2);
  assert.equal(res.total, 3);
  assert.equal(res.scripts.length, 3);
  assert.equal(res.scripts[0].filename, 'windows/net/diag.ps1');
  assert.equal(res.scripts[2].filename, 'macos/demo.ducky');
  assert.deepEqual(pagesRequested, [
    { offset: 0, limit: 2 },
    { offset: 2, limit: 2 },
  ]);

  await client.disconnect();
});
