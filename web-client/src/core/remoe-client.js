import { IceDiagnostics, watchPath } from './ice-diagnostics.js';
import {
  FRAME_FLAG_KEY,
  SIGNAL_TYPE,
  SignalFrameBuffer,
  VideoDecodeGate,
  VideoFrameAssembler,
  CODEC_BITS,
  CODEC_SELECTION,
  CHANNEL_CODEC,
  encodeVideoCodecs,
  decodeCodecSupport,
  MAGIC,
  PROTOCOL_VERSION,
  decodeClipboardText,
  decodeClockSyncResponse,
  decodeCursorState,
  decodeStreamHeader,
  decodeStreamStatus,
  encodeClientConfig,
  encodeClockSyncRequest,
  encodeKeyFrameRequest,
  encodeInputEvent,
  encodeTelemetryRequest,
  encodeClipboardText,
  encodeSignal,
  encodeStreamReady,
} from './protocol.js';
import { planVideoOffer, decoderConfig, streamLabel } from './video-codecs.js';
import { PAIRED_VERSION, PAIRED_TEXT, PAIRED_FILE, encodePairedTextCommit, pairedAnswerCapabilities, translateControlVersion } from './paired-control.js';
import { FILE_MAGIC, FileClipboardReceiver, decodeFileMessage, sendClipboardFile } from './file-clipboard.js';
import { PairedAudioPlayer, acceptsPairedAudio, offerPairedAudio } from './paired-audio.js';
import { DEFAULT_OPUS_BITRATE_KBPS, validateOpusBitrate, withOpusBitrate, opusBitrateFromSdp } from './opus-sdp.js';

const registrationErrors = Object.freeze({
  'error:invite-not-found': '邀请不存在、已经过期，或 Host 不在线',
  'error:invite-in-use': '这个邀请已经有 Client 在使用',
  'error:service-unavailable': '信令服务器当前不可用',
});

function toBytes(value) {
  if (value instanceof ArrayBuffer) return new Uint8Array(value);
  if (ArrayBuffer.isView(value)) return new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
  throw new TypeError('预期收到二进制消息');
}

export function parseInvite(input, pageLocation = globalThis.location) {
  const trimmed = input.trim();
  let url;
  if (trimmed) {
    url = new URL(trimmed);
    if (url.protocol === 'https:' || url.protocol === 'http:') {
      url.protocol = url.protocol === 'https:' ? 'wss:' : 'ws:';
      url.pathname = '/signal';
      url.search = '';
    }
  } else {
    url = new URL(pageLocation.href);
    url.protocol = url.protocol === 'https:' ? 'wss:' : 'ws:';
    url.pathname = '/signal';
    url.search = '';
  }
  if (url.protocol !== 'wss:' && url.protocol !== 'ws:') {
    throw new Error('邀请必须是 ws(s):// 或 http(s):// URL');
  }
  const session = url.hash.slice(1);
  if (!/^[A-Za-z0-9_-]{8,64}$/.test(session)) {
    throw new Error("邀请 URL 缺少有效的 '#session'");
  }
  url.hash = '';
  const websocket = new URL(url);
  websocket.searchParams.set('session', session);
  websocket.searchParams.set('role', 'client');
  return {
    websocket: websocket.href,
    stun: `stun:${url.hostname}:3478`,
    session,
  };
}

