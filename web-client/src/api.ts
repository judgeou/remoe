import { startAuthentication, startRegistration } from '@simplewebauthn/browser';
import type {
  PublicKeyCredentialCreationOptionsJSON,
  PublicKeyCredentialRequestOptionsJSON,
} from '@simplewebauthn/browser';

export type ConnectionPolicy = 'protect' | 'replace' | 'takeover';

export function isConnectionPolicy(value: unknown): value is ConnectionPolicy {
  return value === 'protect' || value === 'replace' || value === 'takeover';
}

export interface HostSummary {
  id: string;
  name: string;
  online: boolean;
  lastSeenAt: number | null;
  connectionPolicy?: ConnectionPolicy;
  supportsTakeoverConfirmation?: true;
}

export function canSetHostConnectionPolicy(host: HostSummary | undefined, value: unknown): value is ConnectionPolicy {
  return isConnectionPolicy(host?.connectionPolicy) && isConnectionPolicy(value) &&
    (value !== 'takeover' || host?.supportsTakeoverConfirmation === true);
}

export interface PasskeySummary {
  id: string;
  createdAt: number;
  lastUsedAt: number | null;
  backedUp: boolean;
}

export interface AccountState {
  authenticated: boolean;
  accountId: string | null;
  hosts: HostSummary[];
  passkeys: PasskeySummary[];
}

export interface CredentialActionResult {
  credentialStored: boolean;
}

export type AndroidBindingStatus =
  | 'created' | 'claimed' | 'approved' | 'rejected' | 'expired';

export interface AndroidBindingStart {
  bindingId: string;
  qrUri: string;
  expiresAt: number;
}

export interface AndroidBindingState {
  bindingId: string;
  status: AndroidBindingStatus;
  expiresAt: number;
  deviceName?: string;
  deviceModel?: string;
  comparisonCode?: string;
}

export interface RegistrationResult extends CredentialActionResult {
  verified: boolean;
  recoveryCode: string | null;
}

const errorMessages: Record<string, string> = {
  'Authentication required': '请先使用 passkey 登录',
  'Recovery code is invalid': '恢复码无效',
  'Recovery code has already been used': '这个恢复码已经使用过，请使用最新恢复码',
  'Authentication ceremony expired': '验证已超时，请重试',
  'Host is offline': 'Host 当前离线',
  'Host is already in use': 'Host 正在被连接',
  'Host not found': '找不到这台 Host',
  'Pairing code is invalid or expired': '配对码无效或已经过期',
  'The last passkey cannot be removed': '不能删除账号最后一个 passkey',
  'Passkey is not registered': '当前通行密钥未在本站注册，请使用其他通行密钥或账号恢复码。',
  'Binding cannot be changed in its current state': '绑定状态已改变，请重新开始',
  'Binding not found': '找不到这次绑定，请重新开始',
};

const credentialIdsKey = 'remoe_credential_ids';
const activeCredentialIdKey = 'remoe_active_credential_id';
const compatibilityModeKey = 'remoe_webauthn_compatibility';
const credentialIdPattern = /^[A-Za-z0-9_-]{16,1400}$/;

function storedCredentialIds(): string[] {
  try {
    const value = JSON.parse(localStorage.getItem(credentialIdsKey) ?? '[]');
    if (!Array.isArray(value)) return [];
    return [...new Set(value)]
      .filter((id): id is string => typeof id === 'string' && credentialIdPattern.test(id))
      .slice(-32);
  } catch {
    return [];
  }
}

function activeCredentialIds(): string[] {
  try {
    const active = localStorage.getItem(activeCredentialIdKey);
    if (active && credentialIdPattern.test(active)) return [active];
  } catch {
    return [];
  }
  const stored = storedCredentialIds();
  return stored.length ? [stored.at(-1)!] : [];
}

function rememberCredentialId(id: string): boolean {
  if (!credentialIdPattern.test(id)) return false;
  try {
    localStorage.setItem(credentialIdsKey,
      JSON.stringify([...new Set([...storedCredentialIds(), id])].slice(-32)));
    localStorage.setItem(activeCredentialIdKey, id);
    return localStorage.getItem(activeCredentialIdKey) === id && storedCredentialIds().includes(id);
  } catch {
    // Private browsing or storage policy may make localStorage unavailable.
    return false;
  }
}

function prefersCompatibilityMode(): boolean {
  try {
    return localStorage.getItem(compatibilityModeKey) === 'true';
  } catch {
    return false;
  }
}

function rememberCompatibilityMode() {
  try {
    localStorage.setItem(compatibilityModeKey, 'true');
  } catch {
    // The current attempt can still continue without remembering the preference.
  }
}

function isCredentialManagerFailure(error: unknown): boolean {
  if (!(error instanceof Error)) return false;
  const cause = error.cause instanceof Error ? error.cause : null;
  return [error, cause].some((candidate) => candidate?.name === 'NotReadableError' &&
    candidate.message.toLowerCase().includes('credential manager'));
}

