// @vitest-environment happy-dom
import { afterEach, expect, test, vi } from 'vitest';
import { createApp, nextTick } from 'vue';
import AccountPanel from '../src/components/AccountPanel.vue';

let app;
afterEach(() => {
  app.unmount();
  document.body.replaceChildren();
});

function mount() {
  const events = { onLogin: vi.fn(), onLoginOther: vi.fn(), onCreate: vi.fn(), onRecover: vi.fn(), onClearError: vi.fn() };
  app = createApp(AccountPanel, { busy: false, error: '', ...events });
  app.mount(document.body.appendChild(document.createElement('div')));
  return events;
}
const button = (text) => [...document.querySelectorAll('button')].find((item) => item.textContent.includes(text));

test('recovery opens an input without invoking authentication, and back clears it', async () => {
  const events = mount();
  button('使用账号恢复码').click();
  await nextTick();
  await nextTick();
  const input = document.querySelector('input');
  expect(document.activeElement).toBe(input);
  expect(events.onClearError).toHaveBeenCalledOnce();
  expect(events.onLogin).not.toHaveBeenCalled();
  expect(events.onLoginOther).not.toHaveBeenCalled();
  expect(events.onCreate).not.toHaveBeenCalled();
  expect(events.onRecover).not.toHaveBeenCalled();
  expect(button('在本机创建通行密钥').disabled).toBe(true);
  input.value = '  RM1-example  ';
  input.dispatchEvent(new Event('input'));
  await nextTick();
  button('在本机创建通行密钥').click();
  expect(events.onRecover).toHaveBeenCalledWith('RM1-example');
  button('返回登录').click();
  await nextTick();
  button('使用账号恢复码').click();
  await nextTick();
  expect(document.querySelector('input').value).toBe('');
});

test('login, other passkey and account creation remain independent actions', () => {
  const events = mount();
  button('使用通行密钥登录').click();
  button('使用其他通行密钥').click();
  button('创建新账号').click();
  expect(events.onLogin).toHaveBeenCalledOnce();
  expect(events.onLoginOther).toHaveBeenCalledOnce();
  expect(events.onCreate).toHaveBeenCalledOnce();
  expect(events.onRecover).not.toHaveBeenCalled();
});
