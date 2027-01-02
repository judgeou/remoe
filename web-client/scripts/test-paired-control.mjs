import assert from 'node:assert/strict';
import { test } from 'node:test';
import { setImmediate as tick } from 'node:timers/promises';
import { RemoeBrowserClient } from '../src/core/remoe-client.js';
import { MAGIC, SIGNAL_TYPE, decodeStreamStatus, encodeClipboardText, encodeClientConfig, encodeSignal, SignalFrameBuffer } from '../src/core/protocol.js';
import { PAIRED_TEXT_MAGIC, REPLACEMENT_TEXT_MAGIC, encodePairedTextCommit, pairedAnswerCapabilities, translateControlVersion } from '../src/core/paired-control.js';
import { FILE_MAGIC, decodeFileMessage, encodeFileMessage } from '../src/core/file-clipboard.js';

const paired = 'a=x-remoe-paired:12';
const file = 'a=x-remoe-file:FCLP';
const answer = (...attributes) => ['v=0', ...attributes, 'm=video 9 UDP/TLS/RTP/SAVPF 96', ''].join('\r\n');
const wire = (value) => new DataView(value.buffer, value.byteOffset, value.byteLength);
const version = (value) => wire(value).getUint16(4, true);
const bytes = (...data) => Uint8Array.from(data);
const name = (fileName) => new TextEncoder().encode(fileName);
const frame = (kind, id = 2, size = 0, offset = 0, payload = bytes()) =>
  encodeFileMessage({ kind, id, size, offset }, payload);
const testFile = (...pieces) => Object.assign(new Blob(pieces), { name: 'upload.bin' });

test('仅严格会话级 SDP answer 标记启用 v12 和双标记文件', () => {
  const caps = (sdp, type = 'answer') => pairedAnswerCapabilities(type, sdp);
  assert.deepEqual(caps(answer(paired, file)), { version: 12, extensions: 0xc0 });
  assert.deepEqual(caps(answer(paired).replaceAll('\r\n', '\n')), { version: 12, extensions: 0x40 });
  for (const sdp of [answer(), answer(file), answer(paired, paired), answer(paired, 'a=X-REMOE-PAIRED:12'),
    answer(' '+paired), answer(paired+' '), answer(paired+'0'), answer() + paired, answer(paired) + paired,
    answer(paired, 'a=x-remoe-paired :13'), paired, answer('x=' + paired)]) {
    assert.deepEqual(caps(sdp), { version: 11, extensions: 0 });
  }
  assert.equal(caps(answer(paired), 'offer').version, 11);
  for (const sdp of [answer(paired)+file, answer(paired,file,file), answer(paired,file+' '),
    answer(paired, 'a=x-remoe-file:1'), answer(paired, 'a=x-remoe-file:fclp'), answer(paired, file, 'a=x-remoe-file:1')]) {
    assert.deepEqual(caps(sdp), { version: 12, extensions: 0x40 });
  }
});

test('Config、传统控制包和独立平面保持正确的版本和 flags', () => {
  assert.equal(Buffer.from(encodeClientConfig()).subarray(0, 8).toString('hex'), '524d43460b002400');
  assert.equal(wire(encodeClientConfig()).getUint32(24, true), 0x0f);
  const config = encodeClientConfig({}, { version: 12, flags: 0xcf });
  assert.equal(Buffer.from(config).subarray(0, 8).toString('hex'), '524d43460c002400');
  assert.equal(wire(config).getUint32(24, true), 0xcf);
  assert.throws(() => encodeClientConfig({}, { version: 11, flags: 0x40 }));
  assert.throws(() => encodeClientConfig({}, { version: 12, flags: 0x200 }));
  assert.throws(() => encodeClientConfig({}, { version: 13, flags: 0 }));
  const original = encodeClipboardText('汉');
  const outbound = translateControlVersion(original, 11, 12);
  assert.equal(version(original), 11);
  assert.equal(version(outbound), 12);
  assert.deepEqual(translateControlVersion(outbound, 12, 11), original);
  assert.throws(() => translateControlVersion(original, 12, 11));
  assert.throws(() => translateControlVersion(outbound, 11, 11));
  assert.throws(() => translateControlVersion(bytes(1, 2, 3), 11, 12));
  const wrms = encodeSignal(SIGNAL_TYPE.ready);
  assert.equal(version(wrms), 11);
  assert.throws(() => translateControlVersion(wrms, 11, 12));
  assert.throws(() => translateControlVersion(frame(3), 12, 11));
  const video = new Uint8Array(36);
  wire(video).setUint32(0, MAGIC.videoChunk, true);
  wire(video).setUint16(4, 11, true);
  assert.throws(() => translateControlVersion(video, 11, 12));
});

