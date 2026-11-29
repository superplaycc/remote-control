const base = process.env.REMOTE_TEST_URL || 'http://127.0.0.1:8080';
const token = process.env.REMOTE_TEST_AGENT_TOKEN;
const admin = process.env.REMOTE_TEST_ADMIN_TOKEN;
if (!token || !admin) throw new Error('Set REMOTE_TEST_AGENT_TOKEN and REMOTE_TEST_ADMIN_TOKEN');

const health = await fetch(`${base}/api/health`).then((r) => r.json());
if (!health.ok) throw new Error('health endpoint failed');
const denied = await fetch(`${base}/api/devices`);
if (denied.status !== 401) throw new Error(`expected 401, got ${denied.status}`);
const listed = await fetch(`${base}/api/devices`, { headers: { Authorization: `Bearer ${admin}` } });
if (!listed.ok) throw new Error(`authenticated device list failed: ${listed.status}`);

await import('./test-access-protocol.mjs');
console.log('PASS health, admin auth, and authenticated signaling protocol');