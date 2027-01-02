import { expect, it, vi } from 'vitest';
import { selectedPath, watchPath } from '../src/core/ice-diagnostics.js';
import { offerHint, streamLabel } from '../src/core/video-codecs.js';
import { MAGIC } from '../src/core/protocol.js';

function stats(address, rtt, type = 'host') {
  return new Map([
    ['transport', { type: 'transport', selectedCandidatePairId: 'chosen' }],
    ['ignored', { type: 'candidate-pair', state: 'succeeded', currentRoundTripTime: 0.001 }],
    ['chosen', { type: 'candidate-pair', localCandidateId: 'local', remoteCandidateId: 'remote', currentRoundTripTime: rtt }],
    ['local', { type: 'local-candidate', candidateType: 'prflx', protocol: 'udp' }],
    ['remote', { type: 'remote-candidate', candidateType: type, address }],
  ]);
}

it('只显示明确选中对的类型和 RTT，不泄露地址或把私网当成特定隧道', () => {
  const report = stats('fd00::1', 0.039);
  expect(selectedPath(report)).toEqual({ path: 'UDP · IPv6 ULA · 主机候选', rttMs: 39 });
  report.delete('transport');
  expect(selectedPath(report)).toEqual({ path: '', rttMs: null });
  expect(selectedPath(stats('example.local', undefined))).toEqual({ path: 'UDP · 主机候选', rttMs: null });
  expect(selectedPath(stats('192.0.2.3', -1, 'srflx'))).toEqual({ path: 'UDP · IPv4 · 公网映射', rttMs: null });
  expect(selectedPath(stats('2001:db8::1', 0, 'relay'))).toEqual({ path: 'UDP · IPv6 · TURN', rttMs: 0 });
});

it('采样只在显示时启动，丢失统计清空旧值，关闭后不回写', async () => {
  vi.useFakeTimers();
  const emit = vi.fn();
  const peer = { getStats: vi.fn().mockResolvedValueOnce(stats('fd00::1', 0.039)).mockRejectedValueOnce(new Error('private')) };
  let resolve;
  peer.getStats.mockImplementation(() => new Promise(ok => { resolve = ok; }));
  const stop = watchPath(peer, emit);
  try {
    await vi.advanceTimersByTimeAsync(0);
    expect(emit).toHaveBeenLastCalledWith({ path: 'UDP · IPv6 ULA · 主机候选', rttMs: 39 });
    await vi.advanceTimersByTimeAsync(2000);
    expect(emit).toHaveBeenLastCalledWith({ path: '', rttMs: null });
    await vi.advanceTimersByTimeAsync(5000);
    stop();
    resolve(stats('fd00::1', 0.05));
    await vi.advanceTimersByTimeAsync(3000);
    expect(emit).toHaveBeenCalledTimes(2);
    expect(peer.getStats).toHaveBeenCalledTimes(3);
  } finally { stop(); vi.useRealTimers(); }
});

it('预检与实收分开：普通主机只上报 AVC，独立通道可能收到 AVC 或 HEVC', () => {
  expect(offerHint({ mask: 4, channelMask: 6 })).toContain('旧主机用 H.264');
  expect(offerHint({ mask: 0, channelMask: 2 })).toContain('需主机支持独立选码');
  expect(offerHint({ mask: 5 })).toContain('AV1、H.264');
  expect(streamLabel(MAGIC.h265, true, true)).toBe('H.265 / HEVC · 独立选码');
  expect(streamLabel(MAGIC.h264, true, false)).toBe('H.264 · 兼容模式');
  expect(streamLabel(MAGIC.h264, false, false)).toBe('H.264');
});