test('TEXT 纯提交字节向量，超上限一次改发 RTXT', () => {
  const payload = encodePairedTextCommit('中😀', 0x78563412);
  assert.equal(wire(payload).getUint32(0, true), PAIRED_TEXT_MAGIC);
  assert.equal(Buffer.from(translateControlVersion(payload, 11, 12)).toString('hex'), '544558540c0010000700000012345678e4b8adf09f9880');
  const max = encodePairedTextCommit('😀'.repeat(1024), 3);
  assert.equal(wire(max).getUint32(0, true), PAIRED_TEXT_MAGIC);
  const extra = encodePairedTextCommit('😀'.repeat(1024) + 'x', 4);
  assert.equal(wire(extra).getUint32(0, true), REPLACEMENT_TEXT_MAGIC);
  assert.equal(wire(extra).getUint16(6, true), 20);
  assert.equal(wire(extra).getUint32(8, true), 0);
  assert.equal(wire(extra).getUint32(12, true), 4097);
  assert.equal(wire(extra).getUint32(16, true), 4);
  assert.equal(encodePairedTextCommit('x'.repeat(65_536), 0).length, 65_556);
  for (const bad of ['', 'a\0b', '\ud800', '\udc00', '😀'.repeat(16_385), 'a'.repeat(65_537)]) {
    assert.throws(() => encodePairedTextCommit(bad, 0));
  }
});

async function mockBrowser(t, sdp, events) {
  class Socket {
    static OPEN = 1;
    static instance;
    readyState = 1;
    sent = [];
    constructor() {
      Socket.instance = this;
      queueMicrotask(() => this.onmessage({ data: 'registered' }));
    }
    send(value) { this.sent.push(value); }
    close() {}
    signal(kind, value, metadata) { this.onmessage({ data: encodeSignal(kind, value, metadata) }); }
  }
  class Channel {
    readyState = 'open';
    bufferedAmount = 0;
    sent = [];
    close() { this.readyState = 'closed'; }
    send(value) { this.sent.push(value); }
    consume(value) { this.onmessage({ data: value }); }
  }
  class Peer {
    static instance;
    channels = new Map();
    constructor() { Peer.instance = this; }
    addTransceiver() { return { setCodecPreferences() {} }; }
    createDataChannel(label) {
      const c = new Channel();
      this.channels.set(label, c);
      return c;
    }
    async createOffer() { return { sdp: answer(), type: 'offer' }; }
    async setLocalDescription() {}
    async setRemoteDescription() {}
    close() {}
  }
  class Decoder {
    static async isConfigSupported(config) { return { supported: true, config }; }
    configure() {}
    close() {}
  }
  const restore = new Map();
  const receiver = { getCapabilities: () => ({ codecs: [{ mimeType: 'video/AV1' }] }) };
  for (const [k, value] of Object.entries({ WebSocket: Socket, RTCPeerConnection: Peer, RTCRtpReceiver: receiver,
    VideoDecoder: Decoder, isSecureContext: true })) {
    restore.set(k, Object.getOwnPropertyDescriptor(globalThis, k));
    Object.defineProperty(globalThis, k, { configurable: true, value });
  }
  const session = new RemoeBrowserClient({ websocket: 'fake', stun: 'fake' }, {}, events);
  t.after(() => {
    session.stop();
    for (const [k, descriptor] of restore) {
      if (descriptor) Object.defineProperty(globalThis, k, descriptor);
      else delete globalThis[k];
    }
  });
  await session.connect();
  const ws = Socket.instance;
  const peer = Peer.instance;
  const control = peer.channels.get('remoe-control');
  control.onopen();
  peer.channels.get('remoe-video').onopen();
  peer.ontrack({ track: { kind: 'video' } });
  peer.onicecandidate({ candidate: null });
  ws.signal(SIGNAL_TYPE.ready);
  ws.signal(SIGNAL_TYPE.acknowledged);
  await tick();
  assert.equal(control.sent.length, 0); // SDP promise has not selected a version.
  ws.signal(SIGNAL_TYPE.description, sdp, 'answer');
  await tick();
  assert.equal(control.sent.length, pairedAnswerCapabilities('answer', sdp).version === 12 ? 2 : 1);
  assert.ok(ws.sent.every((packet) => version(packet) === 11));
  assert.equal(new SignalFrameBuffer().push(ws.sent[0])[0].metadata, 'offer');
  return { session, control };
}

