const API_KEY_NAME = 'relay-admin-token';
const $ = (id) => document.getElementById(id);
const state = { devices: [], health: null, loading: false };
let toastTimer;

function apiKey() { return sessionStorage.getItem(API_KEY_NAME) || ''; }
function escapeHtml(value) { return String(value == null ? '' : value).replace(/[&<>"']/g, (c) => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c])); }
function showToast(message) { const el = $('toast'); el.textContent = message; el.classList.add('show'); clearTimeout(toastTimer); toastTimer = setTimeout(() => el.classList.remove('show'), 2600); }
function fmtTime(value) { if (!value) return '—'; const date = new Date(value); return Number.isNaN(date.valueOf()) ? escapeHtml(value) : date.toLocaleString('zh-CN', { month:'2-digit', day:'2-digit', hour:'2-digit', minute:'2-digit' }); }
function isOnline(device) { return device.online === true || device.status === 'online' || device.status === 'connected'; }
function renderDevices() {
  const query = $('device-search').value.trim().toLowerCase();
  const devices = state.devices.filter((d) => (String(d.name || '') + ' ' + String(d.id || d.device_id || '') + ' ' + String(d.os || '')).toLowerCase().includes(query));
  $('device-count').textContent = state.devices.length; $('nav-device-count').textContent = state.devices.length; $('table-summary').textContent = '显示 ' + devices.length + ' / ' + state.devices.length + ' 台设备';
  if (!devices.length) {
    $('device-rows').innerHTML = '<tr class="empty-row"><td colspan="7"><span class="empty-icon">▦</span><b>' + (query ? '没有匹配的设备' : '还没有设备') + '</b><span>' + (query ? '尝试其他名称或设备 ID。' : '安装客户端并登录后，设备会显示在这里。') + '</span>' + (query ? '' : '<button id="empty-add-device">＋ 添加设备</button>') + '</td></tr>';
    const add = $('empty-add-device'); if (add) add.addEventListener('click', () => $('add-dialog').showModal()); return;
  }
  $('device-rows').innerHTML = devices.map((d) => {
    const online = isOnline(d), id = d.id || d.device_id || '—', mode = d.connection_type || d.connection || d.mode || '—';
    const direct = /direct|p2p/i.test(mode), latency = Number(d.latency_ms != null ? d.latency_ms : d.rtt_ms);
    return '<tr><td><div class="device-cell"><span class="device-os">' + escapeHtml(String(d.os || 'PC').slice(0,2).toUpperCase()) + '</span><span><b>' + escapeHtml(d.name || id) + '</b><small>' + escapeHtml(id) + '</small></span></div></td><td><span class="status-pill ' + (online ? 'online' : 'offline') + '"><i></i>' + (online ? '在线' : '离线') + '</span></td><td><span class="connection-label ' + (direct ? 'direct' : '') + '">' + escapeHtml(mode) + '</span></td><td>' + (Number.isFinite(latency) ? latency + ' ms' : '—') + '</td><td>' + escapeHtml(d.resolution || '—') + '</td><td>' + fmtTime(d.last_seen || d.last_seen_at || d.updated_at) + '</td><td><button class="row-menu" aria-label="设备操作">···</button></td></tr>';
  }).join('');
}
function applyHealth(health) {
  state.health = health || {};
  const active = Number(health.active_sessions != null ? health.active_sessions : (health.sessions_active || 0));
  document.querySelector('.chart-area').classList.toggle('no-metrics', active === 0);
  const direct = Number(health.direct_sessions != null ? health.direct_sessions : (health.p2p_sessions || 0));
  const relayed = Number(health.relay_sessions != null ? health.relay_sessions : (health.relayed_sessions || 0));
  const latency = Number(health.avg_latency_ms != null ? health.avg_latency_ms : health.average_rtt_ms);
  const p2pRate = health.direct_rate_percent != null ? Number(health.direct_rate_percent) : (active ? direct / active * 100 : null);
  $('stat-sessions').textContent = active; $('session-ring-count').textContent = active;
  $('session-p2p').textContent = direct; $('session-relay').textContent = relayed;
  $('stat-direct').innerHTML = p2pRate == null ? '—<small>%</small>' : Math.round(p2pRate) + '<small>%</small>';
  $('network-direct').textContent = p2pRate == null ? '—%' : Math.round(p2pRate) + '%';
  $('network-relay').textContent = active ? Math.round(relayed / active * 100) + '%' : '—';
  $('stat-latency').innerHTML = Number.isFinite(latency) ? Math.round(latency) + '<small> ms</small>' : '—<small> ms</small>';
  $('session-latency').textContent = Number.isFinite(latency) ? Math.round(latency) + ' ms' : '— ms';
  const ok = health.status === 'ok' || health.status === 'healthy' || health.ok === true;
  $('health-status').textContent = ok ? 'HEALTHY' : String(health.status || 'CONNECTED').toUpperCase();
  $('server-url').textContent = health.server_version ? 'v' + health.server_version + ' · ' + location.host : location.host;
}
function applyDevices(data) {
  state.devices = Array.isArray(data) ? data : (Array.isArray(data.devices) ? data.devices : []); renderDevices();
  const online = state.devices.filter(isOnline).length; $('stat-online').textContent = online; $('stat-online-caption').textContent = state.devices.length ? state.devices.length + ' 台已登记设备' : '等待设备上报';
}
async function request(path) {
  const headers = { 'Accept': 'application/json' }; if (apiKey()) headers.Authorization = 'Bearer ' + apiKey();
  const response = await fetch(location.origin + path, { headers, credentials:'same-origin', cache:'no-store' });
  if (response.status === 401 || response.status === 403) { sessionStorage.removeItem(API_KEY_NAME); throw new Error('管理 API 密钥无效或权限不足'); }
  if (!response.ok) throw new Error(path + ' 返回 HTTP ' + response.status); return response.json();
}
async function sync(options) {
  options = options || {}; if (state.loading) return; state.loading = true; $('last-updated').textContent = '正在同步';
  const results = await Promise.allSettled([request('/api/health'), request('/api/devices')]);
  let failures = 0;
  if (results[0].status === 'fulfilled') applyHealth(results[0].value); else { failures++; $('health-status').textContent = 'UNAVAILABLE'; }
  if (results[1].status === 'fulfilled') applyDevices(results[1].value); else failures++;
  $('last-updated').textContent = failures === 0 ? '更新于 ' + new Date().toLocaleTimeString('zh-CN',{hour:'2-digit',minute:'2-digit',second:'2-digit'}) : 'API 连接异常';
  $('server-url').title = location.origin; state.loading = false;
  if (failures && !options.quiet) { const error = results[0].status === 'rejected' ? results[0].reason : results[1].reason; showToast(error.message + '；可在“API 密钥”中配置访问令牌'); }
}
function setDate() { $('today-label').textContent = new Date().toLocaleDateString('zh-CN',{year:'numeric',month:'2-digit',day:'2-digit'}); }
document.addEventListener('DOMContentLoaded', () => {
  setDate(); $('api-key-button').addEventListener('click', () => { $('api-key-input').value = apiKey(); $('api-dialog').showModal(); });
  $('save-api-key').addEventListener('click', (event) => { event.preventDefault(); const key = $('api-key-input').value.trim(); if (key) sessionStorage.setItem(API_KEY_NAME,key); else sessionStorage.removeItem(API_KEY_NAME); $('api-dialog').close(); sync(); });
  $('refresh-button').addEventListener('click', () => sync()); $('device-search').addEventListener('input', renderDevices);
  $('add-device-button').addEventListener('click', () => $('add-dialog').showModal());
  $('pair-server').textContent = location.origin;
  $('copy-server').addEventListener('click', async (event) => { event.preventDefault(); try { await navigator.clipboard.writeText(location.origin); showToast('服务器地址已复制'); } catch { showToast(location.origin); } });
  sync(); setInterval(() => sync({quiet:true}), 15000);
});
