<script setup lang="ts">
import { VIDEO_CODECS } from '../core/video-codecs.js';
import VideoCodecHint from './VideoCodecHint.vue';
defineProps<{
  running: boolean;
  supported: boolean;
  compact?: boolean;
}>();

defineEmits<{
  connect: [receiveAudio: boolean];
  stop: [];
}>();

const invite = defineModel<string>('invite', { required: true });
const fps = defineModel<number>('fps', { required: true });
const videoCodec = defineModel<keyof typeof VIDEO_CODECS>('videoCodec', { default: 'auto' });
const bitrate = defineModel<number>('bitrate', { required: true });
const rateControl = defineModel<'cbr' | 'fixed-quality'>('rateControl', { required: true });
const quality = defineModel<number>('quality', { required: true });
const scale = defineModel<number>('scale', { required: true });
const audioBitrate = defineModel<number>('audioBitrate', { default: 96 });
</script>

<template>
  <header v-if="!compact">
    <p class="eyebrow">REMOE · WEB</p>
    <h1>浏览器远程连接</h1>
    <p class="intro">通过 WebRTC 连接主机，用 WebCodecs 解码低延迟视频。</p>
  </header>

  <form id="connect-form" @submit.prevent="$emit('connect', false)">
    <label class="invite-field">
      <span>Host invite URL</span>
      <input
        v-model="invite"
        type="url"
        autocomplete="off"
        spellcheck="false"
        :disabled="running"
        placeholder="wss://signal.example.com/signal#invite"
        aria-describedby="invite-help"
      >
    </label>
    <p id="invite-help" class="help">
      也可以打开 <code>https://信令域名/#invite</code>，此时留空即可连接。
    </p>
    <div class="settings">
      <label><span>视频编码</span><select v-model="videoCodec">
        <option v-for="(name, key) in VIDEO_CODECS" :key="key" :value="key">{{ name }}</option>
      </select></label>
      <label><span>FPS</span><input v-model.number="fps" type="number" min="1" max="240"></label>
      <label><span>码控</span><select v-model="rateControl"><option value="cbr">CBR</option><option value="fixed-quality">固定质量</option></select></label>
      <label v-if="rateControl === 'cbr'"><span>网络 Mbps</span><input v-model.number="bitrate" type="number" min="1" max="1000"></label>
      <label v-if="rateControl === 'fixed-quality'"><span>质量（小=好）</span><input v-model.number="quality" type="number" min="1" max="51"></label>
      <label><span>缩放 %</span><input v-model.number="scale" type="number" min="10" max="100"></label>
      <label><span>Opus kbps（6–510）</span><input v-model.number="audioBitrate" type="number" step="any"></label>
      <VideoCodecHint :preference="videoCodec" :fps="fps" />
    </div>
    <div class="actions">
      <button id="connect" type="submit" :disabled="running || !supported">连接并验证</button>
      <button type="button" class="secondary" :disabled="running || !supported"
        @click="$emit('connect', true)">连接（带声音）</button>
      <button id="stop" type="button" class="secondary" :disabled="!running" @click="$emit('stop')">停止</button>
    </div>
  </form>
</template>
