import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { createServer } from 'node:net';
import { once } from 'node:events';
import { tmpdir } from 'node:os';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import { writeFile, mkdir, readFile, mkdtemp, rm } from 'node:fs/promises';
const root = fileURLToPath(new URL('../', import.meta.url));
const engine = path.join(root, 'client/build/Release/remote-client.exe');
const serverExe = process.env.REMOTE_TEST_SERVER_EXE || path.join(root, 'target/debug/relay-control.exe');
const secret = () => randomBytes(32).toString('base64url');
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const publicMode = Boolean(process.env.REMOTE_TEST_URL);
let port, url, token;
if (publicMode) {
  const endpoint = new URL(process.env.REMOTE_TEST_URL);
  if (endpoint.username || endpoint.password) throw new Error('Credentials in test URL are not supported');
  endpoint.protocol = endpoint.protocol === 'https:' ? 'wss:' : endpoint.protocol === 'http:' ? 'ws:' : endpoint.protocol;
  if (!['ws:', 'wss:'].includes(endpoint.protocol)) throw new Error('Expected HTTP(S) or WS(S) test URL');
  if (endpoint.pathname === '/') endpoint.pathname = '/ws';
  url = endpoint.toString();
  token = process.env.REMOTE_TEST_AGENT_TOKEN;
  if (!token) {
    const envFile = process.env.REMOTE_TEST_ENV_FILE || path.join(root, 'client/build/deployment-private/47.83.153.151.env');
    const content = await readFile(envFile, 'utf8');
    const line = content.split(/\r?\n/).find(line => /^(?:REMOTE_TEST_AGENT_TOKEN|AGENT_TOKEN)=/.test(line));
    token = line?.slice(line.indexOf('=') + 1).trim();
    if (token?.length >= 2 && ((token.startsWith('"') && token.endsWith('"')) || (token.startsWith("'") && token.endsWith("'")))) token = token.slice(1, -1);
  }
  if (!token) throw new Error('Public test registration credential unavailable');
} else {
  const listener = createServer();
  await new Promise(resolve => listener.listen(0, '127.0.0.1', resolve));
  port = listener.address().port;
  await new Promise(resolve => listener.close(resolve));
  url = `ws://127.0.0.1:${port}/ws`;
  token = secret();
}
const baseEnv = Object.fromEntries(Object.entries(process.env).filter(([name]) => !name.startsWith('REMOTE_')));
function start(exe, args, env) {
  const process = spawn(exe, args, { cwd: root, windowsHide: true, stdio: ['pipe', 'pipe', 'pipe'], env: {...baseEnv, ...env} });
  const entry = { process, out: '', err: '', done: false, code: null };
  process.stdout.on('data', data => entry.out += data.toString());
  process.stderr.on('data', data => entry.err += data.toString());
  entry.exit = new Promise(resolve => process.on('exit', code => { entry.done = true; entry.code = code; resolve(code); }));
  process.on('error', error => { entry.err += error.message; });
  return entry;
}
async function wait(entry, predicate, seconds = 12) {
  const end = Date.now() + seconds * 1000;
  while (Date.now() < end) {
    if (predicate(entry)) return;
    if (entry.done) throw new Error('Engine exited before expected access state');
    await sleep(50);
  }
  throw new Error('Access-state timeout');
}
function hasEvent(entry, type, id) {
  return entry.out.split(/\r?\n/).some(line => {
    try { const event = JSON.parse(line); return event.type === type && event.id === id; }
    catch { return false; }
  });
}
async function stop(entry) {
  if (!entry) return;
  if (!entry.done) { try { entry.process.stdin.end('{"type":"disconnect"}\n'); } catch {} }
  await Promise.race([entry.exit, sleep(5000)]);
  if (!entry.done) { entry.process.kill(); await entry.exit; }
}
async function writeLine(entry, value) {
  const stream = entry.process.stdin;
  if (!stream.write(JSON.stringify(value) + '\n')) await once(stream, 'drain');
}
const server = publicMode ? null : start(serverExe, [], { BIND_ADDR: `127.0.0.1:${port}`, ADMIN_TOKEN: secret(), AGENT_TOKEN: token });
const outcomes = [];
try {
  for (let attempt = 0; !publicMode; ++attempt) {
    try { if ((await fetch(`http://127.0.0.1:${port}/api/health`)).ok) break; } catch {}
    if (attempt > 50 || server.done) throw new Error('Test signaling server unavailable');
    await sleep(100);
  }
  for (const correct of [false, true]) {
    const suffix = randomBytes(4).toString('hex');
    const hostId = `host-${suffix}`, viewerId = `viewer-${suffix}`, password = secret();
    let host, viewer, hostProfile;
    const common = { REMOTE_AGENT_TOKEN: token, REMOTE_STUN_SERVERS: 'stun:127.0.0.1:9', REMOTE_SHARE_DESKTOP: '0', REMOTE_ALLOW_INPUT: '0' };
    try {
      if (correct) hostProfile = await mkdtemp(path.join(tmpdir(), 'remote-control-host-'));
      const desktopDir = hostProfile ? path.join(hostProfile, 'Desktop') : undefined;
      host = start(engine, [url, hostId, ''], {...common, ...(hostProfile ? {USERPROFILE: hostProfile, REMOTE_TEST_DESKTOP_DIR: desktopDir} : {}), REMOTE_LOCAL_ACCESS_PASSWORD: password});
      await wait(host, e => e.out.includes('"status":"online"'));
      viewer = start(engine, [url, viewerId, hostId], {...common, REMOTE_LOCAL_ACCESS_PASSWORD: secret(), REMOTE_PEER_ACCESS_PASSWORD: correct ? password : secret()});
      if (correct) {
        await wait(viewer, e => e.out.includes('secure WebRTC control channel open'));
        await wait(host, e => e.out.includes('secure WebRTC control channel open'));
        if (!host.out.includes('"status":"authorized"') || !viewer.out.includes('"status":"authorized"')) throw new Error('Channel opened without expected authorization evidence');
        const fileId = randomBytes(8).toString('hex');
        const fileName = '传输回归.bin';
        const contents = randomBytes(8 * 1024 * 1024);
        const desktopPath = path.join(desktopDir, fileName);
        const existingName = 'existing-file-regression.txt';
        const existingPath = path.join(desktopDir, existingName);
        const existingContents = Buffer.from('keep-existing-file');
        await mkdir(desktopDir, {recursive: true});
        await writeFile(existingPath, existingContents);
        const collisionId = randomBytes(8).toString('hex');
        await writeLine(viewer, {type: 'file_offer', id: collisionId, name: existingName, size: 1});
        await wait(viewer, e => hasEvent(e, 'file_error', collisionId));
        if (!(await readFile(existingPath)).equals(existingContents)) throw new Error('Same-name transfer overwrote an existing Desktop file');

        await writeLine(viewer, {type: 'file_offer', id: fileId, name: fileName, size: contents.length});
        await wait(viewer, e => e.out.includes('file_accept'));
        for (let offset = 0; offset < contents.length; offset += 24 * 1024) {
          await writeLine(viewer, {type: 'file_chunk', id: fileId, data: contents.subarray(offset, offset + 24 * 1024).toString('base64')});
        }
        await wait(viewer, e => e.out.includes('file_complete'), 60);
        const receivedPath = desktopPath;
        const received = await readFile(receivedPath);
        if (path.basename(receivedPath) !== fileName) throw new Error('Received filename was renamed');
        if (!received.equals(contents)) {
          const mismatch = received.findIndex((value, index) => value !== contents[index]);
          throw new Error(`File transfer content mismatch: got ${received.length} bytes, expected ${contents.length}, first mismatch ${mismatch}`);
        }
        if (host.done) throw new Error('Controlled engine exited during a completed file transfer');
        // Server-side WS removal must revoke an already-established P2P session.
        await stop(viewer);
        await wait(host, e => e.out.includes('"status":"offline"'));
      } else {
        await wait(viewer, e => e.out.includes('"status":"denied"'));
        await sleep(1200);
        if (host.out.includes('secure WebRTC control channel open') || viewer.out.includes('secure WebRTC control channel open') || host.out.includes('desktop capture started')) throw new Error('Incorrect password exposed a channel or capture');
      }
      outcomes.push({ correctPassword: correct, passed: true, unauthorizedChannel: false, fileTransfer: correct });
    } finally {
      await stop(viewer); await stop(host);
      if (hostProfile) await rm(hostProfile, {recursive: true, force: true});
    }
  }
  const results = path.join(root, 'client/build/test-results');
  await mkdir(results, {recursive: true});
  await writeFile(path.join(results, publicMode ? 'engine-access-public.json' : 'engine-access.json'), JSON.stringify({passed: true, mode: publicMode ? 'public-signaling-same-machine-peers' : 'local', endpoint: publicMode ? url : undefined, cases: outcomes, disconnectRevocation: true, mediaWanVerified: false, completedAt: new Date().toISOString()}, null, 2));
  console.log('PASS C++ wrong-password rejection, authenticated 8 MiB transfer to Desktop with the original Unicode filename, collision preservation, host survival, and disconnect revocation');
} finally { if (server) { server.process.kill(); await server.exit; } }