function isPreviouslyRegistered(error: unknown): boolean {
  if (!(error instanceof Error)) return false;
  const candidate = error as Error & { code?: string };
  return candidate.code === 'ERROR_AUTHENTICATOR_PREVIOUSLY_REGISTERED' ||
    candidate.name === 'InvalidStateError' ||
    (candidate.cause instanceof Error && candidate.cause.name === 'InvalidStateError');
}

function readableRegistrationError(error: unknown): Error {
  if (isPreviouslyRegistered(error)) {
    return new Error('这台设备已有该账号的 passkey，请直接使用 passkey 登录');
  }
  return error instanceof Error ? error : new Error(String(error));
}

async function requestJson(path: string, init: RequestInit) {
  const response = await fetch(path, {
    ...init,
    credentials: 'same-origin',
    headers: init.body ? { 'content-type': 'application/json', ...init.headers } : init.headers,
  });
  const body = await response.json().catch(() => ({}));
  return { response, body };
}

async function request<T>(path: string, init: RequestInit = {}, expectedStatus?: number): Promise<T> {
  const { response, body } = await requestJson(path, init);
  if (!response.ok) {
    const message = body.error || `请求失败 (${response.status})`;
    throw new Error(errorMessages[message] ?? message);
  }
  if (expectedStatus !== undefined && response.status !== expectedStatus) {
    throw new Error('服务返回了非预期的状态');
  }
  return body as T;
}

export async function getAccount(): Promise<AccountState> {
  const result = await request<Partial<AccountState>>('/api/account', { cache: 'no-store' });
  const authenticated = result.authenticated === true;
  return {
    authenticated,
    accountId: authenticated && typeof result.accountId === 'string' && result.accountId.trim() ? result.accountId : null,
    hosts: (result.hosts ?? []).map(({ connectionPolicy, supportsTakeoverConfirmation, ...host }) => ({
      ...host,
      ...(isConnectionPolicy(connectionPolicy) ? { connectionPolicy } : {}),
      ...(supportsTakeoverConfirmation === true ? { supportsTakeoverConfirmation: true as const } : {}),
    })),
    passkeys: result.passkeys ?? [],
  };
}

async function authenticate(credentialIds: string[]): Promise<CredentialActionResult> {
  const options = await request<PublicKeyCredentialRequestOptionsJSON>('/api/auth/login/options', {
    method: 'POST', body: JSON.stringify({ credentialIds }),
  });
  const credential = await startAuthentication({ optionsJSON: options }).catch((error: unknown) => {
    if (error instanceof Error && (error.name === 'NotAllowedError' ||
        (error.cause instanceof Error && error.cause.name === 'NotAllowedError'))) {
      throw new Error('未完成通行密钥验证。请重试；如果换了电脑，也可以使用账号恢复码登录。');
    }
    throw error;
  });
  await request('/api/auth/login/verify', { method: 'POST', body: JSON.stringify(credential) });
  return { credentialStored: rememberCredentialId(credential.id) };
}

async function finishRegistration(
  optionsPath: string, body?: object, loginOnDuplicate = false,
): Promise<RegistrationResult> {
  const optionsFor = (compatibilityMode: boolean) =>
    request<PublicKeyCredentialCreationOptionsJSON>(optionsPath, {
      method: 'POST', body: JSON.stringify({ ...body, compatibilityMode }),
    });
  let compatibilityMode = prefersCompatibilityMode();
  let options = await optionsFor(compatibilityMode);
  let credential;
  try {
    try {
      credential = await startRegistration({ optionsJSON: options });
    } catch (error) {
      if (compatibilityMode || !isCredentialManagerFailure(error)) throw error;
      compatibilityMode = true;
      rememberCompatibilityMode();
      options = await optionsFor(true);
      credential = await startRegistration({ optionsJSON: options });
    }
  } catch (error) {
    if (!loginOnDuplicate || !isPreviouslyRegistered(error)) {
      throw readableRegistrationError(error);
    }
    const authentication = await authenticate((options.excludeCredentials ?? []).map(({ id }) => id));
    return { verified: true, recoveryCode: null, ...authentication };
  }
  const result = await request<{ verified: boolean; recoveryCode: string | null }>(
    '/api/auth/register/verify', {
    method: 'POST', body: JSON.stringify(credential),
  });
  const credentialStored = rememberCredentialId(credential.id);
  if (compatibilityMode) rememberCompatibilityMode();
  return { ...result, credentialStored };
}

export const createAccount = () => finishRegistration('/api/auth/register/options');
export const addPasskey = () => finishRegistration('/api/auth/register/options');
export const recoverAccount = (code: string) =>
  finishRegistration('/api/recovery/options', { code }, true);

export const login = () => authenticate(activeCredentialIds());

export const loginWithOtherPasskey = () => authenticate(storedCredentialIds());

export const logout = () => request('/api/auth/logout', { method: 'POST', body: '{}' });

export const authorizeNativeClient = (code: string) =>
  request<{ authorized: boolean; clientName: string }>('/api/client/device/authorize', {
    method: 'POST', body: JSON.stringify({ code }),
  });

