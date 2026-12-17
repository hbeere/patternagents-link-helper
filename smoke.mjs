// SPDX-License-Identifier: GPL-2.0-or-later
// Protocol smoke for the built helper. Needs Node 22+ and no packages.
//   node smoke.mjs                offline: never touches the network or a running Link session
//   node smoke.mjs --link         two helpers find each other over real Link (refuses if peers exist)
//   node smoke.mjs --binary PATH  test a desktop app's executable instead of the terminal version
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {once} from 'node:events';
import {createConnection, createServer} from 'node:net';
import {setTimeout as sleep} from 'node:timers/promises';
import {fileURLToPath} from 'node:url';
import {parseArgs} from 'node:util';

const {values: flags} = parseArgs({options: {link: {type: 'boolean'}, binary: {type: 'string'}}});
const WINDOWS = process.platform === 'win32';
const BINARY = flags.binary
  ?? fileURLToPath(new URL(`./build/link-helper${WINDOWS ? '.exe' : ''}`, import.meta.url));
const ORIGIN = 'http://localhost:3000';
const children = new Set();
const helperLogs = new Map(); // By port, printed on failure.

async function freePort() {
  const server = createServer().listen(0, '127.0.0.1');
  await once(server, 'listening');
  const {port} = server.address();
  server.close();
  await once(server, 'close');
  return port;
}

const startHelper = async (...args) => startHelperOn(await freePort(), ...args);

async function startHelperOn(port, ...args) {
  const child = spawn(BINARY, ['--port', String(port), '--no-notice', ...args], {stdio: ['ignore', 'ignore', 'pipe']});
  children.add(child);
  child.once('exit', () => children.delete(child));
  let log = '';
  child.stderr.on('data', chunk => (log += chunk));
  await until(() => log.includes('listening') || child.exitCode !== null, () => `helper did not start: ${log}`);
  assert.equal(child.exitCode, null, `helper did not start: ${log}`);
  helperLogs.set(port, () => log);
  return {port, child, log: () => log};
}

async function until(check, describe, timeoutMs = 5000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await check();
    if (value) return value;
    if (Date.now() > deadline) throw new Error(describe());
    await sleep(50);
  }
}

// Fails with a stack trace instead of hanging when an event never comes.
async function within(promise, what, timeoutMs = 10000) {
  const late = Symbol();
  const timeout = new AbortController();
  const result = await Promise.race([promise, sleep(timeoutMs, late, {signal: timeout.signal}).catch(() => {})]);
  timeout.abort();
  if (result === late) throw new Error(`timed out: ${what}`);
  return result;
}

// Resolves to an open client, or to {closed: code} when the helper refuses the connection.
async function connect(port, origin = ORIGIN) {
  const socket = new WebSocket(`ws://127.0.0.1:${port}`, {headers: origin ? {origin} : {}});
  const waiting = new Map();
  let changes = 0;
  socket.onmessage = ({data}) => {
    const message = JSON.parse(data);
    if (message.type === 'changed') changes++;
    waiting.get(message.id)?.(message);
    waiting.delete(message.id);
  };
  const closed = new Promise(resolve => (socket.onclose = ({code}) => resolve(code)));
  const opened = new Promise(resolve => (socket.onopen = () => resolve(true)));
  // Node 22 reports a refused handshake as an error with no close event after it.
  const failed = new Promise(resolve => (socket.onerror = () => resolve(1006)));
  const outcome = await within(Promise.race([opened, closed, failed]), `connecting as ${origin}`);
  if (outcome !== true) return {closed: outcome};

  let nextId = 1;
  const send = message => socket.send(typeof message === 'string' ? message : JSON.stringify(message));
  const sample = async () => {
    const id = nextId++;
    const reply = new Promise(resolve => waiting.set(id, resolve));
    send({type: 'sample', id});
    const state = await Promise.race([reply, sleep(2000, null, {ref: false})]);
    assert(state, `no reply to sample ${id}`);
    return state;
  };
  return {send, sample, changes: () => changes, whenClosed: closed, close: () => (socket.close(), within(closed, 'closing'))};
}

