<script setup lang="ts">
import { ref, watch } from 'vue';
import { offerHint, planVideoOffer, type VIDEO_CODECS } from '../core/video-codecs.js';

const props = defineProps<{ preference: keyof typeof VIDEO_CODECS; fps: number }>();
const message = ref('');
watch(() => [props.preference, props.fps], (_, __, cleanup) => {
  message.value = '';
  if (!Number.isInteger(props.fps) || props.fps < 1 || props.fps > 240) return;
  let active = true;
  const timer = setTimeout(async () => {
    try {
      const plan = await planVideoOffer(props.preference, props.fps);
      if (active) message.value = offerHint(plan);
    } catch {
      if (active) message.value = props.preference === 'auto' ? '未找到兼容编码，请检查浏览器与硬件加速' : '当前选项未通过，请尝试自动选择';
    }
  }, 200);
  cleanup(() => { active = false; clearTimeout(timer); });
}, { immediate: true });
</script>

<template>
  <p class="help codec-hint" role="status">
    <template v-if="message">本机 1080p 预检：{{ message }}</template>
  </p>
</template>

<style scoped>
.codec-hint { grid-column: 1 / -1; margin: 0; min-height: 1.5em; line-height: 1.5; }
</style>
