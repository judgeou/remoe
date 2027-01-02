import { MAGIC, CODEC_BITS, av1CodecString, h264CodecString } from './protocol.js';

export const VIDEO_CODECS = Object.freeze({ auto: '自动', av1: 'AV1', h265: 'H.265 / HEVC', h264: 'H.264' });

export function offerHint({ mask, channelMask = 0 }) {
  if (channelMask) return mask ? '可尝试 H.265；旧主机用 H.264' : 'H.265 需主机支持独立选码';
  const names = ['av1', 'h265', 'h264'].filter(key => mask & CODEC_BITS[MAGIC[key]]);
  return `可请求 ${names.map(key => VIDEO_CODECS[key]).join('、')}`;
}

export function streamLabel(codec, offeredChannel, independent) {
  const name = codec === MAGIC.av1 ? VIDEO_CODECS.av1 : codec === MAGIC.h265 ? VIDEO_CODECS.h265 : VIDEO_CODECS.h264;
  return name + (independent ? ' · 独立选码' : offeredChannel ? ' · 兼容模式' : '');
}

export function codecString(header) {
  switch (header.codec) {
    case MAGIC.av1: return av1CodecString(header);
    case MAGIC.h264: return h264CodecString(header);
    case MAGIC.h265: {
      // Annex B, Main profile, 8-bit. VPS/SPS/PPS are in the keyframe, not an hvcC description.
      const pixels = header.width * header.height;
      const rate = pixels * header.fpsNum / header.fpsDen;
      const level = [[2228224, 66846720, 120], [2228224, 133693440, 123],
        [8912896, 267386880, 150], [8912896, 534773760, 153], [8912896, 1069547520, 156],
        [35651584, 1069547520, 180], [35651584, 2139095040, 183]]
        .find(([size, hz]) => pixels <= size && rate <= hz)?.[2] ?? 186;
      return `hev1.1.6.L${level}.B0`;
    }
    default: throw new Error('未知视频编码');
  }
}

async function supported(config) {
  try {
    const result = await VideoDecoder.isConfigSupported(config);
    return result.supported ? result.config ?? config : null;
  } catch { return null; }
}

export async function decoderConfig(header) {
  const codec = codecString(header);
  const config = { codec, codedWidth: header.width, codedHeight: header.height, optimizeForLatency: true };
  const result = await supported({ ...config, hardwareAcceleration: 'prefer-hardware' }) ??
    await supported({ ...config, hardwareAcceleration: 'no-preference' });
  if (!result) throw new Error(`浏览器无法解码 ${codec}（${header.width}×${header.height}），请降低缩放或改选其他编码`);
  return result;
}

// The host picks AV1 > HEVC > AVC regardless of the order in our SDP. Omit software-only
// higher-priority formats when a hardware alternative exists; keep AVC as a compatible floor.
export async function planVideoOffer(preference = 'auto', fps = 60) {
  if (!Object.hasOwn(VIDEO_CODECS, preference)) throw new Error('无效的视频编码选项');
  const capabilities = globalThis.RTCRtpReceiver?.getCapabilities?.('video')?.codecs ?? [];
  const hasTrack = name => capabilities.some(c => c.mimeType.toLowerCase() === `video/${name}`);
  // An AVC track keeps the standard bootstrap intact when only WebCodecs exposes HEVC.
  const names = ['av1', 'h265', 'h264'].filter(name =>
    (preference === 'auto' || preference === name) &&
    (hasTrack(name) || (name === 'h265' && hasTrack('h264'))));
  const probes = await Promise.all(names.map(async name => {
    const header = { codec: MAGIC[name], codecProfile: 0, width: 1920, height: 1080, fpsNum: fps, fpsDen: 1 };
    const config = { codec: codecString(header), codedWidth: header.width, codedHeight: header.height, optimizeForLatency: true };
    const hardware = await supported({ ...config, hardwareAcceleration: 'prefer-hardware' });
    if (hardware || await supported({ ...config, hardwareAcceleration: 'no-preference' })) {
      return { name, hardware: Boolean(hardware) };
    }
    return null;
  }));
  const usable = probes.filter(Boolean);
  const track = usable.filter(entry => hasTrack(entry.name));
  const hevc = usable.find(entry => entry.name === 'h265' && !hasTrack('h265'));
  const manualChannel = preference === 'h265' && hevc;
  if (!track.length && !manualChannel) throw new Error(`浏览器没有兼容的视频轨道或解码器：${VIDEO_CODECS[preference]}，请检查硬件加速或改选编码`);
  const hasHardware = track.some(entry => entry.hardware);
  const hasAvc = track.some(entry => entry.name === 'h264');
  const selected = track.filter(entry => entry.hardware || entry.name === 'h264' || (!hasHardware && !hasAvc));
  const mask = selected.reduce((bits, entry) => bits | CODEC_BITS[MAGIC[entry.name]], 0);
  const codecs = capabilities.filter(c => manualChannel ? c.mimeType.toLowerCase() === 'video/h264' :
    selected.some(entry => c.mimeType.toLowerCase() === `video/${entry.name}`));
  // mask is the safe legacy choice. Zero means manual HEVC must not downgrade.
  if (manualChannel || (hevc?.hardware && hasAvc && !(mask & CODEC_BITS[MAGIC.av1]))) {
    return { codecs, mask, channelMask: mask | CODEC_BITS[MAGIC.h265] };
  }
  return { codecs, mask };
}