async function offlineSmoke() {
  const {port, child, log} = await startHelper('--offline', '--allow-origin', 'https://app.example.com');

  for (const origin of [null, 'null', 'https://evil.example', 'http://localhost.evil.example', 'http://127.0.0.1.evil.example:3000', 'https://app.example.com:8443',
    'https://www.halimbeere.com.evil.com', 'http://www.halimbeere.com', 'http://halimbeere.com', 'https://www.halimbeere.com:8443',
    'https://evilhalimbeere.com', 'https://app.halimbeere.com', 'https://www.halimbeere.com@evil.com', 'https://www.halimbeere.com/',
    'https://localhost.', 'http://localhost:', 'http://localhost:3000:80', 'file://localhost']) {
    assert.equal(typeof (await connect(port, origin)).closed, 'number', `origin ${origin} must be rejected`);
  }
  for (const origin of ['http://127.0.0.1:3000', 'https://localhost', 'https://www.halimbeere.com', 'https://halimbeere.com', 'https://app.example.com']) {
    const allowed = await connect(port, origin);
    assert(allowed.sample, `origin ${origin} must be accepted`);
    await allowed.sample();
    await allowed.close();
  }

  const client = await connect(port);
  const first = await client.sample();
  assert.deepEqual(Object.keys(first).sort(), ['beat', 'bpm', 'id', 'peers', 'playing', 'type']);
  assert.deepEqual({...first, beat: 0}, {type: 'state', id: 1, bpm: 120, beat: 0, playing: false, peers: 0});
  await sleep(500);
  const advanced = (await client.sample()).beat - first.beat;
  assert(advanced > 0.9 && advanced < 1.5, `0.5s at 120 bpm should be about 1 beat, got ${advanced}`);

  client.send({type: 'tempo', bpm: 90});
  assert(Math.abs((await client.sample()).bpm - 90) < 0.01);

  client.send({type: 'playing', playing: true});
  assert.equal((await client.sample()).playing, false, 'playing must be ignored while sync is off');
  client.send({type: 'sync', enabled: true});
  client.send({type: 'playing', playing: true});
  assert.equal((await client.sample()).playing, true);
  client.send({type: 'playing', playing: false});
  assert.equal((await client.sample()).playing, false);

  for (const bad of ['nonsense', '[]', '{}', '{"type":"tempo","bpm":true}', '{"type":"tempo","bpm":1e9}', '{"type":"sync","enabled":1}', '{"type":"sample"}']) {
    client.send(bad);
  }
  assert(Math.abs((await client.sample()).bpm - 90) < 0.01, 'invalid messages must change nothing');

  const second = await connect(port);
  assert.equal(second.closed ?? (await within(second.whenClosed, 'refusing a second client')), 4000, 'a second client must be refused');
  await client.sample();

  client.send({type: 'playing', playing: true});
  await client.sample();
  await client.close();
  const next = await until(async () => {
    const candidate = await connect(port);
    if (candidate.closed || !candidate.sample) return null;
    return (await Promise.race([candidate.whenClosed, candidate.sample()])).type ? candidate : null;
  }, () => 'could not reconnect');
  next.send({type: 'sync', enabled: true});
  const fresh = await next.sample();
  assert.equal(fresh.playing, false, 'state must not leak between clients');
  assert.equal(fresh.bpm, 120);

  // Stop with a client attached, then restart on the same port, as a person would.
  child.kill('SIGTERM');
  const [code] = await within(once(child, 'exit'), 'SIGTERM');
  if (!WINDOWS) assert.equal(code, 0, log()); // Windows has no SIGTERM: kill() ends the process at once.
  await within(next.whenClosed, 'the client noticing that the helper ended');
  const restarted = await startHelperOn(port, '--offline');
  await (await (await connect(port)).sample());
  if (!flags.binary) { // The desktop apps show a dialog here instead.
    await assert.rejects(startHelperOn(port, '--offline'), /cannot listen/);
    for (const bad of [['--port', '0'], ['--port', '70000'], ['--allow-origin', 'app.example.com'], ['--nonsense']]) {
      const refused = spawn(BINARY, bad, {stdio: 'ignore'});
      assert.equal((await within(once(refused, 'exit'), bad.join(' ')))[0], 1, bad.join(' '));
    }
  }
  restarted.child.kill();
}

// A raw TCP client, for everything a browser would never send.
async function raw(port) {
  const socket = createConnection({port, host: '127.0.0.1', allowHalfOpen: true});
  socket.on('error', () => {}); // A refused client may be reset. The checks below look at what arrived.
  let received = Buffer.alloc(0);
  socket.on('data', chunk => (received = Buffer.concat([received, chunk])));
  let ended = false;
  for (const event of ['end', 'close']) socket.on(event, () => (ended = true));
  await once(socket, 'connect');
  return {
    socket,
    write: data => socket.write(data),
    received: () => received,
    ended: () => ended,
    until: (check, what, ms) => until(() => check(received), () => `raw client: no ${what}, got ${received.toString('latin1').slice(0, 200)}`, ms),
    untilEnded: (what, ms) => until(() => ended, () => `raw client: ${what} was not disconnected`, ms),
  };
}