export const getNativeClientAuthorization = (code: string) =>
  request<{ userCode: string; clientName: string; expiresAt: number }>(
    `/api/client/device/authorization?code=${encodeURIComponent(code)}`);

export const pairHost = (code: string, name: string) =>
  request('/api/hosts/pair', { method: 'POST', body: JSON.stringify({ code, name }) });

type ConnectIntent = 'manual' | 'reconnect';
type HostConnection = { kind: 'invite'; invite: string } | { kind: 'confirm-takeover'; takeoverId: string };
const takeoverIdPattern = /^[A-Za-z0-9_-]{32}$/;

function isTakeoverId(value: unknown): value is string {
  return typeof value === 'string' && value.length === 32 && takeoverIdPattern.test(value);
}

export const hostBusyMessage = errorMessages['Host is already in use'];

export async function connectHost(id: string, intent: ConnectIntent): Promise<HostConnection> {
  const manual = intent === 'manual';
  const { response, body } = await requestJson(`/api/hosts/${encodeURIComponent(id)}/connect`, {
    method: 'POST', body: '{}',
    ...(manual ? {} : { headers: { 'X-Remoe-Reconnect': '1' } }),
  }).catch(() => { throw new Error('未能连接设备，请重试'); });
  if (response.status === 200 && typeof body?.invite === 'string' && body.invite.trim()) {
    return { kind: 'invite', invite: body.invite };
  }
  if (response.status === 409 && body?.error === 'Host is already in use') {
    if (manual && isTakeoverId(body.takeoverId)) {
      return { kind: 'confirm-takeover', takeoverId: body.takeoverId };
    }
    throw new Error(hostBusyMessage);
  }
  if (response.status === 409 && body?.error === 'Host is offline') throw new Error(errorMessages['Host is offline']);
  if (response.status === 401) throw new Error(errorMessages['Authentication required']);
  if (response.status === 404) throw new Error(errorMessages['Host not found']);
  throw new Error('未能连接设备，请重试');
}

export const takeoverRetryMessage = '无法确认接管：确认可能已过期或登录、连接状态已变化，请重新点击连接重试。';

export class TakeoverRequestError extends Error {}

export async function takeoverHost(id: string, takeoverId: string): Promise<string> {
  if (isTakeoverId(takeoverId)) {
    const result = await requestJson(`/api/hosts/${encodeURIComponent(id)}/takeover`, {
      method: 'POST', body: JSON.stringify({ takeoverId }), redirect: 'error',
    }).catch(() => null);
    if (result) {
      const { response, body } = result;
      if (response.status === 200 && typeof body?.invite === 'string' && body.invite.trim()) return body.invite;
      if (response.status === 409) {
        throw new TakeoverRequestError('无法确认接管：确认已过期或当前连接已变化，未接管，请重新点击连接重试。');
      }
      if (response.status === 404 && (!body?.error || body.error === 'Not found')) {
        throw new TakeoverRequestError('无法确认接管：服务器不支持接管，请重新点击连接重试。');
      }
    }
  }
  throw new TakeoverRequestError(takeoverRetryMessage);
}

export async function setHostConnectionPolicy(id: string, connectionPolicy: ConnectionPolicy): Promise<ConnectionPolicy> {
  if (!isConnectionPolicy(connectionPolicy)) throw new Error('无效的连接策略');
  try {
    const result = await request<{ connectionPolicy: unknown }>(`/api/hosts/${encodeURIComponent(id)}/connection-policy`, {
      method: 'POST', body: JSON.stringify({ connectionPolicy }),
    }, 200);
    if (result?.connectionPolicy === connectionPolicy) return connectionPolicy;
  } catch { /* Do not propagate arbitrary server response text into the UI. */ }
  throw new Error('未能确认连接策略已保存，请刷新设备列表后重试');
}

export async function rotateRecoveryCode(): Promise<string> {
  const result = await request<{ recoveryCode: string }>('/api/recovery/rotate', {
    method: 'POST', body: '{}',
  });
  return result.recoveryCode;
}

export const renameHost = (id: string, name: string) =>
  request(`/api/hosts/${encodeURIComponent(id)}`, {
    method: 'PATCH', body: JSON.stringify({ name }),
  });

export const deleteHost = (id: string) =>
  request(`/api/hosts/${encodeURIComponent(id)}`, { method: 'DELETE' });

export const startAndroidBinding = () =>
  request<AndroidBindingStart>('/api/android/bind/start', { method: 'POST', body: '{}' });

export const getAndroidBinding = (bindingId: string) =>
  request<AndroidBindingState>(
    `/api/android/bind/status?id=${encodeURIComponent(bindingId)}`);

export const decideAndroidBinding = (bindingId: string, approve: boolean) =>
  request<AndroidBindingState>(`/api/android/bind/${approve ? 'approve' : 'reject'}`, {
    method: 'POST', body: JSON.stringify({ bindingId }),
  });
