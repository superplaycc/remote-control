// Server routing/state tests, not an endpoint password/HMAC verification test.
// Run against a test server with REMOTE_TEST_URL and REMOTE_TEST_AGENT_TOKEN.
import { randomBytes } from 'node:crypto';
const base = process.env.REMOTE_TEST_URL || 'http://127.0.0.1:18080';
const token = process.env.REMOTE_TEST_AGENT_TOKEN;
if (!token) throw new Error('REMOTE_TEST_AGENT_TOKEN is required');
const connections = [];
const prefix = 'access-test-' + randomBytes(8).toString('hex');
const ids = [prefix + '-a', prefix + '-b'];
function assert(value, text) { if (!value) throw new Error(text); }
function open(id) {
  return new Promise((resolve,reject) => {
    const ws = new WebSocket(base.replace(/^http/, 'ws') + '/ws?device_id=' + encodeURIComponent(id));
    const queue = [], pending = [];
    const deadline = setTimeout(() => reject(new Error('open timeout')), 5000);
    const client = { ws, send: (msg) => ws.send(JSON.stringify(msg)),
      receive: () => queue.length ? Promise.resolve(queue.shift()) : new Promise((yes,no) => {
        const wait = { yes, no, timer:setTimeout(() => { pending.splice(pending.indexOf(wait),1); no(new Error('message timeout')); },5000) };
        pending.push(wait);
      }) };
    ws.addEventListener('message', event => { const msg=JSON.parse(event.data); const wait=pending.shift(); if(wait){clearTimeout(wait.timer);wait.yes(msg);}else queue.push(msg); });
    ws.addEventListener('open', () => {clearTimeout(deadline);client.send({type:'register',device_id:id,token});resolve(client);});
    ws.addEventListener('error',reject);
    connections.push(ws);
  });
}
async function expect(client, type, error) { const msg=await client.receive(); assert(msg.type===type, 'unexpected message type: '+msg.type); if(error)assert(msg.error===error,'unexpected error: '+msg.error); return msg; }
try {
  const health=await fetch(base+'/api/health').then(r=>r.json());
  assert(health.access_protocol===1,'server lacks access_protocol=1');
  const a=await open(ids[0]),b=await open(ids[1]);
  await expect(a,'registered');await expect(b,'registered');
  const duplicate=await open(ids[0]); await expect(duplicate,'error','device_id_in_use_or_capacity');
  a.send({type:'offer',to:ids[1],sdp:'must-not-route'}); await expect(a,'error','authentication_required');
  a.send({type:'auth_request',to:ids[1],from:'spoofed'});
  const request=await expect(b,'auth_request');assert(request.from===ids[0],'server did not replace spoofed source');
  const nonce=randomBytes(32).toString('hex');
  b.send({type:'auth_challenge',to:ids[0],nonce});await expect(a,'auth_challenge');
  b.send({type:'auth_authorized',to:ids[0],nonce});await expect(b,'error','invalid_authentication_state');
  a.send({type:'auth_proof',to:ids[1],nonce:'f'.repeat(64),proof:'b'.repeat(64)});await expect(a,'error','invalid_authentication_state');
  b.send({type:'auth_proof',to:ids[0],nonce,proof:'b'.repeat(64)});await expect(b,'error','authentication_not_pending');
  // Deliberately syntactic proof: endpoint HMAC validation is tested separately.
  a.send({type:'auth_proof',to:ids[1],nonce,proof:'b'.repeat(64)});await expect(b,'auth_proof');
  a.send({type:'auth_authorized',to:ids[1],nonce});await expect(a,'error','authentication_not_pending');
  b.send({type:'auth_authorized',to:ids[0],nonce:'c'.repeat(64)});await expect(b,'error','invalid_authentication_state');
  b.send({type:'auth_authorized',to:ids[0],nonce});await expect(a,'auth_authorized');await expect(a,'peer_online');await expect(b,'peer_online');
  b.send({type:'auth_authorized',to:ids[0],nonce});await expect(b,'error','peer_busy');
  a.send({type:'offer',to:ids[1],sdp:'authorized-test'});const offer=await expect(b,'offer');assert(offer.from===ids[0]&&offer.sdp==='authorized-test','authorized SDP changed');
  b.send({type:'session_disconnect',to:ids[0]});await expect(a,'session_disconnect');
  a.send({type:'candidate',to:ids[1],candidate:'blocked'});await expect(a,'error','authentication_required');
  console.log('PASS unauthorized SDP, duplicate ID, source binding, wrong nonce/direction, proof-before-grant, replay, authorized SDP and revoke; endpoint HMAC is a separate test');
} finally { for(const ws of connections) ws.close(); }