const KEY = 'dGhlIHNhbXBsZSBub25jZQ=='; // The example in RFC 6455, whose answer is known.
const ACCEPT = 's3pPLMBiTxaQ9kYGzzhZRbK+xOo=';
const upgrade = ({line = 'GET / HTTP/1.1', origin = ORIGIN, key = KEY, version = '13', extra = [], without} = {}) => [
  line, 'Host: 127.0.0.1', 'Upgrade: websocket', 'Connection: keep-alive, Upgrade', `Origin: ${origin}`,
  `Sec-WebSocket-Key: ${key}`, `Sec-WebSocket-Version: ${version}`, ...extra,
].filter(header => !without || !header.startsWith(without)).join('\r\n') + '\r\n\r\n';

// `length` and `bits` override what the frame header claims.
function frame(opcode, payload = '', {final = true, masked = true, bits = 0, form, length} = {}) {
  const data = Buffer.from(payload);
  const size = BigInt(length ?? data.length);
  form ??= size < 126n ? 7 : size < 65536n ? 16 : 64;
  const head = Buffer.alloc(form === 7 ? 2 : form === 16 ? 4 : 10);
  head[0] = (final ? 0x80 : 0) | bits | opcode;
  head[1] = (masked ? 0x80 : 0) | (form === 7 ? Number(size) : form === 16 ? 126 : 127);
  if (form === 16) head.writeUInt16BE(Number(size), 2);
  if (form === 64) head.writeBigUInt64BE(size, 2);
  const mask = Buffer.from([1, 2, 3, 4]);
  return Buffer.concat(masked ? [head, mask, data.map((byte, i) => byte ^ mask[i % 4])] : [head, data]);
}
const closeWith = code => Buffer.from([0x88, 2, code >> 8, code & 255]);
const sampleText = id => JSON.stringify({type: 'sample', id});

async function open(port) {
  const client = await raw(port);
  client.write(upgrade());
  await client.until(data => data.includes('\r\n\r\n'), 'handshake');
  assert(client.received().includes(ACCEPT), client.received().toString());
  return client;
}

