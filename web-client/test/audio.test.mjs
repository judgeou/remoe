import { test, expect, vi } from 'vitest';
import { RemoteAudioPlayer } from '../src/core/audio.js';
import { RemoeBrowserClient } from '../src/core/remoe-client.js';
import { SignalFrameBuffer, encodeSignal, SIGNAL_TYPE } from '../src/core/protocol.js';
function fixture() {
  const handlers = new Map();
  const target = {
    addEventListener: (name, fn) => handlers.set(name, fn),
    removeEventListener: (name) => handlers.delete(name),
  };
  const audio = { play: vi.fn().mockResolvedValue(undefined), pause: vi.fn(), srcObject: null };
  vi.stubGlobal('MediaStream', class { constructor(tracks) { this.tracks = tracks; } });
  const blocked = vi.fn();
  const player = new RemoteAudioPlayer(blocked, target, audio);
  return { player, handlers, audio, blocked };
}
test('attaches Opus WebRTC audio independently and cleans resources on stop', async () => {
  const { player, handlers, audio } = fixture();
  const track = { kind: 'audio', stop: vi.fn() };
  player.attach({ kind: 'video' }); expect(audio.srcObject).toBe(null);
  player.attach(track); await Promise.resolve();
  expect(audio.srcObject.tracks).toEqual([track]);
  expect(audio.play).toHaveBeenCalledTimes(1);
  player.attach(track); expect(audio.play).toHaveBeenCalledTimes(1);
  player.stop(); player.stop();
  expect(track.stop).toHaveBeenCalledTimes(1);
  expect(audio.pause).toHaveBeenCalledTimes(1);
  expect(audio.srcObject).toBe(null); expect(handlers.size).toBe(0);
  expect(await player.play()).toBe(false);
  vi.unstubAllGlobals();
});
test('autoplay denial is nonfatal and retries on a user gesture', async () => {
  const { player, handlers, audio, blocked } = fixture();
  audio.play.mockRejectedValueOnce(new Error('NotAllowedError'));
  player.attach({ kind: 'audio', stop: vi.fn() });
  await Promise.resolve(); await Promise.resolve();
  expect(blocked).toHaveBeenCalledTimes(1);
  handlers.get('pointerdown')(); await Promise.resolve();
  expect(audio.play).toHaveBeenCalledTimes(2);
  player.stop(); vi.unstubAllGlobals();
});
test.each([
  ['not selected', false, true, true, 'rejected', [], false],
  ['no local Opus', true, false, false, 'rejected', ['unsupported'], false],
  ['offer unexpectedly lacks Opus', true, true, false, 'rejected', ['waiting', 'rejected'], false],
  ['browser rejects the local audio offer', true, true, true, 'local-error', ['waiting', 'rejected'], false],
  ['older host rejected the track', true, true, true, 'rejected', ['waiting', 'rejected'], false],
  ['answer above the requested Opus bitrate', true, true, true, 'oversized', ['waiting', 'rejected'], false],
  ['selected Opus', true, true, true, 'accepted', ['waiting', 'playing'], true],
])('%s gates the audio offer and playback without stopping the session', async (_name, receiveAudio, supported,
  offerHasOpus, result, audioStates, accepts) => {
  const video = 'v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\na=mid:video\r\n';
  const opus = 'm=audio 9 UDP/TLS/RTP/SAVPF 111\r\na=mid:audio\r\na=rtpmap:111 opus/48000/2\r\n';
  const track = Object.assign(new EventTarget(), { kind: 'audio', readyState: 'live', stop: vi.fn() });
  const device = { play: vi.fn().mockResolvedValue(), pause: vi.fn(), srcObject: null };
  const document = { createElement: vi.fn(() => device), addEventListener() {}, removeEventListener() {} };
  const onAudioState = vi.fn(), onError = vi.fn();
  let socket, peer;
  vi.stubGlobal('document', document);
  vi.stubGlobal('isSecureContext', true);
  vi.stubGlobal('VideoDecoder', class { static async isConfigSupported() { return { supported: true }; } });
  vi.stubGlobal('MediaStream', class { constructor(tracks) { this.tracks = tracks; } });
  vi.stubGlobal('WebSocket', class {
    static OPEN = 1;
    readyState = 1;
    constructor() { socket = this; }
    send = vi.fn();
    close() {}
  });
  vi.stubGlobal('RTCRtpReceiver', { getCapabilities: (kind) => ({
    codecs: kind === 'video' ? [{ mimeType: 'video/H264' }] : supported ? [{ mimeType: 'audio/opus' }] : [],
  }) });
  vi.stubGlobal('RTCPeerConnection', class {
    constructor() { peer = this; this.addTransceiver = vi.fn(this.addTransceiver); }
    addTransceiver(kind) {
      const transceiver = { mid: kind, setCodecPreferences() {}, stopped: false,
        stop: vi.fn(() => { transceiver.stopped = true; }) };
      if (kind === 'audio') this.audio = transceiver;
      return transceiver;
    }
    createDataChannel() { return { close() {} }; }
    async createOffer() {
      let sdp = video;
      if (this.audio && !this.audio.stopped) {
        sdp += (offerHasOpus ? opus : opus.replace('opus/48000/2', 'PCMU/8000')) + 'a=recvonly\r\n';
      }
      return { type: 'offer', sdp };
    }
    setLocalDescription = vi.fn(async (offer) => {
      if (result === 'local-error' && offer.sdp.includes('m=audio')) throw new Error('Local SDP rejected');
      this.offer = offer.sdp;
    });
    setRemoteDescription = vi.fn(async () => { this.ontrack({ track, transceiver: this.audio }); });
    close = vi.fn();
  });
  const client = new RemoeBrowserClient({ websocket: 'mock:', stun: 'mock:' },
    { receiveAudio, audioBitrateKbps: receiveAudio ? 192 : 2 }, { onAudioState, onError });
  try {
    const connection = client.connect();
    socket.onmessage({ data: 'registered' });
    await connection;
    const requested = receiveAudio && supported;
    const offered = requested && offerHasOpus && result !== 'local-error';
    if (requested) expect(peer.addTransceiver).toHaveBeenCalledWith('audio', { direction: 'recvonly' });
    else expect(peer.addTransceiver).not.toHaveBeenCalledWith('audio', expect.anything());
    if (offered) expect(peer.offer).toContain('maxaveragebitrate=192000');
    else expect(peer.offer).not.toContain('m=audio');
    if (requested && !offered) expect(peer.audio.stop).toHaveBeenCalledOnce();
    expect(peer.setLocalDescription).toHaveBeenCalledTimes(result === 'local-error' ? 2 : 1);
    expect(socket.send).toHaveBeenCalledOnce();
    expect(new SignalFrameBuffer().push(socket.send.mock.calls[0][0])).toMatchObject([
      { type: SIGNAL_TYPE.description, metadata: 'offer', value: peer.offer },
    ]);
    expect(document.createElement).not.toHaveBeenCalled();
    const answer = video + (accepts || result === 'oversized' ? opus + 'a=sendonly\r\na=fmtp:111 maxaveragebitrate=' +
      (result === 'oversized' ? '192001' : '192000') + '\r\n'
      : offered ? opus.replace('m=audio 9', 'm=audio 0') + 'a=inactive\r\n' : '');
    socket.onmessage({ data: encodeSignal(SIGNAL_TYPE.description, answer, 'answer') });
    await vi.waitFor(() => {
      expect(peer.setRemoteDescription).toHaveBeenCalledWith({ type: 'answer', sdp: answer });
      expect(onAudioState.mock.calls).toEqual(audioStates.map((state) => [state]));
    });
    expect(onError).not.toHaveBeenCalled();
    expect(peer.close).not.toHaveBeenCalled();
    expect(document.createElement).toHaveBeenCalledTimes(accepts ? 1 : 0);
    expect(device.play).toHaveBeenCalledTimes(accepts ? 1 : 0);
    expect(track.stop).toHaveBeenCalledTimes(accepts ? 0 : 1);
    if (accepts) expect(device.srcObject.tracks).toEqual([track]);
    client.stop(); client.stop();
    expect(track.stop).toHaveBeenCalledOnce();
    expect(device.pause).toHaveBeenCalledTimes(accepts ? 1 : 0);
    expect(device.srcObject).toBeNull();
  } finally {
    client.stop();
    vi.unstubAllGlobals();
  }
});

test('late autoplay rejection after stop does not change session status', async () => {
  const { player, audio, blocked } = fixture();
  let reject;
  audio.play.mockReturnValue(new Promise((_r, r) => { reject = r; }));
  player.attach({ kind: 'audio', stop: vi.fn() }); player.stop(); reject(new Error('stopped'));
  await Promise.resolve(); expect(blocked).not.toHaveBeenCalled();
  vi.unstubAllGlobals();
});
