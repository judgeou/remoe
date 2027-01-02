<script setup lang="ts">
import { VIDEO_CODECS } from '../core/video-codecs.js';
import VideoCodecHint from './VideoCodecHint.vue';
import { ref } from 'vue';
import { canSetHostConnectionPolicy, isConnectionPolicy, type ConnectionPolicy, type HostSummary, type PasskeySummary } from '../api';

defineProps<{
  hosts: HostSummary[];
  passkeys: PasskeySummary[];
  accountId: string | null;
  busy: boolean;
  error: string;
}>();

const emit = defineEmits<{
  connect: [id: string, receiveAudio: boolean];
  refresh: [];
  logout: [];
  pair: [code: string, name: string];
  addPasskey: [];
  rotateRecovery: [];
  rename: [id: string, name: string];
  remove: [id: string];
  connectionPolicy: [id: string, policy: ConnectionPolicy];
}>();

const fps = defineModel<number>('fps', { required: true });
const videoCodec = defineModel<keyof typeof VIDEO_CODECS>('videoCodec', { default: 'auto' });
const bitrate = defineModel<number>('bitrate', { required: true });
const rateControl = defineModel<'cbr' | 'fixed-quality'>('rateControl', { required: true });
const quality = defineModel<number>('quality', { required: true });
const scale = defineModel<number>('scale', { required: true });
const audioBitrate = defineModel<number>('audioBitrate', { default: 96 });

const pairingCode = ref('');
const hostName = ref('');

function relativeTime(timestamp: number | null) {
  if (!timestamp) return '从未上线';
  const seconds = Math.max(0, Math.round((Date.now() - timestamp) / 1000));
  if (seconds < 60) return '刚刚在线';
  if (seconds < 3600) return `${Math.floor(seconds / 60)} 分钟前`;
  if (seconds < 86400) return `${Math.floor(seconds / 3600)} 小时前`;
  return `${Math.floor(seconds / 86400)} 天前`;
}

function editName(host: HostSummary) {
  const value = window.prompt('设备名称', host.name)?.trim();
  if (value && value !== host.name) emit('rename', host.id, value);
}

function removeHost(host: HostSummary) {
  if (window.confirm(`删除“${host.name}”？之后可以在 Host 本机重新配对。`)) emit('remove', host.id);
}

function changeConnectionPolicy(host: HostSummary, event: Event) {
  const select = event.currentTarget as HTMLSelectElement;
  const next = select.value;
  // Keep the displayed selection at the server's last confirmed value while saving.
  select.value = displayedConnectionPolicy(host);
  if (canSetHostConnectionPolicy(host, next) && next !== host.connectionPolicy) emit('connectionPolicy', host.id, next);
}

function displayedConnectionPolicy(host: HostSummary) {
  return canSetHostConnectionPolicy(host, host.connectionPolicy) ? host.connectionPolicy : '';
}
</script>

