<script setup lang="ts">
import { nextTick, ref } from 'vue';

defineProps<{ busy: boolean; error: string }>();
const emit = defineEmits<{
  login: [];
  loginOther: [];
  create: [];
  recover: [code: string];
  clearError: [];
}>();

const recovering = ref(false);
const recoveryCode = ref('');
const codeInput = ref<HTMLInputElement>();
const recoveryButton = ref<HTMLButtonElement>();

async function showRecovery(open: boolean) {
  emit('clearError');
  recoveryCode.value = '';
  recovering.value = open;
  await nextTick();
  (open ? codeInput : recoveryButton).value?.focus();
}
</script>

<template>
  <section class="account-panel">
    <div class="welcome">
      <div class="brand">
        <svg viewBox="0 0 32 32" aria-hidden="true">
          <rect x="2" y="4" width="28" height="21" rx="6"/><path d="M11 29h10M16 25v4M10 15h12m-5-5 5 5-5 5"/>
        </svg>
        remoe
      </div>
      <h1>你的远程电脑</h1>
      <img src="./remote-devices.svg" alt="" width="360" height="204">
      <aside>
        <strong>只想添加一台电脑？</strong>
        <p>在已登录的网页打开「我的电脑 → 添加 Host」，输入新电脑上的配对码，无需创建新账号。</p>
      </aside>
    </div>
    <div class="access">
      <template v-if="!recovering">
        <h2>登录已有账号</h2>
        <p>使用 Windows Hello、手机或安全密钥验证身份。</p>
        <p v-if="error" class="notice error" role="alert">{{ error }}</p>
        <button class="primary" :disabled="busy" @click="emit('login')">
          <svg viewBox="0 0 24 24" aria-hidden="true">
            <circle cx="8" cy="12" r="5"/><path d="M13 12h9m-2 0v4m-4-4v3"/>
          </svg>
          使用通行密钥登录
        </button>
        <div class="divider">其他登录方式</div>
        <button class="choice" :disabled="busy" @click="emit('loginOther')">
          <svg viewBox="0 0 24 24" aria-hidden="true">
            <circle cx="9" cy="8" r="4"/><path d="M2 20v-1a7 6 0 0 1 11-5m2 3h7m-3-3 3 3-3 3"/>
          </svg>
          使用其他通行密钥
        </button>
        <button ref="recoveryButton" class="choice" :disabled="busy" @click="showRecovery(true)">
          <svg viewBox="0 0 24 24" aria-hidden="true">
            <path d="M12 2 3 6v6q0 6 9 10 9-4 9-10V6zM8 12l3 3 5-6"/>
          </svg>
          使用账号恢复码
          <span>换电脑登录</span>
        </button>
        <div class="signup">第一次使用？
          <button :disabled="busy" @click="emit('create')">创建新账号</button>
        </div>
      </template>
      <template v-else>
        <button class="back" :disabled="busy" @click="showRecovery(false)">
          <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M20 12H4m7-7-7 7 7 7"/></svg>
          返回登录
        </button>
        <h2>使用账号恢复码</h2>
        <p>为已有账号在这台电脑上创建通行密钥，原电脑仍可登录。</p>
        <form @submit.prevent="!busy && recoveryCode && emit('recover', recoveryCode)">
          <label>
            <span>账号恢复码</span>
            <input ref="codeInput" v-model.trim="recoveryCode" type="password" autocomplete="off"
              placeholder="RM1-…" :disabled="busy" required>
          </label>
          <p v-if="error" class="notice error" role="alert">{{ error }}</p>
          <button class="primary" :disabled="busy || !recoveryCode">在本机创建通行密钥</button>
        </form>
        <aside>
          <strong>找不到恢复码？</strong>
          <p>在已登录的网页打开「账号与恢复 → 生成新恢复码」。生成后旧码失效，请妥善保存新码。</p>
        </aside>
      </template>
    </div>
  </section>
</template>