async function abuseSmoke() {
  const {port, child, log} = await startHelper('--offline');
  // Proves that the last client released its slot and left the helper working.
  const healthy = async () => {
    let client;
    await until(async () => (client = await connect(port)).sample && (await Promise.race([client.whenClosed, sleep(50)])) !== 4000, () => 'the slot was not released');
    await client.sample();
    await client.close();
  };

  for (const [status, request] of [
    [400, 'nonsense\r\n\r\n'],
    [400, '\r\n\r\n'],
    [400, upgrade({line: 'POST / HTTP/1.1'})],
    [400, upgrade({line: 'GET / HTTP/1.0'})],
    [400, upgrade({line: 'GET / extra HTTP/1.1'})],
    [400, upgrade({without: 'Host'})],
    [400, upgrade({without: 'Sec-WebSocket-Key'})],
    [400, upgrade({key: 'c2hvcnQ='})],
    [400, upgrade({extra: [`Sec-WebSocket-Key: ${KEY}`]})],
    [400, upgrade({extra: ['No colon']})],
    [400, upgrade({extra: ['Bad name: x']})],
    [400, upgrade({extra: ['X: folded', ' Origin: http://localhost']})],
    [400, upgrade({extra: ['X: a\0b']})],
    [400, upgrade({extra: ['X: a\nOrigin: http://localhost']})],
    [403, upgrade({without: 'Origin'})],
    [403, upgrade({origin: ''})],
    [403, upgrade({extra: [`Origin: ${ORIGIN}`]})],
    [403, upgrade({extra: ['origin: https://evil.example']})],
    [403, upgrade({origin: `${ORIGIN}, https://evil.example`})],
    [426, upgrade({version: '8'})],
    [426, upgrade({without: 'Upgrade'})],
    [426, upgrade({without: 'Connection'})],
    [431, 'GET / HTTP/1.1\r\nX: ' + 'a'.repeat(70000)],
  ]) {
    const client = await raw(port);
    client.write(request);
    await client.untilEnded(JSON.stringify(request.slice(0, 300)));
    assert(client.received().toString().startsWith(`HTTP/1.1 ${status} `), `${JSON.stringify(request.slice(0, 300))}: expected ${status}, got ${client.received()}`);
    client.socket.destroy();
  }

  for (const [code, why, ...frames] of [
    [1002, 'unmasked', frame(1, sampleText(1), {masked: false})],
    [1002, 'reserved bits', frame(1, sampleText(1), {bits: 0x40})],
    [1002, 'reserved opcode', frame(3)],
    [1002, 'reserved control opcode', frame(0xB)],
    [1002, 'fragmented ping', frame(9, '', {final: false})],
    [1002, 'oversized ping', frame(9, 'a'.repeat(126))],
    [1002, 'continuation of nothing', frame(0, 'a')],
    [1002, 'new message inside a fragmented one', frame(1, 'a', {final: false}), frame(1, 'b')],
    [1002, 'padded 16-bit length', frame(1, 'a', {form: 16})],
    [1002, 'padded 64-bit length', frame(1, 'a', {form: 64})],
    [1002, 'negative length', frame(1, '', {length: 2n ** 63n})],
    [1009, 'huge length', frame(1, '', {length: 2n ** 63n - 1n})],
    [1009, 'message over the limit', frame(1, 'a'.repeat(4097))],
    [1009, 'fragments over the limit', frame(1, 'a'.repeat(4000), {final: false}), frame(0, 'a'.repeat(97), {final: false})],
    [1007, 'invalid UTF-8', frame(1, Buffer.from([0x7B, 0xC0, 0xAF, 0x7D]))],
    [1002, 'one-byte close', frame(8, 'a')],
    [1002, 'forbidden close code', frame(8, Buffer.from([1005 >> 8, 1005 & 255]))],
    [1000, 'empty close', frame(8)],
    [3001, 'close', frame(8, Buffer.from([3001 >> 8, 3001 & 255, 0x62, 0x79, 0x65]))],
  ]) {
    const client = await open(port);
    for (const bytes of frames) client.write(bytes);
    await client.untilEnded(why);
    assert(client.received().subarray(-4).equals(closeWith(code)), `${why}: expected close ${code}, got ${client.received().subarray(-4).toString('hex')}`);
    client.socket.destroy();
  }
  await healthy();

  // One byte at a time, with a ping between two fragments.
  const slow = await raw(port);
  const text = sampleText(7);
  const slowBytes = Buffer.concat([Buffer.from(upgrade()), frame(1, text.slice(0, 5), {final: false}), frame(9, 'hi'), frame(0, text.slice(5))]);
  slow.socket.setNoDelay(true);
  for (const byte of slowBytes) {
    slow.write(Buffer.from([byte]));
    await new Promise(setImmediate);
  }
  await slow.until(data => data.includes('"id":7'), 'reply to a fragmented message');
  assert(slow.received().includes(Buffer.from([0x8A, 2, 0x68, 0x69])), 'no pong');
  slow.socket.destroy();
  await healthy();

  // Everything in one packet, at exactly the size limit, and hostile but valid or broken JSON.
  const fast = await raw(port);
  const padded = text.slice(0, -1) + ' '.repeat(4096 - text.length) + '}';
  fast.write(Buffer.concat([
    Buffer.from(upgrade()), frame(2, 'binary'), frame(10, 'unsolicited'), frame(1, '['.repeat(4096)), frame(1, '{"a":'.repeat(800)),
    ...['{"type":"tempo","bpm":1e999}', '{"type":"tempo","bpm":0x50}', '{"type":"tempo","bpm":090}', '{"type":"tempo","bpm":90}x', '{"type":"tempo","bpm":90,}', '{"type":"tempo","bpm":"90"}', '{"type":"tempo\\', '{"type":"tempo","bpm":90,"x":"\\u12'].map(json => frame(1, json)),
    frame(1, padded),
  ]));
  await fast.until(data => data.includes('"id":7,"bpm":120,'), 'reply to a full-size message');
  fast.write(frame(1, '{ "\\u0074ype" : "sample", "id" : -1.50e1, "more" : [1, {"a": [null, true]}, "\\ud83d\\ude00 é"] }\n'));
  await fast.until(data => data.includes('"id":-1.50e1,'), 'reply to unusual but valid JSON');
  // Disconnecting in the middle of a frame releases the slot.
  fast.write(frame(1, text).subarray(0, 9));
  fast.socket.destroy();
  await healthy();

  // A busy client that talks immediately must still see 4000, not a reset.
  const first = await connect(port);
  for (let i = 0; i < 20; i++) {
    const busy = await raw(port);
    busy.write(Buffer.concat([Buffer.from(upgrade()), ...Array(50).fill(frame(1, sampleText(1)))]));
    await busy.untilEnded('second client');
    assert(busy.received().subarray(-4).equals(closeWith(4000)), 'the busy close code was lost');
    busy.socket.destroy();
  }
  // Silent connections neither block the active client nor stay for ever.
  const silent = await Promise.all(Array.from({length: 100}, () => raw(port)));
  silent.forEach((client, i) => i % 2 && client.write('GET / HTTP/1.1\r\nHo'));
  await first.sample();
  await Promise.all(silent.map(client => client.untilEnded('silent client', 8000)));
  silent.forEach(client => client.socket.destroy());
  await first.sample();
  await first.close();

  // A client that vanished without closing gives up its slot. One that answers pings keeps it.
  const gone = await open(port);
  await gone.untilEnded('client that ignores pings', 20000);
  assert(gone.received().includes(Buffer.from([0x89, 0])), 'no ping');
  gone.socket.destroy();
  const idle = await connect(port);
  await sleep(17000);
  await idle.sample();
  await idle.close();

  // A client that never reads is dropped instead of filling memory.
  const deaf = await open(port);
  deaf.socket.pause();
  const flood = Buffer.concat(Array(2000).fill(frame(1, sampleText(1))));
  for (let i = 0; i < 500 && !log().includes('stopped reading'); i++) {
    deaf.write(flood);
    await sleep(5);
  }
  await until(() => log().includes('stopped reading'), () => 'a client that never reads was kept');
  deaf.socket.destroy();
  await healthy();

  assert.equal(child.exitCode, null);
  assert(!/error:/.test(log()), log());
  child.kill();
}