export class RemoeBrowserClient {
  #invite;
  #settings;
  #events;
  #websocket = null;
  #peer = null;
  #ice = new IceDiagnostics();
  #control = null;
  #video = null;
  #remoteTrack = null;
  #audioBitrateKbps = null;
  #audioTransceiver = null;
  #audioPlayer = null;
  #streamHeader = null;
  #decoder = null;
  #decoderConfig = null;
  #assembler = new VideoFrameAssembler();
  #decodeGate = new VideoDecodeGate();
  #firstFrameNotified = false;
  #decodeReceiveTimes = new Map();
  #statsStartedAt = 0;
  #statsBytes = 0;
  #statsFrames = 0;
  #statsLossEvents = 0;
  #statsDecodeMs = 0;
  #statsReceiveToPresentMs = 0;
  #statsCaptureToReceiveMs = 0;
  #statsEndToEndMs = 0;
  #statsPresentedFrames = 0;
  #statsCaptureTimingFrames = 0;
  #statsEndToEndFrames = 0;
  #clockTimer = 0;
  #clockSequence = 0;
  #clockPending = new Map();
  #clockSamples = [];
  #hostMinusClientUs = null;
  #signalBuffer = new SignalFrameBuffer();
  #pendingCandidates = [];
  #remoteDescription = false;
  #descriptionSeen = false;
  #controlVersion = PROTOCOL_VERSION;
  #videoMask = 0;
  #channelMask = 0;
  #announcedCodec = null;
  #extensions = 0;
  #fileReceiver = new FileClipboardReceiver();
  #fileSequence = 0;
  #fileAck = null;
  #fileReceiveStarted = 0;
  #fileProgressAt = 0;
  #textSequence = 0;
  #controlOpen = false;
  #videoTrackReady = false;
  #videoDataOpen = false;
  #gatheringComplete = false;
  #remoteReady = false;
  #ackSent = false;
  #remoteAcknowledged = false;
  #bootstrapComplete = false;
  #streamStarted = false;
  #stopped = false;
  #inputSequence = 0;
  #inputReady = false;
  #showEncoding = false;
  #stopPath = null;
  #extendedStatus = false;
  #encodingSubscribed = false;
  #clipboardSequence = 0;
  #lastKeyFrameRequest = Number.NEGATIVE_INFINITY;

  /**
   * @param {object} invite
   * @param {object} settings
   * @param {object} events
   */
  constructor(invite, settings, events = {}) {
    if (settings.receiveAudio === true) {
      const bitrate = settings.audioBitrateKbps ?? DEFAULT_OPUS_BITRATE_KBPS;
      validateOpusBitrate(bitrate);
      this.#audioBitrateKbps = bitrate;
    }
    this.#invite = invite;
    this.#settings = settings;
    this.#events = events;
  }