function mockStream(v) {
  const raw = new Uint8Array(44);
  const view = wire(raw);
  view.setUint32(0, MAGIC.stream, true);
  view.setUint16(4, v, true);
  view.setUint16(6, 44, true);
  view.setUint32(8, MAGIC.av1, true);
  for (const [at, value] of [[12,640], [16,480], [20,60], [24,1], [28,20_000_000]]) view.setUint32(at,value,true);
  return raw;
}

test('模拟 Web v12 握手：配置锁定、兼容控制、文本、FCLP 下载、跨版本拒绝', async (t) => {
  const errors = [], caps = [], received = [], downloads = [], progress = [];
  const { session, control } = await mockBrowser(t, answer(paired, file), {
    onError: e => errors.push(e), onCapabilities: v => caps.push(v), onClipboard: v => received.push(v),
    onFile: value => downloads.push(value), onFileProgress: value => progress.push(value),
  });
  await assert.rejects(session.sendFile(testFile()), /尚未启用/);
  assert.equal(version(control.sent[0]), 12);
  assert.equal(wire(control.sent[0]).getUint32(24, true), 0xef);
  assert.equal(wire(control.sent[1]).getUint16(8, true), 15);
  assert.equal(wire(control.sent[1]).getUint32(12, true), 1);
  control.consume(new Uint8Array(new Uint32Array([MAGIC.codecSupport, 12 | (16 << 16), 3, MAGIC.av1,
    MAGIC.av1, 3, MAGIC.h265, 1, MAGIC.h264, 1]).buffer));
  assert.equal(session.sendTextCommit('早于 StreamReady'), false);
  control.consume(mockStream(12));
  await tick();
  assert.deepEqual(caps, [{ text: true, file: true }]);
  assert.equal(wire(control.sent[2]).getUint32(0, true), MAGIC.streamReady);
  assert.equal(wire(control.sent[3]).getUint32(0, true), MAGIC.clockSync);
  assert.equal(session.sendInput({ type: 1, value1: 24 }), true);
  assert.equal(session.sendClipboardText('本地'), true);
  assert.equal(session.sendTextCommit('远端😀'), true);
  assert.equal(wire(control.sent.at(-1)).getUint32(0, true), PAIRED_TEXT_MAGIC);
  assert.ok(control.sent.every((packet) => version(packet) === 12));
  control.consume(translateControlVersion(encodeClipboardText('对端'), 11, 12));
  const count = control.sent.length;
  control.consume(frame(1, 2, 2, 0, name('remote.bin')));
  control.consume(frame(2, 2, 2, 0, bytes(3, 4)));
  assert.equal(downloads.length, 0);
  control.consume(frame(3, 2, 2, 2));
  assert.equal(downloads.length, 1);
  assert.equal(downloads[0].name, 'remote.bin');
  assert.deepEqual(new Uint8Array(await downloads[0].blob.arrayBuffer()), bytes(3, 4));
  control.consume(frame(1, 3, 1, 0, name('cancel.bin')));
  control.consume(frame(4, 3, 1));
  assert.match(progress.at(-1), /远端已取消/);
  control.consume(frame(3, 3, 1, 1));
  assert.equal(downloads.length, 1);
  assert.equal(control.sent.length, count); // FCLP clipboard downloads do not send RFIL-style accepts or block ACKs.
  assert.deepEqual(received, ['对端']);
  control.consume(encodeClipboardText('跨版本'));
  await tick();
  assert.equal(errors.length, 1);
  assert.deepEqual(received, ['对端']);
});

