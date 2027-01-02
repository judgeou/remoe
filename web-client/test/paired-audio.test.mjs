import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { RemoeBrowserClient } from '../src/core/remoe-client.js';
import { MAGIC, SIGNAL_TYPE, SignalFrameBuffer, encodeSignal } from '../src/core/protocol.js';

const opus = { mimeType: 'audio/opus', clockRate: 48000, channels: 2 };
const channels = [
  { label: 'remoe-control', options: { ordered: true } },
  { label: 'remoe-video', options: { ordered: false, maxRetransmits: 0 } },
];
const instances = [];
let audio;
let socket;
let peer;
let createOfferGate;

class FakeTrack extends EventTarget {
  readyState = 'live';
  stop = vi.fn(() => { this.readyState = 'ended'; });
  constructor(kind) { super(); this.kind = kind; }
}

class FakeSocket {
  static OPEN = 1;
  static created = 0;
  readyState = FakeSocket.OPEN;
  send = vi.fn();
  close = vi.fn();
  constructor() { socket = this; FakeSocket.created++; }
  emit(type, value, metadata) { this.onmessage({ data: encodeSignal(type, value, metadata) }); }
}

class FakePeer {
  transceivers = [];
  channels = [];
  queuedTracks = [];
  close = vi.fn();
  constructor() { peer = this; }
  addTransceiver(kind, options) {
    const transceiver = { kind, mid: null, options, setCodecPreferences: vi.fn() };
    this.transceivers.push(transceiver);
    return transceiver;
  }
  createDataChannel(label, options) {
    const channel = { label, options, readyState: 'open', send: vi.fn(), close: vi.fn() };
    this.channels.push(channel);
    return channel;
  }
  async createOffer() {
    if (createOfferGate) await createOfferGate;
    return { type: 'offer', sdp: this.transceivers.map(({ kind, options }, index) =>
      `m=${kind} 9 UDP/TLS/RTP/SAVPF 111\r\na=mid:${index}\r\na=${options.direction}\r\n` +
      (kind === 'audio' ? 'a=rtpmap:111 opus/48000/2\r\n' : '')).join('') };
  }
  async setLocalDescription() { this.transceivers.forEach((entry, index) => { entry.mid = String(index); }); }
  setRemoteDescription = vi.fn(async () => {
    for (const track of this.queuedTracks) this.emitTrack(track);
  });
  emitTrack(track, transceiver = this.transceivers.find(({ kind }) => kind === track.kind)) {
    this.ontrack({ track, transceiver });
  }
}

function answer(audioSection = '', { paired = true } = {}) {
  return 'v=0\r\n' + (paired ? 'a=x-remoe-paired:12\r\na=x-remoe-file:FCLP\r\n' : '') +
    'm=video 9 UDP/TLS/RTP/SAVPF 96\r\na=mid:0\r\na=sendonly\r\n' + audioSection;
}

const accepted = 'm=audio 9 UDP/TLS/RTP/SAVPF 111\r\na=mid:1\r\na=sendonly\r\na=rtpmap:111 opus/48000/2\r\n' +
  'a=fmtp:111 maxaveragebitrate=96000\r\n';
const rejected = accepted.replace(' 9 ', ' 0 ').replace('a=sendonly', 'a=inactive');

async function open(settings = {}) {
  const onAudioState = vi.fn();
  const onError = vi.fn();
  const client = new RemoeBrowserClient({ websocket: 'wss://offline.invalid', stun: 'stun:offline.invalid' },
    settings, { onAudioState, onError });
  instances.push(client);
  const connecting = client.connect();
  socket.onmessage({ data: 'registered' });
  await connecting;
  const offer = new SignalFrameBuffer().push(socket.send.mock.calls[0][0])[0];
  expect(offer).toMatchObject({ type: SIGNAL_TYPE.description, metadata: 'offer' });
  return { client, onAudioState, onError, offer };
}