async function linkSmoke() {
  const a = await connect((await startHelper()).port);
  await sleep(3000);
  const {peers} = await a.sample();
  assert.equal(peers, 0, `${peers} Link peer(s) already on this network; not touching their session`);

  const b = await connect((await startHelper()).port);
  a.send({type: 'sync', enabled: true});
  b.send({type: 'sync', enabled: true});
  const both = async () => Promise.all([a.sample(), b.sample()]);
  let last;
  const agree = check => until(async () => check(...(last = await both())), () => `peers disagree: ${JSON.stringify(last)}`, 10000);

  await agree((x, y) => x.peers === 1 && y.peers === 1);
  const heard = b.changes();
  a.send({type: 'tempo', bpm: 97});
  await until(() => b.changes() > heard, () => 'a peer tempo change was not announced');
  await agree((x, y) => Math.abs(x.bpm - 97) < 0.01 && Math.abs(y.bpm - 97) < 0.01);
  await agree((x, y) => {
    const offset = (((x.beat - y.beat) % 4) + 4) % 4;
    return Math.min(offset, 4 - offset) < 0.05;
  });
  b.send({type: 'playing', playing: true});
  await agree((x, y) => x.playing && y.playing);
  await b.close();
  await until(async () => (await a.sample()).peers === 0, () => 'departed client is still a Link peer', 10000);
  assert.equal((await a.sample()).playing, true, 'a departing client must not stop the session');
  await a.close();

  // Joining a peer that is already playing, with sync requested before and after the join.
  for (const early of [true, false]) {
    const running = await connect((await startHelper()).port);
    // Let the previous pair leave first: losing its last peer makes Link forget the play state.
    await sleep(1500);
    assert.equal((await running.sample()).peers, 0, 'an earlier Link peer is still present');
    running.send({type: 'sync', enabled: true});
    running.send({type: 'playing', playing: true});
    await sleep(1000);
    running.send({type: 'tempo', bpm: 97});
    const joiner = await connect((await startHelper()).port);
    joiner.send({type: 'tempo', bpm: 150}); // The app offers its own tempo while alone.
    if (early) joiner.send({type: 'sync', enabled: true});
    await until(async () => (await joiner.sample()).peers === 1, () => 'joiner found no peer', 10000);
    if (!early) {
      await sleep(1000);
      joiner.send({type: 'sync', enabled: true});
    }
    await until(async () => Math.abs((await joiner.sample()).bpm - 97) < 0.01, () => 'joiner did not adopt the session tempo');
    assert(Math.abs((await running.sample()).bpm - 97) < 0.01, 'joining changed the session tempo');
    await until(async () => (await joiner.sample()).playing, () => `running peer not seen (sync ${early ? 'before' : 'after'} joining)`, 2000);
    await joiner.close();
    await running.close();
  }
}

try {
  await offlineSmoke();
  console.log('offline smoke passed');
  await abuseSmoke();
  console.log('abuse smoke passed');
  if (flags.link) {
    await linkSmoke();
    console.log('link smoke passed');
  }
} catch (error) {
  for (const [port, log] of helperLogs) console.error(`--- last log lines of the helper on ${port}\n${log().split('\n').slice(-12).join('\n')}`);
  throw error;
} finally {
  for (const child of children) child.kill();
}