test('模拟 Web v11 回退：标记缺失时不发送 TEXT、FCLP 或 v12 控制', async (t) => {
  const caps = [], received = [], errors = [];
  const { session, control } = await mockBrowser(t, answer(file), {
    onCapabilities: v => caps.push(v), onError: e => errors.push(e), onClipboard: v => received.push(v),
    onFileProgress: () => assert.fail('旧会话不可出现文件回调'),
  });
  assert.equal(version(control.sent[0]), 11);
  assert.equal(wire(control.sent[0]).getUint32(24, true), 0x0f);
  control.consume(mockStream(11));
  await tick();
  assert.deepEqual(caps, [{ text: false, file: false }]);
  assert.equal(session.sendTextCommit('旧端不发'), false);
  await assert.rejects(session.sendFile(testFile()), /尚未启用/);
  control.consume(frame(1, 2, 0, 0, name('unexpected.bin')));
  control.consume(encodeClipboardText('旧端剪贴板'));
  assert.equal(errors.length, 0);
  assert.deepEqual(received, ['旧端剪贴板']);
  assert.ok(control.sent.every((packet) => version(packet) === 11));
});

test('Web FCLP 上传等待原协议的同 ID 确认，拒收与超时不算成功', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const errors = [];
  const { session, control } = await mockBrowser(t, answer(paired, file), { onError: e => errors.push(e) });
  control.consume(mockStream(12));
  await tick();
  const start = control.sent.length;
  let settled = false;
  const transfer = session.sendFile(testFile(bytes(7, 8))).then(() => { settled = true; });
  await assert.rejects(session.sendFile(testFile()), /已有文件/);
  await tick();
  const packets = control.sent.slice(start);
  assert.ok(packets.every((packet) => version(packet) === 1 && wire(packet).getUint32(0, true) === FILE_MAGIC));
  const [begin, chunk, end] = packets.map(decodeFileMessage);
  assert.deepEqual(packets.map((packet) => decodeFileMessage(packet).kind), [1, 2, 3]);
  assert.equal(begin.id, 1);
  assert.deepEqual(chunk.payload, bytes(7, 8));
  assert.equal(end.offset, 2);
  control.consume(frame(5, begin.id + 1, 2, 2));
  control.consume(frame(5, begin.id, 2, 1));
  await tick();
  assert.equal(settled, false);
  control.consume(frame(5, begin.id, 2, 2));
  await transfer;
  assert.equal(settled, true);

  const nack = assert.rejects(session.sendFile(testFile()), /Host 未接受文件/);
  await tick();
  assert.equal(decodeFileMessage(control.sent.at(-1)).kind, 3);
  control.consume(frame(6, 2));
  await nack;

  const timeout = assert.rejects(session.sendFile(testFile()), /确认超时/);
  await tick();
  t.mock.timers.tick(120_000);
  await timeout;
  assert.equal(errors.length, 0);
});

