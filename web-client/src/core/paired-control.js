import { CHANNEL_CODEC, MAGIC, PROTOCOL_VERSION } from './protocol.js';

export const PAIRED_VERSION = 12;
export const PAIRED_TEXT = 0x40;
export const PAIRED_FILE = 0x80;
export const PAIRED_TEXT_MAGIC = 0x54584554; // TEXT
export const REPLACEMENT_TEXT_MAGIC = 0x54585452; // RTXT
const textEncoder = new TextEncoder();

function uniqueSessionAttribute(lines, firstMedia, name, value) {
  const prefix = new RegExp(String.raw`^\s*a\s*=\s*${name}(?=\s|:|=|$)`, 'i');
  const index = lines.findIndex((line) => prefix.test(line));
  return index !== -1 && index < firstMedia && lines[index] === `a=${name}:${value}` &&
    !lines.slice(index + 1).some((line) => prefix.test(line));
}

// Inspect the exact, unmodified answer carried by WRMS, not a local SDP or
// browser-reformatted description. Ambiguous attributes never enable a feature.
export function pairedAnswerCapabilities(type, sdp) {
  const fallback = { version: PROTOCOL_VERSION, extensions: 0 };
  if (type !== 'answer' || typeof sdp !== 'string') return fallback;
  const lines = sdp.split(/\r?\n/u);
  const firstMedia = lines.findIndex((line) => line.startsWith('m='));
  if (firstMedia < 0 || !uniqueSessionAttribute(lines, firstMedia, 'x-remoe-paired', '12')) return fallback;
  return {
    version: PAIRED_VERSION,
    extensions: PAIRED_TEXT | (uniqueSessionAttribute(lines, firstMedia, 'x-remoe-file', 'FCLP') ? PAIRED_FILE : 0) |
      (uniqueSessionAttribute(lines, firstMedia, 'x-remoe-webcodecs', '1') ? CHANNEL_CODEC : 0),
  };
}

const controlMagics = new Set([
  MAGIC.clientConfig, MAGIC.stream, MAGIC.streamReady, MAGIC.streamStatus, MAGIC.codecSupport,
  MAGIC.clockSync, MAGIC.input, MAGIC.clipboard, MAGIC.cursorState, PAIRED_TEXT_MAGIC, REPLACEMENT_TEXT_MAGIC,
]);

// The independent FCLP v1 frames, WRMS signaling, and the original video
// channel never pass through this ordered-control version bridge.
export function translateControlVersion(bytes, from, to) {
  if (bytes.byteLength < 6 || (from !== PROTOCOL_VERSION && from !== PAIRED_VERSION) ||
      (to !== PROTOCOL_VERSION && to !== PAIRED_VERSION)) {
    throw new Error('控制帧或会话版本无效');
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (!controlMagics.has(view.getUint32(0, true)) || view.getUint16(4, true) !== from) {
    throw new Error('控制帧类型无效或与会话版本不符');
  }
  if (from === to) return bytes;
  const translated = new Uint8Array(bytes);
  new DataView(translated.buffer).setUint16(4, to, true);
  return translated;
}

// Web v11 retains its old scan-code fallback. In a paired text session,
// legacy RTXT carries oversized commits without truncating or double sending.
export function encodePairedTextCommit(text, sequence) {
  if (typeof text !== 'string' || !text || text.length > 65_536 || /[\u0000\uD800-\uDFFF]/u.test(text)) {
    throw new RangeError('远程提交文本为空、包含无效字符或过长');
  }
  const payload = textEncoder.encode(text);
  if (payload.length > 65_536) throw new RangeError('远程提交文本超过 64 KiB');
  const legacy = payload.length > 4_096;
  const headerSize = legacy ? 20 : 16;
  const bytes = new Uint8Array(headerSize + payload.length);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, legacy ? REPLACEMENT_TEXT_MAGIC : PAIRED_TEXT_MAGIC, true);
  view.setUint16(4, PROTOCOL_VERSION, true);
  view.setUint16(6, headerSize, true);
  if (legacy) view.setUint32(8, 0, true); // Pure commit does not request backspaces.
  view.setUint32(headerSize - 8, payload.length, true);
  view.setUint32(headerSize - 4, sequence >>> 0, true);
  bytes.set(payload, headerSize);
  return bytes;
}
