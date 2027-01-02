<script setup lang="ts">
import { computed, nextTick, ref, watch, type CSSProperties } from 'vue';

interface PerformanceStats {
  fps: number;
  requestedBitrateMbps: number;
  hostBitrateMbps: number | null;
  pacingBitrateMbps: number | null;
  hostEncodeMs: number | null;
  bitrateMbps: number;
  dataRateKBps: number;
  recoveryEvents: number;
  streamLabel: string;
  path: string;
  rttMs: number | null;
  endToEndMs: number | null;
  captureToReceiveMs: number | null;
  receiveToPresentMs: number | null;
  decodeMs: number | null;
}

function duration(ms: number | null) {
  return ms === null ? '—' : `${ms.toFixed(1)} ms`;
}

const props = defineProps<{
  frameVisible: boolean;
  controlActive: boolean;
  status: string;
  statusError: boolean;
  videoStyle: CSSProperties;
  cursorStyle: CSSProperties;
  performanceStats: PerformanceStats;
  touchMode: 'trackpad' | 'direct';
  activeModifiers: string[];
  fullscreenActive: boolean;
  orientationLocked: boolean;
  wakeLockEnabled: boolean;
  viewportZoom: number;
  pairedText: boolean;
}>();

// The parent mutates one reactive style object, including deleting display.
// Give the DOM patch a snapshot and explicitly clear any previous inline hiding.
const remoteCursorStyle = computed(() => ({ ...props.cursorStyle, display: props.cursorStyle.display ?? '' }));

const emit = defineEmits<{
  capture: [];
  performanceVisible: [visible: boolean];
  stop: [];
  touchMode: [mode: 'trackpad' | 'direct'];
  virtualKey: [code: string];
  virtualModifier: [code: string];
  virtualMouse: [button: 'left' | 'right'];
  textInput: [text: string, pureCommit: boolean];
  fullscreen: [];
  orientation: [];
  wakeLock: [];
  resetViewport: [];
}>();

const video = ref<HTMLCanvasElement | null>(null);
const viewerElement = ref<HTMLElement | null>(null);
const mobileInput = ref<HTMLInputElement | null>(null);
const showPerformance = ref(false);
const showMobileKeyboard = ref(false);
const showMobilePanel = ref(false);
const mobileToolbarHidden = ref(false);
watch(() => showPerformance.value && !mobileToolbarHidden.value,
  visible => emit('performanceVisible', visible));
let composing = false;
let completedComposition: { text: string } | null = null;

const modifierKeys = [
  { code: 'ControlLeft', label: 'Ctrl' },
  { code: 'AltLeft', label: 'Alt' },
  { code: 'ShiftLeft', label: 'Shift' },
  { code: 'MetaLeft', label: 'Win' },
];

const functionKeys = [
  { code: 'Escape', label: 'Esc' },
  { code: 'Tab', label: 'Tab' },
  { code: 'Backspace', label: '⌫' },
  { code: 'Enter', label: 'Enter' },
  { code: 'ArrowLeft', label: '←' },
  { code: 'ArrowUp', label: '↑' },
  { code: 'ArrowDown', label: '↓' },
  { code: 'ArrowRight', label: '→' },
];

function toggleMobileKeyboard() {
  showMobileKeyboard.value = !showMobileKeyboard.value;
  if (showMobileKeyboard.value) {
    showMobilePanel.value = false;
    void nextTick(() => mobileInput.value?.focus());
  }
}

function toggleMobilePanel() {
  showMobilePanel.value = !showMobilePanel.value;
  if (showMobilePanel.value) {
    showMobileKeyboard.value = false;
    mobileInput.value?.blur();
  }
}

function hideMobileToolbar() {
  showMobileKeyboard.value = false;
  showMobilePanel.value = false;
  mobileInput.value?.blur();
  mobileToolbarHidden.value = true;
}

function handleBeforeInput(event: InputEvent) {
  if (props.pairedText && (composing || event.isComposing)) return;
  event.preventDefault();
  if (props.pairedText && (event.inputType === 'insertFromComposition' ||
      (event.inputType === 'insertText' && completedComposition?.text === event.data))) return;
  if (event.inputType.startsWith('delete')) {
    emit('virtualKey', 'Backspace');
  } else if (event.data) {
    emit('textInput', event.data, props.pairedText && event.inputType !== 'insertReplacementText');
  }
}

function handleCompositionStart() {
  if (props.pairedText) composing = true;
}