test('停止时丢弃正在读取的上传和断线后来的帧', async (t) => {
  const downloads = [], progress = [], errors = [];
  const { session, control } = await mockBrowser(t, answer(paired, file), {
    onFile: value => downloads.push(value), onFileProgress: value => progress.push(value), onError: e => errors.push(e),
  });
  control.consume(mockStream(12));
  await tick();
  let finishRead;
  const read = new Promise((resolve) => { finishRead = resolve; });
  const local = { name: 'slow.bin', size: 1, slice: () => ({ arrayBuffer: () => read }) };
  const rejected = assert.rejects(session.sendFile(local), /取消或断开/);
  await tick();
  const count = control.sent.length;
  assert.equal(decodeFileMessage(control.sent.at(-1)).kind, 1);
  control.consume(frame(1, 9, 0, 0, name('old.bin')));
  const updates = progress.length;
  session.stop();
  control.consume(frame(3, 9));
  control.consume(frame(5, 1, 1, 1));
  finishRead(bytes(6).buffer);
  await rejected;
  assert.equal(progress.length, updates);
  assert.equal(downloads.length, 0);
  assert.equal(control.sent.length, count);
  assert.equal(errors.length, 0);
});

test('模拟 Web v12 无唯一 file 标记：纯文本可用，双向文件仍禁用', async (t) => {
  const caps = [], errors = [];
  const { session, control } = await mockBrowser(t, answer(paired, file, file), {
    onCapabilities: v => caps.push(v), onError: e => errors.push(e),
    onFileProgress: () => assert.fail('无文件位的会话不可出现文件回调'),
  });
  assert.equal(version(control.sent[0]), 12);
  assert.equal(wire(control.sent[0]).getUint32(24, true), 0x6f);
  control.consume(mockStream(12));
  await tick();
  assert.deepEqual(caps, [{ text: true, file: false }]);
  const count = control.sent.length;
  control.consume(frame(1, 2, 0, 0, name('disabled.bin')));
  await assert.rejects(session.sendFile(testFile()), /尚未启用/);
  assert.equal(control.sent.length, count);
  assert.equal(errors.length, 0);
  assert.equal(session.sendTextCommit('纯文本'), true);
});

function mockStatus(v, size = 24, micros = 1234) {
  const raw = new Uint8Array(size);
  const view = wire(raw);
  view.setUint32(0, MAGIC.streamStatus, true);
  view.setUint16(4, v, true);
  view.setUint16(6, size, true);
  view.setUint32(8, 12_000_000, true);
  view.setBigUint64(12, 14_000_000n, true);
  if (size === 24) view.setUint32(20, micros, true);
  return raw;
}

test('RMST 按真实长度读取耗时，拒绝错误版本、改头和截断', () => {
  assert.equal(decodeStreamStatus(mockStatus(11, 20)).encodeTimeUs, undefined);
  assert.equal(decodeStreamStatus(mockStatus(11)).encodeTimeUs, 1234);
  const invalid = mockStatus(11);
  wire(invalid).setUint16(6, 20, true);
  for (const bad of [invalid, mockStatus(11).slice(0, 20), mockStatus(11, 21), mockStatus(12)]) {
    assert.throws(() => decodeStreamStatus(bad));
  }
});

for (const v of [11, 12]) {
  test(`Web v${v} 首次 24 字节 RMST 不断线；按需订阅仅限明确配套版`, async (t) => {
    const received = [], errors = [];
    const { session, control } = await mockBrowser(t, v === 12 ? answer(paired) : answer(), {
      onStreamStatus: status => received.push(status), onError: error => errors.push(error),
    });
    session.setPerformanceVisible(true);
    control.consume(mockStream(v));
    await tick();
    const start = control.sent.length;
    control.consume(mockStatus(v, 20));
    await tick();
    assert.equal(control.sent.length, start);
    control.consume(mockStatus(v));
    control.consume(mockStatus(v));
    await tick();
    session.setPerformanceVisible(true);
    session.setPerformanceVisible(false);
    session.setPerformanceVisible(false);
    assert.deepEqual(errors, []);
    assert.deepEqual(received.map(s => s.encodeTimeUs), [undefined, 1234, 1234]);
    const sent = control.sent.slice(start).map(bytes => {
      assert.equal(version(bytes), 12);
      assert.equal(wire(bytes).getUint32(0, true), MAGIC.input);
      assert.equal(wire(bytes).getUint16(8, true), 16);
      return wire(bytes).getInt32(12, true);
    });
    assert.deepEqual(sent, v === 12 ? [1, 0] : []);
  });
}