async function bootstrap(sdp, expectedVersion = 12, flags = 0xef, mask = 5) {
  peer.queuedTracks.unshift(new FakeTrack('video'));
  peer.onicecandidate({ candidate: null });
  const [control, video] = peer.channels;
  control.onopen();
  video.onopen();
  socket.emit(SIGNAL_TYPE.ready);
  socket.emit(SIGNAL_TYPE.acknowledged);
  expect(control.send).not.toHaveBeenCalled();
  socket.emit(SIGNAL_TYPE.description, sdp, 'answer');
  await vi.waitFor(() => expect(control.send).toHaveBeenCalledTimes(expectedVersion === 12 ? 2 : 1));
  const [frame] = control.send.mock.calls[0];
  const config = new DataView(frame.buffer, frame.byteOffset, frame.byteLength);
  expect(config.getUint32(0, true)).toBe(MAGIC.clientConfig);
  expect(config.getUint16(4, true)).toBe(expectedVersion);
  expect(config.getUint32(24, true)).toBe(expectedVersion === 12 ? flags : 0x0f);
  if (expectedVersion === 12) {
    const [report] = control.send.mock.calls[1];
    const view = new DataView(report.buffer, report.byteOffset, report.byteLength);
    expect(view.getUint32(0, true)).toBe(MAGIC.input);
    expect(view.getUint16(4, true)).toBe(12);
    expect(view.getUint16(8, true)).toBe(15);
    expect(view.getUint32(12, true)).toBe(mask);
  }
  expect(peer.channels).toMatchObject(channels);
  // Subsequent assertions concern post-handshake traffic, not the codec announcement.
  control.send.mockClear();
}

const marker = 'a=x-remoe-webcodecs:1\r\n';
const marked = () => answer().replace('m=video', marker + 'm=video');
function hevcBrowser() {
  vi.stubGlobal('RTCRtpReceiver', { getCapabilities: () => ({ codecs: [{ mimeType: 'video/H264' }] }) });
}

it('H.264 轨道与独立 HEVC 数据通道：仅新主机收到扩展位和解码掩码', async () => {
  hevcBrowser();
  await open();
  expect(peer.transceivers[0].setCodecPreferences).toHaveBeenCalledWith([{ mimeType: 'video/H264' }]);
  await bootstrap(marked(), 12, 0x8ef, 6);
});

it('手选 HEVC 只请求 HEVC，不允许旧主机悄悄切回 AVC', async () => {
  hevcBrowser();
  await open({videoCodec: 'h265'});
  await bootstrap(marked(), 12, 0x8ef, 2);
  const {onError} = await open({videoCodec:'h265'});
  socket.emit(SIGNAL_TYPE.description, answer(), 'answer');
  await vi.waitFor(() => expect(onError).toHaveBeenCalledWith(expect.objectContaining({message: expect.stringContaining('独立选码')})));
  expect(peer.channels[0].send).not.toHaveBeenCalled();
});

it('旧端、声明重复、错误版本和媒体层声明都不扩大解码掩码', async () => {
  hevcBrowser();
  for (const sdp of [answer(), marked()+marker, answer()+marker, marked().replace('webcodecs:1','webcodecs:2')]) {
    await open();
    await bootstrap(sdp,12,0xef,4);
  }
  await open();
  await bootstrap(marked().replace('paired:12','paired:11'),11);
});

it('检查阶段只报告最近采样的计数；一次 701 不等于 STUN 全失败', async () => {
  const { onError } = await open();
  const pairs = [20, 20, 21, 20, 20, 21, 21, 21].map(requestsSent => ({
    type: 'candidate-pair', requestsSent, responsesReceived: 0, remoteCandidateId: 'private-id',
  }));
  peer.getStats = vi.fn(async () => [...pairs, { type: 'transport', dtlsState: 'new' }]);
  peer.onicecandidateerror({ errorCode: 701, errorText: 'private-error' });
  peer.iceConnectionState = 'checking';
  peer.oniceconnectionstatechange();
  await Promise.resolve();
  peer.connectionState = 'failed';
  peer.onconnectionstatechange();
  peer.iceConnectionState = 'failed';
  peer.oniceconnectionstatechange();
  expect(onError).toHaveBeenCalledTimes(1);
  const text = onError.mock.calls[0][0].message;
  expect(text).toContain('8 对候选');
  expect(text).toContain('164 次检查，0 次应答');
  expect(text).toContain('701');
  expect(text).not.toMatch(/private|STUN 失败/);
});