<style scoped>
.account-panel {
  display: grid;
  grid-template-columns: 44% 1fr;
  max-width: 936px;
  margin: clamp(0px, 12vh - 60px, 90px) auto 0;
  border: 1px solid #29363e;
  border-radius: 24px;
  background: #10161e;
  box-shadow: 0 20px 70px #0004;
  overflow: hidden;
}
.welcome, .access { min-width: 0; padding: clamp(28px, 4vw, 48px); }
.welcome {
  display: flex; flex-direction: column;
  background: radial-gradient(ellipse at 70% 40%, #16464488, transparent 70%), #0d2126;
  border-right: 1px solid #254046;
}
.brand { display: flex; align-items: center; gap: 10px; font-size: 24px; font-weight: 750; letter-spacing: -.04em; }
svg { width: 21px; height: 21px; fill: none; stroke: currentColor; stroke-width: 1.8; stroke-linecap: round; stroke-linejoin: round; }
.brand svg { color: #49dcaf; width: 30px; height: 30px; stroke-width: 2.4; }
h1 { margin: 30px 0 0; font-size: clamp(32px, 3.2vw, 40px); letter-spacing: 0; line-height: 1.25; }
.welcome img { width: 100%; height: auto; margin: auto; padding: 18px 0 25px; }
aside { font-size: 15px; color: #ddf7f0; }
p { color: #a9b7c6; font-size: 14px; line-height: 1.7; margin: 8px 0 0; }
.welcome p { color: #aec8ca; }
.access { display: flex; flex-direction: column; justify-content: center; }
h2 { font-size: 27px; margin: 0; line-height: 1.35; }
button { display: flex; align-items: center; justify-content: center; gap: 10px; font: inherit; font-size: 15px; font-weight: 600; min-height: 48px; }
button:focus-visible { outline: 2px solid #49dcaf; outline-offset: 3px; }
.primary { width: 100%; margin-top: 24px; }
.primary:hover:enabled { background: #70ebc5; }
.divider { display: flex; align-items: center; gap: 14px; margin: 24px 0 16px; color: #91a1b3; font-size: 13px; }
.divider::before, .divider::after { content: ''; flex: 1; height: 1px; background: #2a3642; }
.choice { justify-content: flex-start; background: #18212c; border: 1px solid #324150; color: #e6edf5; min-height: 56px; gap: 13px; }
.choice + .choice { margin-top: 12px; }
.choice svg { color: #8de5cb; }
.choice span { margin-left: auto; font-size: 12px; color: #aab9ca; font-weight: 400; }
.choice::after { content: ''; margin-left: auto; width: 7px; height: 7px; border: solid #94a6b8; border-width: 1.5px 1.5px 0 0; transform: rotate(45deg); }
.choice:has(span)::after { margin-left: 0; }
.choice:hover:enabled { background: #1d2c37; border-color: #5aae9b; }
.signup { margin-top: 18px; display: flex; align-items: center; justify-content: center; color: #a9b7c6; font-size: 14px; }
.signup button, .back { background: transparent; padding: 0 4px; color: #63e0b9; font-size: 14px; }
.signup button:hover, .back:hover { text-decoration: underline; }
.back { align-self: flex-start; margin: -12px 0 10px; padding-left: 0; }
.back svg { width: 17px; }
form { background: none; border: none; padding: 0; margin: 24px 0; }
input { min-height: 48px; }
form .primary { margin-top: 16px; }
.access aside { padding: 16px; background: #19242e; border-radius: 10px; font-size: 14px; }
.access aside p { font-size: 13px; margin-top: 4px; }
.notice { margin-top: 16px; overflow-wrap: anywhere; }
@media (max-width: 760px) {
  .account-panel { grid-template-columns: 1fr; max-width: 480px; margin: 0 auto; border-radius: 16px; }
  .welcome, .access { padding: 22px; }
  .welcome { border-right: 0; border-bottom: 1px solid #254046; }
  .welcome img, h1 { display: none; }
  .welcome aside { margin-top: 14px; font-size: 14px; }
  .welcome p { font-size: 13px; margin-top: 4px; }
  .choice { padding: 10px 12px; gap: 8px; }
  h2 { font-size: 23px; }
  .signup { margin: 10px 0 -8px; }
}
@media (max-width: 380px) { .choice span { display: none; } }
</style>