function handleCompositionEnd(event: CompositionEvent) {
  if (!composing) return;
  composing = false;
  (event.target as HTMLInputElement).value = '';
  if (!props.pairedText || !event.data) return;
  const completed = { text: event.data };
  completedComposition = completed;
  // Some engines also deliver insertText for the same commit in this turn.
  setTimeout(() => { if (completedComposition === completed) completedComposition = null; }, 0);
  emit('textInput', event.data, true);
}

function handleMobileKeyDown(event: KeyboardEvent) {
  event.stopPropagation();
  if (props.pairedText && (composing || event.isComposing || event.keyCode === 229)) return;
  if (event.key === 'Enter' || event.key === 'Backspace') {
    event.preventDefault();
    emit('virtualKey', event.key);
  }
}

function clearMobileInput(event: Event) {
  if (props.pairedText && (composing || (event as InputEvent).isComposing)) return;
  (event.target as HTMLInputElement).value = '';
}

function handleViewerPointerDown(event: PointerEvent) {
  if (!props.controlActive && (event.pointerType === 'touch' || event.pointerType === 'pen')) {
    emit('touchMode', props.touchMode);
  }
}

defineExpose({
  getVideo: () => {
    if (!video.value) throw new Error('视频元素尚未挂载');
    return video.value;
  },
  getElement: () => {
    if (!viewerElement.value) throw new Error('远程画面容器尚未挂载');
    return viewerElement.value;
  },
});
</script>

