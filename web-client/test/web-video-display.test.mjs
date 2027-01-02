// @vitest-environment happy-dom
import { afterEach, expect, it, vi } from 'vitest';
import { createApp, h, nextTick, reactive } from 'vue';
import VideoCodecHint from '../src/components/VideoCodecHint.vue';
import RemoteViewer from '../src/components/RemoteViewer.vue';

afterEach(() => { vi.useRealTimers(); vi.unstubAllGlobals(); });

it('旧预检晚到不能覆盖新选择，预检不建立网络连接', async () => {
  vi.useFakeTimers();
  const peer = vi.fn();
  vi.stubGlobal('RTCPeerConnection', peer);
  vi.stubGlobal('RTCRtpReceiver', { getCapabilities: () => ({ codecs: [{ mimeType: 'video/H264' }] }) });
  let pending;
  vi.stubGlobal('VideoDecoder', { isConfigSupported: vi.fn(config => config.codec.startsWith('hev1')
    ? new Promise(resolve => { pending = resolve; }) : Promise.resolve({ supported: true, config })) });
  const props = reactive({ preference: 'h265', fps: 60 });
  const app = createApp({ render: () => h(VideoCodecHint, { ...props }) });
  const root = document.createElement('div');
  app.mount(root);
  try {
    await vi.advanceTimersByTimeAsync(250);
    props.preference = 'h264';
    await nextTick();
    await vi.advanceTimersByTimeAsync(250);
    expect(root.textContent).toContain('可请求 H.264');
    pending({ supported: true });
    await vi.advanceTimersByTimeAsync(0);
    expect(root.textContent).not.toContain('H.265');
    expect(peer).not.toHaveBeenCalled();
  } finally { app.unmount(); }
});

it('性能面板区分实际编码、已选路径、恢复事件和不可测的时延', async () => {
  const stats = reactive({ streamLabel: 'H.265 / HEVC · 独立选码', path: '', rttMs: null,
    fps: 30, requestedBitrateMbps: 10, hostBitrateMbps: null, pacingBitrateMbps: null, hostEncodeMs: null,
    bitrateMbps: 4, dataRateKBps: 500, endToEndMs: null, captureToReceiveMs: null, receiveToPresentMs: null,
    decodeMs: 1.5, recoveryEvents: 2 });
  const visible = vi.fn();
  const app = createApp({ render: () => h(RemoteViewer, {
    cursorStyle: {}, videoStyle: {}, frameVisible: true, status: '', statusError: false, performanceStats: stats,
    controlActive: false, fullscreenActive: false, touchMode: 'trackpad', activeModifiers: [], orientationLocked: false,
    wakeLockEnabled: false, viewportZoom: 1, pairedText: false, onPerformanceVisible: visible,
  }) });
  const root = document.createElement('div');
  app.mount(root);
  try {
    const toggle = root.querySelector('.performance-toggle input');
    const change = async value => {
      toggle.checked = value;
      toggle.dispatchEvent(new Event('change', { bubbles: true }));
      await nextTick();
    };
    await change(true);
    const panel = root.querySelector('.performance-stats');
    expect(visible).toHaveBeenLastCalledWith(true);
    expect(panel.textContent).toContain('H.265 / HEVC · 独立选码');
    expect(panel.textContent).toContain('ICE RTT—');
    expect(panel.textContent).toContain('本周期恢复2');
    expect(panel.textContent).not.toMatch(/抖动缓冲|掉帧|丢包|硬解/);
    stats.path = 'UDP · IPv6 ULA · 主机候选'; stats.rttMs = 39; await nextTick();
    expect(panel.textContent).toContain('IPv6 ULA');
    expect(panel.textContent).toContain('39.0 ms');
    await change(false);
    expect(visible).toHaveBeenLastCalledWith(false);
  } finally { app.unmount(); }
});
