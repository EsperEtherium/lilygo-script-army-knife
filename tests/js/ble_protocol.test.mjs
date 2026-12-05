import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';

import {
  BLE_BASELINE_CHUNK_BYTES,
  BLE_REASSEMBLY_TIMEOUT_MS,
  BLE_UUIDS,
  FrameDecoder,
  MAX_TEST_LABEL_BYTES,
  MAX_WIRE_MESSAGE_BYTES_M1,
  ScriptKnifeBleClient,
  encodeFrames,
  validateTestLabel,
} from '../../pwa/ble-protocol.js';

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
  constructor({ deviceName = 'ScriptKnife-1A2B', peripheralHandler } = {}) {
    this.deviceName = deviceName;
    this.peripheralHandler = peripheralHandler;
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

  async sendPeripheralJson(obj, { chunkMaxBytes = 20, msgId = 1, withOffset = true } = {}) {
    const frames = encodeFrames(msgId, JSON.stringify(obj), chunkMaxBytes, MAX_WIRE_MESSAGE_BYTES_M1);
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
    this.rxDecoder = new FrameDecoder(MAX_WIRE_MESSAGE_BYTES_M1, BLE_REASSEMBLY_TIMEOUT_MS);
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
      assert.ok(bytes.length <= BLE_BASELINE_CHUNK_BYTES, `Chunk ${bytes.length} exceeds 20 bytes`);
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

test('BLE UUIDs and Milestone 1 baseline constants match sak_constants.h', () => {
  assert.equal(BLE_UUIDS.SERVICE, '4f9a0001-7c3b-4e82-9a1d-5b6c7d8e9f00');
  assert.equal(BLE_UUIDS.CTRL_TX, '4f9a0002-7c3b-4e82-9a1d-5b6c7d8e9f00');
  assert.equal(BLE_UUIDS.CTRL_RX, '4f9a0003-7c3b-4e82-9a1d-5b6c7d8e9f00');
  assert.equal(BLE_BASELINE_CHUNK_BYTES, 20);
  assert.equal(MAX_WIRE_MESSAGE_BYTES_M1, 4096);
  assert.equal(BLE_REASSEMBLY_TIMEOUT_MS, 5000);
  assert.equal(MAX_TEST_LABEL_BYTES, 64);
});

test('Shared framingCases vectors from tests/vectors/ble_framing_vectors.json', () => {
  assert.equal(VECTORS.schema, 1);
  assert.ok(Array.isArray(VECTORS.framingCases));
  assert.ok(VECTORS.framingCases.length >= 4);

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