<template>
  <section v-show="frameVisible" ref="viewerElement" class="viewer" aria-live="polite">
    <canvas
      id="video"
      ref="video"
      class="viewer-video"
      tabindex="0"
      :style="videoStyle"
      @pointerdown="handleViewerPointerDown"
    ></canvas>
    <div id="remote-cursor" class="remote-cursor" :style="remoteCursorStyle" aria-hidden="true"></div>
    <div
      class="remote-toolbar"
      :class="{ 'show-performance': showPerformance, 'mobile-toolbar-hidden': mobileToolbarHidden }"
    >
      <button
        v-if="mobileToolbarHidden"
        type="button"
        class="mobile-toolbar-handle"
        aria-label="展开远程控制工具栏"
        @click="mobileToolbarHidden = false"
      >控制</button>
      <div v-show="!mobileToolbarHidden" class="remote-toolbar-main">
        <span id="remote-status" :class="{ error: statusError }">{{ status }}</span>
        <button
          type="button"
          title="锁定鼠标并把键盘输入发送到远程电脑"
          @click="emit('capture')"
        >接管键鼠</button>
        <label class="performance-toggle">
          <input v-model="showPerformance" type="checkbox">
          <span>性能</span>
        </label>
        <button id="remote-stop" type="button" @click="emit('stop')">断开</button>
      </div>
      <dl v-if="showPerformance && !mobileToolbarHidden" class="performance-stats">
        <div class="performance-decoder"><dt>视频编码</dt><dd>{{ performanceStats.streamLabel || '—' }}</dd></div>
        <div class="performance-decoder"><dt>ICE 路径</dt><dd>{{ performanceStats.path || '—' }}</dd></div>
        <div><dt>解码 FPS</dt><dd>{{ performanceStats.fps.toFixed(1) }}</dd></div>
        <div><dt>请求上限</dt><dd>{{ performanceStats.requestedBitrateMbps.toFixed(1) }} Mbps</dd></div>
        <div><dt>Host 目标</dt><dd>{{ performanceStats.hostBitrateMbps === null
          ? '—' : (performanceStats.hostBitrateMbps === 0
            ? '固定质量' : `${performanceStats.hostBitrateMbps.toFixed(1)} Mbps`) }}</dd></div>
        <div><dt>主机编码</dt><dd>{{ performanceStats.hostEncodeMs === null
          ? '—' : `${performanceStats.hostEncodeMs.toFixed(2)} ms` }}</dd></div>
        <div><dt>发送节奏</dt><dd>{{ performanceStats.pacingBitrateMbps === null
          ? '—' : (performanceStats.pacingBitrateMbps === 0
            ? '即时发送' : `${performanceStats.pacingBitrateMbps.toFixed(1)} Mbps`) }}</dd></div>
        <div><dt>接收码率</dt><dd>{{ performanceStats.bitrateMbps.toFixed(1) }} Mbps</dd></div>
        <div><dt>实际网速</dt><dd>{{ performanceStats.dataRateKBps.toFixed(1) }} KB/s</dd></div>
        <div><dt>ICE RTT</dt><dd>{{ duration(performanceStats.rttMs) }}</dd></div>
        <div><dt>端到端</dt><dd>{{ duration(performanceStats.endToEndMs) }}</dd></div>
        <div><dt>捕获到接收</dt><dd>{{ duration(performanceStats.captureToReceiveMs) }}</dd></div>
        <div><dt>接收到呈现</dt><dd>{{ duration(performanceStats.receiveToPresentMs) }}</dd></div>
        <div><dt>解码耗时</dt><dd>{{ duration(performanceStats.decodeMs) }}</dd></div>
        <div><dt>本周期恢复</dt><dd>{{ performanceStats.recoveryEvents }}</dd></div>
      </dl>
      <slot v-if="!mobileToolbarHidden" name="audio" />
      <slot v-if="!mobileToolbarHidden" name="files" />
      <div v-show="!mobileToolbarHidden" class="mobile-controls" :class="{ expanded: showMobilePanel || showMobileKeyboard }">
        <div class="mobile-quick-actions">
          <div class="touch-mode-switch" role="group" aria-label="触控方式">
            <button
              type="button"
              :class="{ active: touchMode === 'trackpad' }"
              @click="emit('touchMode', 'trackpad')"
            >触控板</button>
            <button
              type="button"
              :class="{ active: touchMode === 'direct' }"
              @click="emit('touchMode', 'direct')"
            >直触</button>
          </div>
          <button
            type="button"
            :class="{ active: showMobileKeyboard }"
            @click="toggleMobileKeyboard"
          >键盘</button>
          <button type="button" :class="{ active: showMobilePanel }" @click="toggleMobilePanel">更多</button>
          <button type="button" @click="hideMobileToolbar">隐藏</button>
          <button type="button" class="mobile-stop" @click="emit('stop')">断开</button>
        </div>
        <div v-show="showMobilePanel" class="mobile-panel">
          <p class="touch-help">
            {{ touchMode === 'trackpad'
              ? '单指移动/点击 · 双击拖动 · 双指滚动/缩放；放大后拖动画面 · 双指轻点右键'
              : '点击定位 · 按住拖动；可用键盘面板中的右键按钮' }}
          </p>
          <div class="mobile-display-actions">
            <button type="button" @click="emit('fullscreen')">{{ fullscreenActive ? '退出全屏' : '全屏' }}</button>
            <button type="button" :class="{ active: orientationLocked }" @click="emit('orientation')">横屏</button>
            <button type="button" :class="{ active: wakeLockEnabled }" @click="emit('wakeLock')">常亮</button>
            <button type="button" :class="{ active: showPerformance }" @click="showPerformance = !showPerformance">性能</button>
            <button type="button" :disabled="viewportZoom <= 1" @click="emit('resetViewport')">
              画面 {{ Math.round(viewportZoom * 100) }}%
            </button>
          </div>
        </div>
        <div v-show="showMobileKeyboard" class="mobile-keyboard">
          <input
            ref="mobileInput"
            type="text"
            inputmode="text"
            enterkeyhint="enter"
            autocomplete="off"
            autocapitalize="off"
            autocorrect="off"
            spellcheck="false"
            :placeholder="pairedText ? '在此输入并提交文字' : '在此输入英文和常用符号'"
            aria-label="发送文字到远程电脑"
            @beforeinput="handleBeforeInput"
            @compositionstart="handleCompositionStart"
            @compositionend="handleCompositionEnd"
            @input="clearMobileInput"
            @keydown="handleMobileKeyDown"
            @keyup.stop
          >
          <div class="virtual-key-grid modifiers">
            <button
              v-for="key in modifierKeys"
              :key="key.code"
              type="button"
              :class="{ active: activeModifiers.includes(key.code) }"
              @click="emit('virtualModifier', key.code)"
            >{{ key.label }}</button>
          </div>
          <div class="virtual-key-grid">
            <button
              v-for="key in functionKeys"
              :key="key.code"
              type="button"
              @click="emit('virtualKey', key.code)"
            >{{ key.label }}</button>
            <button type="button" @click="emit('virtualMouse', 'left')">左键</button>
            <button type="button" @click="emit('virtualMouse', 'right')">右键</button>
          </div>
        </div>
      </div>
    </div>
  </section>
</template>