it('未知统计不报零，已连通后的故障不复用旧检查结果', async () => {
  for (const connected of [false, true]) {
    const { onError } = await open();
    peer.getStats = async () => [{ type: 'candidate-pair', requestsSent: 7, responsesReceived: connected ? 0 : undefined }];
    peer.iceConnectionState = 'checking';
    peer.oniceconnectionstatechange();
    await Promise.resolve();
    if (connected) {
      peer.iceConnectionState = 'connected';
      peer.oniceconnectionstatechange();
    }
    peer.connectionState = 'failed';
    peer.onconnectionstatechange();
    const message = onError.mock.calls[0][0].message;
    expect(message).not.toContain('0 次应答');
    expect(message).toContain(connected ? '曾连通' : '应答未知');
  }
});

it('停止后延迟返回的统计不再触发采样或错误', async () => {
  const { client, onError } = await open();
  vi.useFakeTimers();
  try {
    peer.getStats = vi.fn(async () => []);
    peer.iceConnectionState = 'checking';
    peer.oniceconnectionstatechange();
    client.stop();
    await vi.advanceTimersByTimeAsync(3000);
    expect(peer.getStats).toHaveBeenCalledTimes(1);
    expect(onError).not.toHaveBeenCalled();
  } finally { vi.useRealTimers(); }
});

beforeEach(() => {
  FakeSocket.created = 0;
  socket = null;
  peer = null;
  createOfferGate = null;
  audio = { play: vi.fn().mockResolvedValue(undefined), pause: vi.fn(), srcObject: null, onerror: null };
  vi.stubGlobal('isSecureContext', true);
  vi.stubGlobal('WebSocket', FakeSocket);
  vi.stubGlobal('RTCPeerConnection', FakePeer);
  vi.stubGlobal('VideoDecoder', class { static async isConfigSupported() { return { supported: true }; } });
  vi.stubGlobal('RTCRtpReceiver', { getCapabilities: vi.fn((kind) => ({ codecs: kind === 'audio'
    ? [opus, { mimeType: 'audio/PCMU' }] : [{ mimeType: 'video/H264' }, { mimeType: 'video/AV1' }] })) });
  vi.stubGlobal('document', { createElement: vi.fn(() => audio) });
  vi.stubGlobal('MediaStream', class { constructor(tracks) { this.tracks = tracks; } });
});

afterEach(() => {
  instances.splice(0).forEach((client) => client.stop());
  vi.unstubAllGlobals();
});