<template>
  <section class="device-panel">
    <div class="dashboard-title">
      <div>
        <p class="eyebrow">REMOE · MY DEVICES</p>
        <h1>我的电脑</h1>
      </div>
      <div class="inline-actions">
        <button class="secondary small" :disabled="busy" @click="emit('refresh')">刷新</button>
        <button class="text-button" :disabled="busy" @click="emit('logout')">退出</button>
      </div>
    </div>

    <p v-if="error" class="notice error">{{ error }}</p>
    <div v-if="hosts.length" class="host-list">
      <article v-for="host in hosts" :key="host.id" class="host-card">
        <span class="presence" :class="{ online: host.online }" aria-hidden="true" />
        <div class="host-copy">
          <strong>{{ host.name }}</strong>
          <span>{{ host.online ? '在线' : relativeTime(host.lastSeenAt) }}</span>
        </div>
        <div class="host-connect-actions">
          <button type="button" :disabled="busy || !host.online" @click="emit('connect', host.id, false)">连接</button>
          <button type="button" class="secondary" :disabled="busy || !host.online"
            @click="emit('connect', host.id, true)">带声音</button>
        </div>
        <button class="icon-button" title="重命名" :disabled="busy" @click="editName(host)">✎</button>
        <button class="icon-button danger" title="删除" :disabled="busy" @click="removeHost(host)">×</button>
        <div v-if="isConnectionPolicy(host.connectionPolicy)" class="connection-policy">
          <label>
            <span>连接策略</span>
            <select :value="displayedConnectionPolicy(host)" :disabled="busy"
              :aria-describedby="`connection-policy-${host.id}`" @change="changeConnectionPolicy(host, $event)">
              <option v-if="displayedConnectionPolicy(host) === ''" value="" disabled>无法显示当前策略</option>
              <option value="protect">保护当前连接</option>
              <option value="replace">允许新连接接管</option>
              <option v-if="host.supportsTakeoverConfirmation === true" value="takeover">每次确认后接管</option>
            </select>
          </label>
          <p :id="`connection-policy-${host.id}`">
            仅对同账号主动发起的下次连接生效；接管会断开旧连接、作废旧邀请，修改设置本身不会断开。
          </p>
        </div>
      </article>
    </div>
    <p v-else class="empty-state">还没有配对 Host。启动 remoe_host 后，把它打印的配对码填到下面。</p>

    <div class="settings dashboard-settings">
      <label><span>视频编码</span><select v-model="videoCodec">
        <option v-for="(name, key) in VIDEO_CODECS" :key="key" :value="key">{{ name }}</option>
      </select></label>
      <label><span>FPS</span><input v-model.number="fps" type="number" min="1" max="240"></label>
      <label><span>码控</span><select v-model="rateControl"><option value="cbr">CBR</option><option value="fixed-quality">固定质量</option></select></label>
      <label v-if="rateControl === 'cbr'"><span>网络 Mbps</span><input v-model.number="bitrate" type="number" min="1" max="1000"></label>
      <label v-if="rateControl === 'fixed-quality'"><span>质量（小=好）</span><input v-model.number="quality" type="number" min="1" max="51"></label>
      <label><span>缩放 %</span><input v-model.number="scale" type="number" min="10" max="100"></label>
      <label><span>Opus kbps</span><input v-model.number="audioBitrate" type="number" min="6" max="510" step="1"></label>
      <VideoCodecHint :preference="videoCodec" :fps="fps" />
    </div>

    <form class="pair-form" @submit.prevent="emit('pair', pairingCode, hostName)">
      <h2>添加 Host</h2>
      <div class="pair-fields">
        <label><span>配对码</span><input v-model.trim="pairingCode" placeholder="ABCD-EFGH" required></label>
        <label><span>设备名称</span><input v-model.trim="hostName" placeholder="家里电脑"></label>
        <button :disabled="busy || !pairingCode">添加</button>
      </div>
    </form>

    <details class="security-panel">
      <summary>账号与恢复</summary>
      <p>账号 <code>{{ accountId?.slice(0, 8) }}</code> · 已注册 {{ passkeys.length }} 个 passkey。恢复码丢失时，仍可在 Host 本机使用 <code>--repair</code>。</p>
      <div class="inline-actions">
        <button class="secondary small" :disabled="busy" @click="emit('addPasskey')">添加 passkey</button>
        <button class="secondary small" :disabled="busy" @click="emit('rotateRecovery')">生成新恢复码</button>
      </div>
    </details>
  </section>
</template>

<style scoped>
.host-connect-actions { display: flex; gap: 6px; }
.connection-policy { grid-column: 1 / -1; display: flex; flex-wrap: wrap; align-items: end; gap: 8px 12px; }
.connection-policy label { flex: 0 0 auto; }
.connection-policy p { flex: 1 1 240px; margin: 0; color: #9aa7b5; font-size: 13px; }
</style>