  async connect() {
    if (!globalThis.isSecureContext && globalThis.location?.hostname !== 'localhost') {
      throw new Error('网页客户端必须运行在 HTTPS 安全上下文中');
    }
    if (!('RTCPeerConnection' in globalThis)) throw new Error('浏览器不支持 WebRTC');
    if (!('VideoDecoder' in globalThis)) throw new Error('浏览器不支持 WebCodecs VideoDecoder');
    this.#status('正在注册邀请…');
    try {
      await this.#connectWebSocket();
      if (this.#stopped) return;
      const video = await planVideoOffer(this.#settings.videoCodec, this.#settings.fps);
      if (this.#stopped) return;
      this.#createPeerConnection(video);
      this.#status('正在交换 SDP/ICE…');
      let offer;
      try {
        offer = await this.#peer.createOffer();
        if (this.#stopped) return;
        if (this.#audioTransceiver && this.#audioBitrateKbps !== null) {
          offer = { type: offer.type, sdp: withOpusBitrate(offer.sdp, this.#audioBitrateKbps) };
        }
        await this.#peer.setLocalDescription(offer);
      } catch (error) {
        if (this.#stopped || !this.#audioTransceiver) throw error;
        // Retry without the optional track if this browser cannot offer Opus.
        this.#audioTransceiver.stop();
        this.#audioTransceiver = null;
        this.#audioPlayer?.settle(false);
        this.#audioPlayer = null;
        offer = await this.#peer.createOffer();
        if (this.#stopped) return;
        await this.#peer.setLocalDescription(offer);
      }
      if (this.#stopped) return;
      this.#sendSignal(SIGNAL_TYPE.description, offer.sdp, offer.type);
    } catch (error) {
      // An in-flight SDP operation can reject after being stopped on replacement.
      if (!this.#stopped) throw error;
    }
  }

  stop() {
    if (this.#stopped) return;
    this.#stopped = true;
    this.#ice.stop();
    this.#stopPath?.();
    this.#stopPath = null;
    this.#audioPlayer?.stop();
    this.#audioPlayer = null;
    this.#audioTransceiver = null;
    this.#fileReceiver.reset();
    this.#fileAck?.reject(new Error('文件传输已断开'));
    this.#fileAck = null;
    if (this.#clockTimer) clearInterval(this.#clockTimer);
    try { this.#decoder?.close(); } catch { /* already closed */ }
    try { this.#control?.close(); } catch { /* already closed */ }
    try { this.#video?.close(); } catch { /* already closed */ }
    try { this.#peer?.close(); } catch { /* already closed */ }
    try { this.#websocket?.close(1000, 'Client stopped'); } catch { /* already closed */ }
    this.#status('已停止');
  }

  resumeAudio() { this.#audioPlayer?.resume(); }

  setPerformanceVisible(visible) {
    this.#showEncoding = visible === true;
    this.#syncPath();
    this.#syncEncoding();
  }

  #syncPath() {
    if (!this.#showEncoding || this.#stopped) {
      this.#stopPath?.();
      this.#stopPath = null;
    } else if (this.#streamHeader && this.#events.onPath && !this.#stopPath) {
      this.#stopPath = watchPath(this.#peer, this.#events.onPath);
    }
  }

  #syncEncoding() {
    if (!this.#extendedStatus || this.#controlVersion !== PAIRED_VERSION || this.#stopped ||
        !this.#inputReady || this.#control?.readyState !== 'open' ||
        this.#showEncoding === this.#encodingSubscribed) return;
    this.#sendControl(encodeTelemetryRequest(this.#showEncoding, this.#inputSequence++));
    this.#encodingSubscribed = this.#showEncoding;
  }

  sendInput(event) {
    if (!this.#inputReady || this.#control?.readyState !== 'open') return false;
    this.#sendControl(encodeInputEvent({ ...event, sequence: this.#inputSequence++ }));
    return true;
  }

  sendClipboardText(text) {
    if (!this.#inputReady || this.#control?.readyState !== 'open') return false;
    this.#sendControl(encodeClipboardText(text, this.#clipboardSequence++));
    return true;
  }

  sendTextCommit(text) {
    if (!this.#inputReady || this.#control?.readyState !== 'open' || !(this.#extensions & PAIRED_TEXT)) return false;
    const message = encodePairedTextCommit(text, this.#textSequence);
    this.#sendControl(message);
    this.#textSequence++;
    return true;
  }

  async sendFile(file, onProgress = (_percent) => {}) {
    const channel = this.#control;
    if (this.#stopped || !this.#inputReady || !(this.#extensions & PAIRED_FILE) || channel?.readyState !== 'open') {
      throw new Error('此会话尚未启用文件互传');
    }
    if (this.#fileAck) throw new Error('已有文件正在发送');
    const id = this.#fileSequence = (this.#fileSequence + 1) >>> 0 || 1;
    const pending = { id, size: file.size, awaiting: false, resolve: () => {}, reject: (_error) => {} };
    const confirmed = new Promise((resolve, reject) => {
      pending.resolve = () => resolve(undefined);
      pending.reject = reject;
    });
    // Disconnect can reject before the final chunk has been queued.
    confirmed.catch(() => {});
    this.#fileAck = pending;
    const active = () => !this.#stopped && this.#control === channel && this.#fileAck === pending;
    let timer;
    try {
      await sendClipboardFile(channel, file, id, (percent) => {
        if (active()) onProgress(percent);
      }, active);
      pending.awaiting = true;
      timer = setTimeout(() => pending.reject(new Error('Host 文件接收确认超时')), 120_000);
      await confirmed;
    } finally {
      clearTimeout(timer);
      if (this.#fileAck === pending) this.#fileAck = null;
    }
  }

  #sendControl(bytes) {
    this.#control.send(translateControlVersion(bytes, PROTOCOL_VERSION, this.#controlVersion));
  }

  async #connectWebSocket() {
    await new Promise((resolve, reject) => {
      let settled = false;
      const fail = (error) => {
        if (!settled) {
          settled = true;
          reject(error instanceof Error ? error : new Error(String(error)));
        } else this.#fail(error);
      };
      const socket = new WebSocket(this.#invite.websocket);
      this.#websocket = socket;
      socket.binaryType = 'arraybuffer';
      socket.onmessage = (event) => {
        if (typeof event.data === 'string') {
          if (event.data === 'registered' && !settled) {
            settled = true;
            resolve();
          } else if (registrationErrors[event.data]) fail(new Error(registrationErrors[event.data]));
          else if (event.data !== 'registered') fail(new Error('信令服务器返回了未知响应'));
          return;
        }
        if (!settled) return fail(new Error('信令服务器未先确认邀请注册'));
        this.#handleSignalBytes(event.data).catch((error) => this.#fail(error));
      };
      socket.onerror = () => fail(new Error('无法连接 WSS 信令服务器'));
      socket.onclose = (event) => {
        if (this.#stopped) {
          if (!settled) { settled = true; resolve(); }
          return;
        }
        if (event.code === 4001 && event.reason === 'Replaced by a newer connection') {
          fail(new Error('当前连接已被同账号的新连接接管，不会自动重连。'));
        } else if (!this.#bootstrapComplete) {
          fail(new Error(event.reason || 'WebSocket 在 WebRTC 握手完成前关闭'));
        }
      };
    });
  }

  #createPeerConnection(video) {
    const peer = new RTCPeerConnection({
      iceServers: [{ urls: this.#invite.stun }],
      bundlePolicy: 'max-bundle',
    });
    this.#peer = peer;
    peer.onicecandidate = ({ candidate }) => {
      if (candidate) this.#sendSignal(SIGNAL_TYPE.candidate, candidate.candidate, candidate.sdpMid ?? '0');
      else {
        this.#gatheringComplete = true;
        this.#maybeAcknowledge();
      }
    };
    peer.onicecandidateerror = ({ errorCode }) => this.#ice.candidateError(errorCode);
    peer.oniceconnectionstatechange = () => {
      if (this.#stopped) return;
      this.#ice.stateChanged(peer);
      this.#events.onIceState?.(peer.iceConnectionState);
      if (peer.iceConnectionState === 'failed') this.#fail(this.#ice.failure());
    };
    peer.onconnectionstatechange = () => {
      if (peer.connectionState === 'failed') this.#fail(this.#ice.failure());
    };
    peer.ontrack = (event) => this.#attachRemoteTrack(event);

    const transceiver = peer.addTransceiver('video', { direction: 'recvonly' });
    if (!transceiver.setCodecPreferences) throw new Error('浏览器不支持选择视频编码，请更新浏览器');
    transceiver.setCodecPreferences(video.codecs);
    this.#videoMask = video.mask;
    this.#channelMask = video.channelMask ?? 0;

    if (this.#audioBitrateKbps !== null) {
      this.#audioTransceiver = offerPairedAudio(peer);
      if (this.#audioTransceiver) {
        this.#audioPlayer = new PairedAudioPlayer((state) => this.#events.onAudioState?.(state));
        this.#events.onAudioState?.('waiting');
      } else this.#events.onAudioState?.('unsupported');
    }

    this.#control = peer.createDataChannel('remoe-control', { ordered: true });
    this.#control.binaryType = 'arraybuffer';
    this.#control.onopen = () => {
      this.#controlOpen = true;
      this.#sendSignal(SIGNAL_TYPE.ready);
      this.#maybeAcknowledge();
    };
    this.#control.onmessage = (event) => this.#handleControl(event.data).catch((error) => this.#fail(error));
    this.#control.onerror = () => this.#fail(new Error('控制 DataChannel 出错'));
    this.#control.onclose = () => {
      if (!this.#stopped) this.#fail(new Error('控制 DataChannel 已关闭'));
    };

    this.#video = peer.createDataChannel('remoe-video', {
      ordered: false,
      maxRetransmits: 0,
    });
    this.#video.binaryType = 'arraybuffer';
    this.#video.onopen = () => {
      this.#videoDataOpen = true;
      this.#maybeStartStream();
    };
    this.#video.onmessage = (event) => this.#handleVideo(event.data);
    this.#video.onerror = () => this.#fail(new Error('低延迟视频 DataChannel 出错'));
    this.#video.onclose = () => {
      if (!this.#stopped) this.#fail(new Error('低延迟视频 DataChannel 已关闭'));
    };
  }

  async #handleSignalBytes(value) {
    for (const frame of this.#signalBuffer.push(toBytes(value))) {
      if (frame.type === SIGNAL_TYPE.description) {
        if (this.#descriptionSeen) throw new Error('Host 发来了多个 SDP description');
        this.#descriptionSeen = true;
        const capabilities = pairedAnswerCapabilities(frame.metadata, frame.value);
        await this.#peer.setRemoteDescription({ type: frame.metadata, sdp: frame.value });
        if (this.#stopped) return;
        if (this.#audioPlayer && this.#audioBitrateKbps !== null) {
          const bitrate = opusBitrateFromSdp(frame.value);
          this.#audioPlayer.settle(frame.metadata === 'answer' && bitrate !== null &&
            bitrate <= this.#audioBitrateKbps * 1000 && acceptsPairedAudio(frame.value, this.#audioTransceiver.mid));
        }
        this.#controlVersion = capabilities.version;
        this.#extensions = capabilities.extensions & ~CHANNEL_CODEC;
        if (this.#channelMask && (capabilities.extensions & CHANNEL_CODEC)) {
          this.#videoMask = this.#channelMask;
          this.#extensions |= CHANNEL_CODEC;
        } else if (!this.#videoMask) {
          throw new Error('浏览器仅能通过 WebCodecs 接收 H.265，但主机未声明支持数据通道独立选码。请改选自动或 H.264。');
        }
        this.#remoteDescription = true;
        this.#maybeStartStream();
        for (const candidate of this.#pendingCandidates) await this.#peer.addIceCandidate(candidate);
        this.#pendingCandidates = [];
      } else if (frame.type === SIGNAL_TYPE.candidate) {
        const candidate = { candidate: frame.value, sdpMid: frame.metadata || '0' };
        if (this.#remoteDescription) await this.#peer.addIceCandidate(candidate);
        else this.#pendingCandidates.push(candidate);
      } else if (frame.type === SIGNAL_TYPE.ready) {
        this.#remoteReady = true;
        this.#maybeAcknowledge();
      } else if (frame.type === SIGNAL_TYPE.acknowledged) {
        this.#remoteAcknowledged = true;
        this.#maybeFinishBootstrap();
      }
    }
  }

  #maybeAcknowledge() {
    if (!this.#ackSent && this.#controlOpen && this.#gatheringComplete && this.#remoteReady) {
      this.#ackSent = true;
      this.#sendSignal(SIGNAL_TYPE.acknowledged);
      this.#maybeFinishBootstrap();
    }
  }

  #maybeFinishBootstrap() {
    if (this.#bootstrapComplete || !this.#controlOpen || !this.#ackSent || !this.#remoteAcknowledged) return;
    this.#bootstrapComplete = true;
    this.#status('WebRTC 已连接，正在请求视频…');
    this.#maybeStartStream();
  }

  #maybeStartStream() {
    if (this.#stopped || !this.#remoteDescription || !this.#bootstrapComplete ||
        !this.#videoTrackReady || !this.#videoDataOpen || this.#streamStarted) return;
    this.#streamStarted = true;
    // Bit 5 has a different meaning on some unmarked v11 hosts. Only opt in after
    // the paired SDP answer; the SDP itself already limits legacy codec selection.
    const reportCodecs = this.#controlVersion === PAIRED_VERSION;
    this.#control.send(encodeClientConfig(this.#settings, {
      version: this.#controlVersion, flags: 0x0f | this.#extensions | (reportCodecs ? CODEC_SELECTION : 0),
    }));
    if (reportCodecs) this.#sendControl(encodeVideoCodecs(this.#videoMask, this.#inputSequence++));
  }

  #attachRemoteTrack(event) {
    if (event.track.kind === 'audio') {
      if (this.#audioPlayer && event.transceiver === this.#audioTransceiver) this.#audioPlayer.attach(event.track);
      else event.track.stop();
      return;
    }
    if (event.track.kind !== 'video') return;
    if (this.#remoteTrack && this.#remoteTrack !== event.track) {
      this.#fail(new Error('Host 发来了多个视频 Track'));
      return;
    }
    this.#remoteTrack = event.track;
    event.track.onended = () => {
      if (!this.#stopped) this.#fail(new Error('远端视频 Track 已结束'));
    };
    this.#videoTrackReady = true;
    this.#maybeStartStream();
  }

  #handleFile(bytes) {
    try {
      const h = decodeFileMessage(bytes);
      if (h.kind === 5 || h.kind === 6) {
        const pending = this.#fileAck;
        if (pending?.awaiting && pending.id === h.id && pending.size === h.size &&
            h.offset === h.size && !h.payload.length) {
          pending.awaiting = false;
          if (h.kind === 5) pending.resolve();
          else pending.reject(new Error('Host 未接受文件：剪贴板已更改、桌面不可用或缓存限额已满'));
        }
        return;
      }
      const result = this.#fileReceiver.receive(bytes);
      const now = performance.now();
      if (h.kind === 1) { this.#fileReceiveStarted = now; this.#fileProgressAt = 0; }
      const elapsed = Math.max(1, now - this.#fileReceiveStarted);
      const received = h.offset + (h.kind === 2 ? h.payload.length : 0);
      const speed = received / 1048576 / (elapsed / 1000);
      if (h.kind !== 2 || now - this.#fileProgressAt >= 100) {
        this.#fileProgressAt = now;
        this.#events.onFileProgress?.(h.kind === 4 ? '远端已取消文件传输' :
          h.kind === 3 ? '文件接收完成' :
          '正在接收 ' + (h.size ? Math.round(received / h.size * 100) : 0) + '% · ' + speed.toFixed(2) + ' MiB/s');
      }
      if (result && !this.#stopped) this.#events.onFile?.({ ...result, speedMiBs: speed });
    } catch (error) {
      this.#fileReceiver.reset();
      if (!this.#stopped) this.#events.onFileProgress?.(error.message);
    }
  }

  async #handleControl(value) {
    if (this.#stopped) return;
    const incoming = toBytes(value);
    const magic = incoming.byteLength >= 4
      ? new DataView(incoming.buffer, incoming.byteOffset, incoming.byteLength).getUint32(0, true)
      : 0;
    if (magic === FILE_MAGIC) {
      if (this.#streamStarted && (this.#extensions & PAIRED_FILE)) this.#handleFile(incoming);
      return;
    }
    if (!this.#streamStarted) throw new Error('Host 在 ClientConfig 之前发来了控制消息');
    const bytes = translateControlVersion(incoming, this.#controlVersion, PROTOCOL_VERSION);
    if (magic === MAGIC.codecSupport) {
      if (this.#controlVersion !== PAIRED_VERSION || this.#streamHeader || this.#announcedCodec !== null) {
        throw new Error('主机返回了意外的编码能力消息');
      }
      this.#announcedCodec = decodeCodecSupport(bytes);
      if (!(this.#videoMask & CODEC_BITS[this.#announcedCodec])) {
        throw new Error('主机选择的编码不在网页请求范围内，请改选自动或 H.264');
      }
      return;
    }
    if (magic === MAGIC.clipboard) {
      const clipboard = decodeClipboardText(bytes);
      this.#events.onClipboard?.(clipboard.text);
      return;
    }
    if (magic === MAGIC.streamStatus) {
      const status = decodeStreamStatus(bytes);
      this.#extendedStatus = status.headerSize === 24;
      this.#syncEncoding();
      this.#events.onStreamStatus?.(status);
      return;
    }
    if (magic === MAGIC.cursorState) {
      this.#events.onCursorState?.(decodeCursorState(bytes));
      return;
    }
    if (magic === MAGIC.clockSync) {
      this.#handleClockSync(bytes);
      return;
    }
    const header = decodeStreamHeader(bytes);
    if (this.#streamHeader) throw new Error('Host 发来了多个 StreamHeader');
    if (!(this.#videoMask & CODEC_BITS[header.codec]) ||
        (this.#announcedCodec !== null && header.codec !== this.#announcedCodec)) {
      throw new Error('视频流与协商编码不一致，请改选自动或 H.264');
    }
    const config = await decoderConfig(header);
    const { codec } = config;
    if (this.#stopped) return;
    this.#decoder = new VideoDecoder({
      output: (frame) => {
        let frameTransferred = false;
        try {
          const now = performance.now();
          const timing = this.#decodeReceiveTimes.get(frame.timestamp);
          this.#decodeReceiveTimes.delete(frame.timestamp);
          if (timing) {
            this.#statsDecodeMs += now - timing.receivedAt;
            if (this.#hostMinusClientUs !== null) {
              const captureToReceive = (timing.receivedAt * 1_000 +
                this.#hostMinusClientUs - timing.hostTimestampUs) / 1_000;
              if (captureToReceive >= 0 && captureToReceive <= 60_000) {
                this.#statsCaptureToReceiveMs += captureToReceive;
                this.#statsCaptureTimingFrames += 1;
              }
            }
          }
          const onPresented = timing ? (presentedAt) => {
            this.#statsReceiveToPresentMs += presentedAt - timing.receivedAt;
            this.#statsPresentedFrames += 1;
            if (this.#hostMinusClientUs === null) return;
            const endToEnd = (presentedAt * 1_000 +
              this.#hostMinusClientUs - timing.hostTimestampUs) / 1_000;
            if (endToEnd >= 0 && endToEnd <= 60_000) {
              this.#statsEndToEndMs += endToEnd;
              this.#statsEndToEndFrames += 1;
            }
          } : undefined;
          if (this.#events.onFrame) {
            frameTransferred = true;
            this.#events.onFrame(frame, header, onPresented);
          }
          this.#statsFrames += 1;
          if (!this.#firstFrameNotified) {
            this.#firstFrameNotified = true;
            this.#events.onFirstFrame?.(header);
          }
          this.#maybeReportStats();
        } finally {
          if (!frameTransferred) frame.close();
        }
      },
      error: (error) => this.#fail(new Error(`WebCodecs 解码失败：${error.message}`)),
    });
    this.#decoderConfig = config;
    this.#decoder.configure(this.#decoderConfig);
    this.#streamHeader = header;
    this.#statsStartedAt = performance.now();
    const label = streamLabel(header.codec, Boolean(this.#channelMask), Boolean(this.#extensions & CHANNEL_CODEC));
    this.#events.onStream?.({ ...header, codec, streamLabel: label, lowLatency: true });
    this.#syncPath();
    this.#sendControl(encodeStreamReady());
    this.#inputReady = true;
    this.#syncEncoding();
    this.#events.onCapabilities?.({
      text: Boolean(this.#extensions & PAIRED_TEXT),
      file: Boolean(this.#extensions & PAIRED_FILE),
    });
    this.#sendClockSync();
    this.#clockTimer = setInterval(() => this.#sendClockSync(), 2_000);
    this.#status(`等待第一张 ${label} 画面…`);
  }

  #handleVideo(value) {
    try {
      const bytes = toBytes(value);
      this.#statsBytes += bytes.byteLength;
      const { frame, lossDetected } = this.#assembler.consume(bytes);
      const decision = this.#decodeGate.evaluate(frame, lossDetected);
      if (decision.recoveryStarted) {
        this.#statsLossEvents += 1;
        this.#assembler.clear();
        this.#decodeReceiveTimes.clear();
        this.#decoder?.reset();
        if (this.#decoder && this.#decoderConfig) this.#decoder.configure(this.#decoderConfig);
        this.#requestKeyFrame();
      }
      this.#maybeReportStats();
      if (!decision.frame || !this.#decoder) return;
      if (this.#decoder.decodeQueueSize > 2) {
        this.#statsLossEvents += 1;
        this.#assembler.clear();
        this.#decodeGate = new VideoDecodeGate();
        this.#decodeReceiveTimes.clear();
        this.#decoder.reset();
        this.#decoder.configure(this.#decoderConfig);
        this.#requestKeyFrame();
        return;
      }
      const timestamp = Number(decision.frame.timestampUs);
      this.#decodeReceiveTimes.set(timestamp, {
        receivedAt: performance.now(),
        hostTimestampUs: timestamp,
      });
      this.#decoder.decode(new EncodedVideoChunk({
        type: (decision.frame.flags & FRAME_FLAG_KEY) ? 'key' : 'delta',
        timestamp,
        data: decision.frame.data,
      }));
    } catch (error) {
      this.#fail(error);
    }
  }

  #maybeReportStats() {
    if (!this.#statsStartedAt) return;
    const now = performance.now();
    const elapsed = now - this.#statsStartedAt;
    if (elapsed < 1_000) return;
    const average = (total) => this.#statsFrames > 0 ? total / this.#statsFrames : null;
    const presentedAverage = (total) => this.#statsPresentedFrames > 0
      ? total / this.#statsPresentedFrames : null;
    const captureAverage = (total) => this.#statsCaptureTimingFrames > 0
      ? total / this.#statsCaptureTimingFrames : null;
    const endToEndAverage = (total) => this.#statsEndToEndFrames > 0
      ? total / this.#statsEndToEndFrames : null;
    this.#events.onStats?.({
      fps: this.#statsFrames * 1_000 / elapsed,
      bitrateMbps: this.#statsBytes * 8 / elapsed / 1_000,
      dataRateKBps: this.#statsBytes / elapsed,
      recoveryEvents: this.#statsLossEvents,
      endToEndMs: endToEndAverage(this.#statsEndToEndMs),
      captureToReceiveMs: captureAverage(this.#statsCaptureToReceiveMs),
      receiveToPresentMs: presentedAverage(this.#statsReceiveToPresentMs),
      decodeMs: average(this.#statsDecodeMs),
    });
    this.#statsStartedAt = now;
    this.#statsBytes = 0;
    this.#statsFrames = 0;
    this.#statsLossEvents = 0;
    this.#statsDecodeMs = 0;
    this.#statsReceiveToPresentMs = 0;
    this.#statsCaptureToReceiveMs = 0;
    this.#statsEndToEndMs = 0;
    this.#statsPresentedFrames = 0;
    this.#statsCaptureTimingFrames = 0;
    this.#statsEndToEndFrames = 0;
  }

  #sendClockSync() {
    if (this.#control?.readyState !== 'open' || !this.#inputReady) return;
    const clientSendUs = performance.now() * 1_000;
    const sequence = this.#clockSequence++ >>> 0;
    this.#clockPending.set(sequence, clientSendUs);
    while (this.#clockPending.size > 8) this.#clockPending.delete(this.#clockPending.keys().next().value);
    this.#sendControl(encodeClockSyncRequest(sequence, clientSendUs));
  }

  #handleClockSync(bytes) {
    const response = decodeClockSyncResponse(bytes);
    const clientReceiveUs = performance.now() * 1_000;
    const clientSendUs = this.#clockPending.get(response.sequence);
    this.#clockPending.delete(response.sequence);
    if (!Number.isFinite(clientSendUs) ||
        Math.abs(clientSendUs - response.clientSendUs) > 2) return;
    const rttUs = (clientReceiveUs - clientSendUs) -
      (response.hostSendUs - response.hostReceiveUs);
    if (rttUs < 0) return;
    const offsetUs = ((response.hostReceiveUs - clientSendUs) +
      (response.hostSendUs - clientReceiveUs)) / 2;
    this.#clockSamples.push({ rttUs, offsetUs });
    if (this.#clockSamples.length > 8) this.#clockSamples.shift();
    this.#hostMinusClientUs = this.#clockSamples.reduce((best, sample) =>
      sample.rttUs < best.rttUs ? sample : best).offsetUs;
  }

  #requestKeyFrame() {
    const now = performance.now();
    if (!this.#streamStarted || now - this.#lastKeyFrameRequest < 500 || this.#control?.readyState !== 'open') return;
    this.#lastKeyFrameRequest = now;
    this.#sendControl(encodeKeyFrameRequest(this.#inputSequence++));
  }

  #sendSignal(type, value = '', metadata = '') {
    if (this.#websocket?.readyState !== WebSocket.OPEN) throw new Error('WSS 信令连接未打开');
    this.#websocket.send(encodeSignal(type, value, metadata));
  }

  #status(message) {
    // this.#events.onStatus?.(message);
  }

  #fail(value) {
    if (this.#stopped) return;
    const error = value instanceof Error ? value : new Error(String(value));
    this.stop();
    this.#events.onError?.(error);
  }
}
