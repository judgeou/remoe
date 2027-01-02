import { afterEach, expect, it, vi } from 'vitest';
import { MAGIC, encodeClientConfig, decodeStreamHeader, encodeVideoCodecs, decodeCodecSupport } from '../src/core/protocol.js';
import { translateControlVersion } from '../src/core/paired-control.js';
import { planVideoOffer, codecString, decoderConfig } from '../src/core/video-codecs.js';

function browser(accelerated, fallback = [], rtp = ['AV1', 'H265', 'H264', 'VP9']) {
  vi.stubGlobal('RTCRtpReceiver', { getCapabilities: () => ({ codecs: rtp.map(name => ({ mimeType: `video/${name}` })) }) });
  vi.stubGlobal('VideoDecoder', { isConfigSupported: vi.fn(async config => {
    const list = config.hardwareAcceleration === 'prefer-hardware' ? accelerated : fallback;
    return { supported: list.some(prefix => config.codec.startsWith(prefix)), config };
  }) });
}
afterEach(() => vi.unstubAllGlobals());

it('不把只能软解的 AV1 排在旧核显可硬解的 H.264 前面', async () => {
  browser(['avc1'], ['av01']);
  expect(await planVideoOffer()).toEqual({ mask: 4, codecs: [{ mimeType: 'video/H264' }] });
  expect((await planVideoOffer('av1')).mask).toBe(1);
});

it('i3: WebCodecs 独有的硬解 HEVC 不写入 RTP 列表，自动保留旧端掩码', async () => {
  browser(['hev1','avc1'], ['av01'], ['H264']);
  expect(await planVideoOffer()).toMatchObject({ codecs: [{ mimeType: 'video/H264' }], mask: 4, channelMask: 6 });
  expect(await planVideoOffer('h265')).toMatchObject({ codecs: [{ mimeType: 'video/H264' }], mask: 0, channelMask: 2 });
  browser(['avc1'], ['hev1'], ['H264']);
  expect((await planVideoOffer()).channelMask).toBeUndefined();
  expect((await planVideoOffer('h265')).channelMask).toBe(2);
  browser(['avc1'], [], ['H264']);
  await expect(planVideoOffer('h265')).rejects.toThrow('H.265');
});

it('手选缺少兼容轨道或无法解码的 HEVC 时拒绝', async () => {
  browser(['hev1'], [], ['VP9']);
  await expect(planVideoOffer('h265')).rejects.toThrow('H.265');
  browser(['avc1']);
  await expect(planVideoOffer('h265')).rejects.toThrow('H.265');
  browser(['hev1', 'avc1'], ['av01']);
  expect((await planVideoOffer()).mask).toBe(6);
  expect((await planVideoOffer('h265')).mask).toBe(2);
  expect((await planVideoOffer('h264')).mask).toBe(4);
  await expect(planVideoOffer('vp9')).rejects.toThrow();
});

it('自动保留三种硬解候选，纯软解时优先兼容 H.264', async () => {
  browser(['av01', 'avc1', 'hev1']);
  expect((await planVideoOffer()).mask).toBe(7);
  browser([], ['av01', 'avc1']);
  expect((await planVideoOffer()).mask).toBe(4);
  browser([], ['av01']);
  expect((await planVideoOffer()).mask).toBe(1);
});

it('仅配套 v12 低延迟模式可启用独立编码，仍拒绝未知标志', () => {
  for (const [version, flags] of [[11, 0x824], [12, 0x804], [12, 0x820], [12, 0xa24], [12, 0x1024]]) {
    expect(() => encodeClientConfig({}, { version, flags })).toThrow();
  }
});

function header(codec, profile = 0, rateControl = 0) {
  return decodeStreamHeader(new Uint32Array([MAGIC.stream, 11 | (44 << 16), codec, 1920, 1080, 60, 1,
    20_000_000, profile, rateControl, rateControl ? 28 : 0]).buffer);
}

it('接收在带内提供 SPS 的硬件 H.264/HEVC 和明确的 x264 profile', () => {
  expect(codecString(header(MAGIC.h264))).toBe('avc1.64002A');
  expect(codecString(header(MAGIC.h264, 0x42e01f))).toBe('avc1.42E01F');
  expect(codecString(header(MAGIC.h265, 0, 1))).toBe('hev1.1.6.L123.B0');
  expect(codecString(header(MAGIC.av1))).toBe('av01.0.09M.08');
  for (const [codec, profile] of [[MAGIC.av1, 1], [MAGIC.h264, 1 << 24], [MAGIC.h265, 1], [0, 0]]) {
    expect(() => header(codec, profile)).toThrow();
  }
});

it('实际尺寸再探测，硬件拒绝时允许同编码软件解码，不伪造能力', async () => {
  browser([], ['avc1']);
  expect(await decoderConfig(header(MAGIC.h264))).toMatchObject({ codedWidth: 1920, hardwareAcceleration: 'no-preference' });
  await expect(decoderConfig(header(MAGIC.h265))).rejects.toThrow('1920×1080');
});

it('CodecSupport 严格校验版本、大小、重复项和实际选择', () => {
  const message = (...entries) => new Uint8Array(new Uint32Array([MAGIC.codecSupport, 12 | (16 << 16), 2, MAGIC.h265, ...entries]).buffer);
  const decode = bytes => decodeCodecSupport(translateControlVersion(bytes, 12, 11));
  const valid = message(MAGIC.h264, 1, MAGIC.h265, 3);
  expect(decode(valid)).toBe(MAGIC.h265);
  expect(() => decodeCodecSupport(valid)).toThrow();
  expect(() => decode(valid.slice(0, -1))).toThrow();
  expect(() => decode(message(MAGIC.h265, 3, MAGIC.h265, 1))).toThrow();
  expect(() => decode(message(MAGIC.h264, 3, MAGIC.h265, 0))).toThrow();
  expect(() => decode(message(MAGIC.h264, 3, MAGIC.h265, 5))).toThrow();
  for (const mask of [0, -1, 1.5, 8]) expect(() => encodeVideoCodecs(mask, 1)).toThrow();
});