describe('配套版 Web 只收声音', () => {
  it.each([undefined, false, 'true'])('未明确开启（%s）时不协商声音并回收意外音轨', async (receiveAudio) => {
    const { offer, onAudioState, onError } = await open({ receiveAudio });
    expect(peer.transceivers.map(({ kind }) => kind)).toEqual(['video']);
    expect(offer.value).not.toContain('m=audio');
    const unexpected = new FakeTrack('audio');
    peer.emitTrack(unexpected);
    expect(unexpected.stop).toHaveBeenCalledOnce();
    await bootstrap(answer('', { paired: false }), 11);
    expect(document.createElement).not.toHaveBeenCalled();
    expect(onAudioState).not.toHaveBeenCalled();
    expect(onError).not.toHaveBeenCalled();
  });

  it('确认后只创建 recvonly Opus；配套 answer 后才播放，继续发 v12 ClientConfig', async () => {
    const { offer, onAudioState, onError } = await open({ receiveAudio: true });
    const transceiver = peer.transceivers[1];
    expect(transceiver).toMatchObject({ kind: 'audio', options: { direction: 'recvonly' } });
    expect(transceiver.setCodecPreferences).toHaveBeenCalledWith([opus]);
    expect(offer.value).toContain('m=audio 9 UDP/TLS/RTP/SAVPF 111\r\na=mid:1\r\na=recvonly');
    expect(offer.value).toContain('a=fmtp:111 maxaveragebitrate=96000');
    const track = new FakeTrack('audio');
    peer.emitTrack(track);
    peer.emitTrack(track);
    expect(track.stop).not.toHaveBeenCalled();
    const duplicate = new FakeTrack('audio');
    peer.emitTrack(duplicate);
    expect(duplicate.stop).toHaveBeenCalledOnce();
    expect(audio.play).not.toHaveBeenCalled();
    await bootstrap(answer(accepted));
    expect(onAudioState.mock.calls).toEqual([['waiting'], ['playing']]);
    expect(audio.srcObject.tracks).toEqual([track]);
    expect(audio.play).toHaveBeenCalledOnce();
    expect(onError).not.toHaveBeenCalled();
  });

  it.each([
    ['主机拒绝（port 0）', rejected, true, 12],
    ['旧主机拒绝（port 0）', rejected, false, 11],
    ['答复未提供码率', accepted.replace('a=fmtp:111 maxaveragebitrate=96000\r\n', ''), false, 11],
    ['答复超过本次请求', accepted.replace('96000', '96001'), true, 12],
    ['非只发方向', accepted.replace('sendonly', 'sendrecv'), true, 12],
    ['答复未选中 Opus', accepted.replace('opus/48000/2', 'PCMU/8000'), true, 12],
  ])('%s时静音继续画面，不重新发 offer', async (_title, audioSection, paired, version) => {
    const { client, onAudioState, onError } = await open({ receiveAudio: true });
    const track = new FakeTrack('audio');
    peer.queuedTracks.push(track);
    await bootstrap(answer(audioSection, { paired }), version);
    expect(track.stop).toHaveBeenCalledOnce();
    expect(onAudioState.mock.calls).toEqual([['waiting'], ['rejected']]);
    client.resumeAudio();
    expect(document.createElement).not.toHaveBeenCalled();
    expect(onError).not.toHaveBeenCalled();
    const sent = socket.send.mock.calls.flatMap(([bytes]) => new SignalFrameBuffer().push(bytes));
    expect(sent.filter(({ type }) => type === SIGNAL_TYPE.description)).toHaveLength(1);
  });

  it('作者主机答复匹配所选码率时可播放，控制帧保持 v11', async () => {
    const { offer, onAudioState, onError } = await open({ receiveAudio: true, audioBitrateKbps: 128 });
    expect(offer.value).toContain('a=fmtp:111 maxaveragebitrate=128000');
    peer.queuedTracks.push(new FakeTrack('audio'));
    await bootstrap(answer(accepted.replace('96000', '128000'), { paired: false }), 11);
    expect(onAudioState.mock.calls).toEqual([['waiting'], ['playing']]);
    expect(onError).not.toHaveBeenCalled();
  });

  it('浏览器无 Opus 能力时只提交视频 offer', async () => {
    RTCRtpReceiver.getCapabilities.mockImplementation(kind => ({
      codecs: kind === 'audio' ? [] : [{ mimeType: 'video/H264' }, { mimeType: 'video/AV1' }],
    }));
    const { offer, onAudioState } = await open({ receiveAudio: true });
    expect(offer.value).not.toContain('m=audio');
    expect(onAudioState.mock.calls).toEqual([['unsupported']]);
    await bootstrap(answer());
  });

  it('只在点击播放时重新尝试受阻的播放，远端结束后不再重试', async () => {
    audio.play.mockRejectedValueOnce(new DOMException('模拟自动播放受阻', 'NotAllowedError'));
    const { client, onAudioState } = await open({ receiveAudio: true });
    await bootstrap(answer(accepted));
    const track = new FakeTrack('audio');
    peer.emitTrack(track);
    await vi.waitFor(() => expect(onAudioState).toHaveBeenLastCalledWith('blocked'));
    expect(audio.play).toHaveBeenCalledOnce();
    client.resumeAudio();
    await vi.waitFor(() => expect(onAudioState).toHaveBeenLastCalledWith('playing'));
    expect(audio.play).toHaveBeenCalledTimes(2);
    track.dispatchEvent(new Event('ended'));
    expect(onAudioState).toHaveBeenLastCalledWith('ended');
    expect(track.stop).toHaveBeenCalledOnce();
    expect(audio.pause).toHaveBeenCalledOnce();
    expect(audio.srcObject).toBeNull();
    client.resumeAudio();
    expect(audio.play).toHaveBeenCalledTimes(2);
  });

  it('断开清理播放资源，忽略迟到的播放结果，回收迟到音轨', async () => {
    let played;
    audio.play.mockImplementationOnce(() => new Promise((resolve) => { played = resolve; }));
    const { client, onAudioState } = await open({ receiveAudio: true });
    const track = new FakeTrack('audio');
    peer.queuedTracks.push(track);
    await bootstrap(answer(accepted));
    expect(audio.srcObject.tracks).toEqual([track]);
    client.stop();
    played();
    await Promise.resolve();
    const lateTrack = new FakeTrack('audio');
    peer.emitTrack(lateTrack);
    expect(lateTrack.stop).toHaveBeenCalledOnce();
    expect(onAudioState.mock.calls).toEqual([['waiting']]);
    expect(track.stop).toHaveBeenCalledOnce();
    expect(audio.pause).toHaveBeenCalledOnce();
    expect(audio.srcObject).toBeNull();
    expect(peer.close).toHaveBeenCalledOnce();
  });
});

