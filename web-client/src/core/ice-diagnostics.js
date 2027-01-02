// RTCStatsReport values are cumulative. Keep no addresses, URLs, IDs or raw errors.
export function iceSnapshot(report) {
  const entries = Array.from(report.values());
  const pairs = entries.filter(row => row.type === 'candidate-pair');
  const selected = entries.some(row => row.type === 'transport' && row.selectedCandidatePairId);
  const total = field => pairs.length && pairs.every(row => Number.isSafeInteger(row[field]) && row[field] >= 0)
    ? pairs.reduce((sum, row) => sum + row[field], 0) : null;
  return { pairs: pairs.length, sent: total('requestsSent'), replies: total('responsesReceived'), selected };
}

// max-bundle uses one transport. A succeeded or nominated pair need not carry the stream.
export function selectedPath(report) {
  const transport = Array.from(report.values()).find(row => row.type === 'transport' && row.selectedCandidatePairId);
  const pair = transport && report.get(transport.selectedCandidatePairId);
  if (pair?.type !== 'candidate-pair') return { path: '', rttMs: null };
  const local = report.get(pair.localCandidateId);
  const remote = report.get(pair.remoteCandidateId);
  const protocol = local?.protocol ?? remote?.protocol;
  const address = remote?.address ?? '';
  // Use only the address family. ULA is not proof of any tunnel provider or route.
  const family = /^f[cd][0-9a-f]{2}:/i.test(address) ? 'IPv6 ULA' : address.includes(':') ? 'IPv6' :
    /^\d{1,3}(?:\.\d{1,3}){3}$/.test(address) ? 'IPv4' : '';
  const kind = remote?.candidateType;
  const type = local?.candidateType === 'relay' || kind === 'relay' ? 'TURN' :
    kind === 'srflx' ? '公网映射' : kind === 'prflx' ? '对端反射' : kind === 'host' ? '主机候选' : '';
  const path = [protocol === 'udp' ? 'UDP' : protocol === 'tcp' ? 'TCP' : '', family, type].filter(Boolean).join(' · ');
  const ms = pair.currentRoundTripTime;
  return { path, rttMs: Number.isFinite(ms) && ms >= 0 ? Math.round(ms * 1000) : null };
}

export function watchPath(peer, emit) {
  let active = true;
  let timer;
  async function sample() {
    let value = { path: '', rttMs: null };
    try { value = selectedPath(await peer.getStats()); } catch { /* Stats are optional. */ }
    if (!active) return;
    emit(value);
    if (active) timer = setTimeout(sample, 2000);
  }
  void sample();
  return () => { active = false; clearTimeout(timer); };
}

export class IceDiagnostics {
  #timer;
  #generation = 0;
  #connected = false;
  #last = null;
  #codes = new Set();

  candidateError(code) {
    if (Number.isInteger(code) && ((code >= 300 && code <= 699) || code === 701)) this.#codes.add(code);
  }

  stop() {
    ++this.#generation;
    clearTimeout(this.#timer);
  }

  stateChanged(peer) {
    this.stop();
    const state = peer.iceConnectionState;
    if (state === 'connected' || state === 'completed') this.#connected = true;
    if (state !== 'checking' || typeof peer.getStats !== 'function') return;
    const generation = this.#generation;
    const sample = async () => {
      try {
        const report = await peer.getStats();
        if (generation !== this.#generation) return;
        this.#last = iceSnapshot(report);
      } catch { /* Optional stats must never interrupt the connection. */ }
      if (generation === this.#generation) this.#timer = setTimeout(sample, 1000);
    };
    void sample();
  }

  failure() {
    if (this.#connected) return new Error('ICE 曾连通，随后 WebRTC 连接失败。请检查网络变化或安全通道状态。');
    const data = this.#last;
    const codes = this.#codes.size ? `；候选错误码 ${[...this.#codes].slice(0, 4).join('、')}` : '';
    if (!data) return new Error(`WebRTC 连接失败，未取得 ICE 候选对统计${codes}`);
    const sent = data.sent === null ? '检查次数未知' : `${data.sent} 次检查`;
    const replies = data.replies === null ? '应答未知' : `${data.replies} 次应答`;
    const hint = data.selected ? '已选中过路径，请检查后续握手' :
      data.sent > 0 && data.replies === 0 ? '未收到应答，请检查两端网络路径；当前无 TURN 回退' : '未见选中路径';
    return new Error(`WebRTC 连接失败，ICE 最近采样：${data.pairs} 对候选，${sent}，${replies}；${hint}${codes}`);
  }
}