describe('WebRTC 信令接管关闭', () => {
  it('bootstrap 完成后仍报告接管、清理会话且没有重新注册', async () => {
    const { onError } = await open({ receiveAudio: true });
    const track = new FakeTrack('audio');
    peer.queuedTracks.push(track);
    await bootstrap(answer(accepted));
    socket.onclose({ code: 4001, reason: 'Replaced by a newer connection' });
    expect(onError).toHaveBeenCalledExactlyOnceWith(new Error('当前连接已被同账号的新连接接管，不会自动重连。'));
    expect(peer.close).toHaveBeenCalledOnce();
    expect(track.stop).toHaveBeenCalledOnce();
    expect(audio.srcObject).toBeNull();
    expect(FakeSocket.created).toBe(1);
  });

  it('在邀请注册前使用接管提示拒绝连接，不创建新会话', async () => {
    const onError = vi.fn();
    const client = new RemoeBrowserClient({ websocket: 'wss://offline.invalid' }, {}, { onError });
    instances.push(client);
    const connecting = client.connect();
    socket.onclose({ code: 4001, reason: 'Replaced by a newer connection' });
    await expect(connecting).rejects.toThrow('已被同账号的新连接接管');
    expect(onError).not.toHaveBeenCalled();
    expect(FakeSocket.created).toBe(1);
  });

  it('握手完成后的普通 4001 关闭不被识别成接管', async () => {
    const { onError } = await open();
    await bootstrap(answer());
    socket.onclose({ code: 4001, reason: 'Host disconnected' });
    expect(onError).not.toHaveBeenCalled();
    expect(peer.close).not.toHaveBeenCalled();
  });

  it('接管后的迟到 SDP 错误不覆盖接管提示', async () => {
    let failOffer;
    createOfferGate = new Promise((_, reject) => { failOffer = reject; });
    const onError = vi.fn();
    const client = new RemoeBrowserClient({ websocket: 'wss://offline.invalid' }, {}, { onError });
    instances.push(client);
    const connecting = client.connect();
    socket.onmessage({ data: 'registered' });
    await vi.waitFor(() => expect(peer).toBeInstanceOf(FakePeer));
    socket.onclose({ code: 4001, reason: 'Replaced by a newer connection' });
    failOffer(new DOMException('模拟关闭中的 RTC', 'InvalidStateError'));
    await expect(connecting).resolves.toBeUndefined();
    expect(onError).toHaveBeenCalledExactlyOnceWith(new Error('当前连接已被同账号的新连接接管，不会自动重连。'));
    expect(socket.send).not.toHaveBeenCalled();
    expect(FakeSocket.created).toBe(1);
  });
});
