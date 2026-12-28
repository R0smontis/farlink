import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { EventEmitter, once } from 'node:events';
import { mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync, symlinkSync } from 'node:fs';
import { connect } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

const server = fileURLToPath(new URL('./server.mjs', import.meta.url));
const win = process.platform === 'win32';
const version = '2025-11-25';
const info = (protocolVersion, name) => ({
  protocolVersion, capabilities: {}, clientInfo: { name, version: '1' }
});
const line = value => JSON.stringify(value) + '\n';
const decode = reply => JSON.parse(reply.result.content[0].text);
const click = { frame_id: 'f1', operation_id: 'click_01', type: 'click', x: 0, y: 1 };
const terminal = { frame_id: 'f2', operation_id: 'term-001', command: 'example' };
const jpeg = '/9j/2Q=='; // JPEG boundary markers only. The bridge transports the bytes unchanged.

function fixture(t, shorten) {
  const home = mkdtempSync(join(tmpdir(), 'farlink-mcp-'));
  const dir = join(home, win ? 'Farlink' : '.farlink', 'mcp');
  const options = [];
  if (shorten) {
    // Accelerate just the expected deadline inside this isolated child.
    const hook = 'const schedule=setTimeout; globalThis.setTimeout=(fn,ms,...args)=>schedule(fn,ms==='
      + shorten + '?250:ms,...args)';
    options.push('--import', 'data:text/javascript,' + encodeURIComponent(hook));
  }
  const child = spawn(process.execPath, [...options, server], {
    env: { HOME: home, LOCALAPPDATA: home, USERPROFILE: home, ...(win && { SystemRoot: process.env.SystemRoot }) },
    stdio: 'pipe'
  });
  const exited = once(child, 'exit');
  const sockets = [];
  let stderr = '', stdout = '', seq = 0;
  child.stderr.on('data', chunk => { stderr += chunk; });
  const pending = new Map();
  const received = [];
  const replies = new EventEmitter();
  async function waitForReplies(count) {
    while (received.length < count) await once(replies, 'reply');
    return received;
  }
  createInterface({ input: child.stdout }).on('line', raw => {
    stdout += raw;
    const message = JSON.parse(raw);
    const callback = pending.get(message.id);
    if (callback) {
      pending.delete(message.id);
      callback(message);
    } else {
      received.push(message);
      replies.emit('reply');
    }
  });
  const files = () => readdirSync(dir);
  const secrets = [];
  t.after(async () => {
    for (const socket of sockets) socket.destroy();
    if (child.exitCode === null) child.kill('SIGKILL');
    await exited;
    rmSync(home, { recursive: true, force: true });
    assert.equal(stderr.length, 0);
    for (const token of secrets) assert.ok(!stdout.includes(token), 'credential in stdout');
  });
  function send(method, params, id) {
    child.stdin.write(line({ jsonrpc: '2.0', method, params, id }));
  }
  function rpc(method, params, id = ++seq) {
    const reply = new Promise(resolve => pending.set(id, resolve));
    send(method, params, id);
    return reply;
  }
  const call = (tool, args, id) => rpc('tools/call', { name: 'farlink_' + tool, arguments: args }, id);
  async function init(protocol = version, name = 'Test client') {
    const { result } = await rpc('initialize', info(protocol, name));
    send('notifications/initialized');
    return result;
  }
  async function request(mode) {
    const reply = decode(await call('request_access', { mode }));
    assert.deepEqual(Object.keys(reply).sort(), ['code', 'instructions', 'mode']);
    const [file] = files();
    const path = join(dir, file);
    const req = JSON.parse(readFileSync(path, 'utf8'));
    secrets.push(req.secret, req.proof);
    assert.equal(req.code, reply.code);
    assert.equal(req.mode, mode ?? 'view');
    return req;
  }
  async function tcp(req) {
    const socket = connect(req.port, '127.0.0.1');
    sockets.push(socket);
    const closed = new Promise(resolve => socket.once('close', resolve));
    socket.on('error', () => {});
    await once(socket, 'connect');
    const reader = createInterface({ input: socket })[Symbol.asyncIterator]();
    const next = async () => JSON.parse((await reader.next()).value);
    const hello = (overrides = {}) => ({
      version: 1, id: req.id, secret: req.secret, granted: req.mode,
      device: '测试机', expires: Date.now() + 60000, ...overrides
    });
    const write = message => socket.write(line(message));
    return { socket, closed, next, write, hello };
  }
  async function authorize(req, overrides) {
    const peer = await tcp(req);
    const bytes = Buffer.from(line(peer.hello(overrides)));
    const split = bytes.indexOf('测') + 1;
    peer.socket.write(bytes.subarray(0, split));
    peer.socket.write(bytes.subarray(split));
    const reply = await peer.next();
    assert.ok(reply.ok === true && reply.proof === req.proof);
    assert.deepEqual(files(), []);
    return peer;
  }
  async function eof() {
    child.stdin.end();
    assert.equal((await exited)[0], 0);
  }
  return { child, exited, dir, files, send, rpc, call, init, request, tcp, authorize, received, waitForReplies, eof };
}

const check = (name, fn) => test(name, { timeout: 8000 }, fn);

for (const protocol of [version, '2025-06-18', '2025-03-26', '2024-11-05', 'unknown']) {
  check('MCP negotiation ' + protocol, async t => {
    const f = fixture(t);
    assert.equal((await f.rpc('tools/list')).error.code, -32002);
    const response = await f.init(protocol);
    assert.equal(response.protocolVersion, protocol === 'unknown' ? version : protocol);
    assert.deepEqual(response.capabilities, { tools: {} });
    const { tools } = (await f.rpc('tools/list')).result;
    assert.equal(tools.length, 13);
    assert.ok(tools.every(tool => tool.inputSchema.additionalProperties === false));
    assert.deepEqual((await f.rpc('ping', {}, 'ping')).result, {});
    assert.equal((await f.rpc('unavailable')).error.code, -32601);
    f.child.stdin.write(line([{ id: 'a', jsonrpc: '2.0', method: 'ping' }]));
    // A later ping may complete before the asynchronous batch does.
    const [responseBatch] = await f.waitForReplies(1);
    if (protocol === '2025-03-26') assert.equal(responseBatch[0].id, 'a');
    else assert.equal(responseBatch.error.code, -32600);
    await f.eof();
  });
}

check('private atomic request, stable pairing, downgrade, wait and release', async t => {
  const f = fixture(t);
  await f.init(version, 'client\nsecret-should-be-hidden');
  const before = Date.now();
  const req = await f.request('terminal');
  assert.equal(req.client, 'MCP');
  assert.equal(req.version, 1);
  assert.match(req.id, /^[a-f0-9]{32}$/);
  assert.match(req.code, /^\d{6}$/);
  assert.ok([req.secret, req.proof].every(x => /^[a-f0-9]{64}$/.test(x)));
  assert.ok(req.proof !== req.secret);
  assert.ok(req.expires >= before + 120000 && req.expires <= Date.now() + 120000);
  assert.deepEqual(f.files(), ['request-' + req.id + '.json']);
  if (!win) {
    assert.equal(statSync(f.dir).mode & 0o777, 0o700);
    assert.equal(statSync(join(f.dir, f.files()[0])).mode & 0o777, 0o600);
  }
  const again = decode(await f.call('request_access', { mode: 'control' }));
  assert.equal(again.mode, 'terminal');
  assert.equal(again.code, req.code);
  assert.equal(f.files().length, 1);
  assert.equal(decode(await f.call('status', { wait_ms: 10 })).state, 'pending');
  const waiting = f.call('status', { wait_ms: 25000 });
  const peer = await f.authorize(req, { granted: 'view' });
  const status = decode(await waiting);
  assert.equal(status.state, 'authorized');
  assert.equal(status.device, '测试机');
  assert.equal(status.mode, 'view');
  assert.equal(decode(await f.call('action', click)).error, 'permission_denied');
  assert.equal(decode(await f.call('terminal', terminal)).error, 'permission_denied');
  assert.equal((await f.call('request_access')).result.isError, true);
  assert.equal(decode(await f.call('release', {})).state, 'idle');
  await peer.closed;
  assert.equal(decode(await f.call('screenshot')).error, 'not_authorized');
  const newReq = await f.request();
  assert.notEqual(newReq.id, req.id);
  await f.eof();
  assert.deepEqual(f.files(), []);
});

check('reject browser traffic, overlong or invalid UTF-8, bad credentials, escalation and competing sockets', async t => {
  const f = fixture(t);
  await f.init();
  const req = await f.request();
  assert.equal(req.client, 'Test client');
  for (const invalid of [
    'GET / HTTP/1.1', 'POST / HTTP/1.1\r\n', '{' + ' '.repeat(4096), Buffer.from([123, 255, 125, 10]),
    { version: 2 }, { granted: 'control' }, { id: 'bad' }, { secret: req.proof },
    { expires: Date.now() - 10 }, { expires: Date.now() + 1900000 }
  ]) {
    const peer = await f.tcp(req);
    if (typeof invalid === 'string' || Buffer.isBuffer(invalid)) peer.socket.write(invalid);
    else peer.write(peer.hello(invalid));
    await peer.closed;
  }
  const first = await f.tcp(req);
  const second = await f.tcp(req);
  first.write(first.hello());
  second.write(second.hello());
  const replies = await Promise.allSettled([first.next(), second.next()]);
  assert.equal(replies.filter(r => r.value?.proof === req.proof).length, 1);
  assert.deepEqual(f.files(), []);
  await f.eof();
  await Promise.all([first.closed, second.closed]);
});

check('exact socket arguments, JPEG passthrough, frame and operation binding, busy, no retry', async t => {
  const f = fixture(t);
  await f.init();
  const peer = await f.authorize(await f.request('terminal'));
  const screenshot = f.call('screenshot');
  assert.deepEqual(await peer.next(), { id: 1, tool: 'farlink_screenshot', args: { max_width: 1440, max_height: 900 } });
  assert.equal(decode(await f.call('action', click)).error, 'busy');
  peer.write({ id: 1, ok: true, data: { frame_id: 'f1' }, image: jpeg });
  const reply = await screenshot;
  assert.deepEqual(decode(reply), { frame_id: 'f1' });
  assert.deepEqual(reply.result.content[1], { type: 'image', mimeType: 'image/jpeg', data: jpeg });
  const action = f.call('action', click);
  assert.deepEqual(await peer.next(), { id: 2, tool: 'farlink_action', args: { ...click, wait_ms: 220 } });
  peer.write({ id: 2, ok: true, data: { frame_id: 'f2' }, image: jpeg });
  assert.equal(decode(await action).frame_id, 'f2');
  assert.equal(decode(await f.call('action', click)).error, 'duplicate_operation');
  assert.equal(decode(await f.call('action', { ...click, operation_id: 'click_02' })).error, 'stale_frame');
  const command = f.call('terminal', terminal);
  assert.deepEqual(await peer.next(), { id: 3, tool: 'farlink_terminal', args: { ...terminal, wait_ms: 600 } });
  peer.write({ id: 3, ok: false, error: 'user_declined' });
  assert.equal(decode(await command).error, 'user_declined');
  assert.equal(decode(await f.call('terminal', terminal)).error, 'duplicate_operation');
  const pending = f.call('screenshot');
  assert.equal((await peer.next()).id, 4);
  peer.socket.end();
  assert.equal(decode(await pending).error, 'disconnected');
  assert.equal(decode(await f.call('status')).state, 'idle');
});

check('workspace permission cannot survive a downgrade', async t => {
  const f = fixture(t);
  await f.init();
  const peer = await f.authorize(await f.request('workspace'), { granted: 'terminal' });
  for (const [name, args] of [
    ['inspect', { kind: 'tree' }], ['files', { action: 'list' }],
    ['exec', { command: 'status', operation_id: 'exec-task' }], ['job', { action: 'list' }]
  ]) assert.equal(decode(await f.call(name, args)).error, 'permission_denied');
  const status = f.call('session');
  assert.deepEqual(await peer.next(), { id: 1, tool: 'farlink_session', args: {} });
  peer.write({ id: 1, ok: true, data: { workspace: false } });
  assert.equal(decode(await status).workspace, false);
});

check('workspace rejects mixed fields and client-provided connection options', async t => {
  const f = fixture(t);
  await f.init();
  const op = { operation_id: 'example-01' };
  const ref = { snapshot_id: 'snapshot1', element_id: 3 };
  for (const [name, args] of [
    ['inspect', { kind: 'tree', element_id: 1 }],
    ['inspect', { kind: 'apps', ...ref }],
    ['inspect', { kind: 'windows', max_depth: 1 }],
    ['element', { action: 'press', ...op, ...ref, value: 'x' }],
    ['element', { action: 'set_value', ...op, ...ref }],
    ['launch', { ...op, application: '/app' }],
    ['files', { action: 'upload', path: '/file', ...op }],
    ['files', { action: 'list', local: true }],
    ['files', { action: 'mkdir', path: '/', name: '../dir', ...op }],
    ['exec', { ...op, command: 'status', host: 'other' }],
    ['exec', { ...op, command: 'a\u202eb' }],
    ['exec', { ...op, command: 'a\nb' }],
    ['exec', { ...op, command: 'status', timeout_ms: 300001 }],
    ['job', { action: 'cancel', job_id: 'example1' }],
    ['job', { action: 'get', job_id: 'example1', ...op }]
  ]) assert.equal((await f.call(name, args)).error.code, -32602);
});

check('workspace commands default to bounded waits and share replay protection across tools', async t => {
  const f = fixture(t);
  await f.init();
  const peer = await f.authorize(await f.request('workspace'));
  const args = { operation_id: 'example-01', command: 'status' };
  const submitted = f.call('exec', args);
  assert.deepEqual(await peer.next(), {
    id: 1, tool: 'farlink_exec', args: { ...args, timeout_ms: 60000, wait_ms: 1000 }
  });
  peer.write({ id: 1, ok: false, error: 'operation_declined' });
  assert.equal(decode(await submitted).error, 'operation_declined');
  for (const [tool, next] of [
    ['exec', args], ['action', click], ['launch', { app_id: 'example1' }],
    ['files', { action: 'download', path: '/file', destination: '/tmp' }],
    ['job', { action: 'cancel', job_id: 'example1' }]
  ]) assert.equal(decode(await f.call(tool, { ...next, operation_id: args.operation_id })).error, 'duplicate_operation');
});

check('schema validation precedes routing', async t => {
  const f = fixture(t);
  await f.init();
  for (const [name, args] of [
    ['other', {}], ['request_access', { mode: 'admin' }], ['release', { approve: true }],
    ['status', { wait_ms: 25001 }], ['screenshot', { max_width: 319 }], ['screenshot', { max_height: 1601 }],
    ['action', { ...click, x: 1.5 }], ['action', { ...click, operation_id: 'bad' }],
    ['action', { ...click, type: 'drag' }], ['action', { ...click, text: 'hidden' }],
    ['action', { ...click, type: 'scroll', delta: 13 }], ['action', { ...click, frame_id: '' }],
    ['action', { ...click, type: 'key', keys: [] }], ['action', { ...click, wait_ms: 2001 }],
    ['terminal', { ...terminal, command: 'a\nb' }], ['terminal', { ...terminal, command: 'a\u2028b' }],
    ['terminal', { ...terminal, command: 'x'.repeat(1001) }], ['terminal', null]
  ]) assert.equal((await f.call(name, args)).error.code, -32602);
  for (const fields of [
    { type: 'move', x: 1, y: 2 }, { ...click, type: 'double_click', button: 'right' },
    { ...click, type: 'drag', to_x: 3, to_y: 4 }, { ...click, type: 'scroll', delta: -12 },
    { type: 'key', keys: ['CTRL', 'A'] }, { type: 'type', text: '😀'.repeat(1000) }
  ]) {
    const action = { frame_id: 'f1', operation_id: 'action-01', ...fields };
    assert.equal(decode(await f.call('action', action)).error, 'not_authorized');
  }
});

check('cancel a wait without losing pairing, cancel a sent call by closing the channel', async t => {
  const f = fixture(t);
  await f.init();
  const req = await f.request('control');
  f.send('tools/call', { name: 'farlink_status', arguments: { wait_ms: 20000 } }, 'wait');
  f.send('notifications/cancelled', { requestId: 'wait' });
  const peer = await f.authorize(req);
  assert.equal(decode(await f.call('terminal', terminal)).error, 'permission_denied');
  f.send('tools/call', { name: 'farlink_action', arguments: click }, 'act');
  assert.equal((await peer.next()).id, 1);
  f.send('notifications/cancelled', { requestId: 'act' });
  await peer.closed;
  assert.equal(decode(await f.call('status')).state, 'idle');
  assert.deepEqual(f.received, []);
});

for (const [tool, ms] of [['screenshot', 15000], ['terminal', 70000]]) {
  check(tool + ' timeout tears down grant', async t => {
    const f = fixture(t, ms);
    await f.init();
    const peer = await f.authorize(await f.request('terminal'));
    const waiting = f.call(tool, tool === 'terminal' ? terminal : {});
    assert.equal((await peer.next()).id, 1);
    assert.equal(decode(await waiting).error, 'timeout');
    await peer.closed;
    assert.equal(decode(await f.call('status')).state, 'idle');
  });
}

check('expiry removes pairing files, unblocks waiters and closes granted channels', async t => {
  const f = fixture(t, 120000);
  await f.init();
  await f.request();
  assert.equal(decode(await f.call('status', { wait_ms: 25000 })).state, 'idle');
  assert.deepEqual(f.files(), []);
  const peer = await f.authorize(await f.request(), { expires: Date.now() + 300 });
  await peer.closed;
  assert.equal(decode(await f.call('status')).state, 'idle');
});

check('release interrupts active operation; unexpected replies or reflected credentials fail closed', async t => {
  const f = fixture(t);
  await f.init();
  for (const problem of ['release', 'id', 'image', 'secret', 'proof']) {
    const req = await f.request();
    const peer = await f.authorize(req);
    const pending = f.call('screenshot');
    await peer.next();
    if (problem === 'release') await f.call('release');
    else peer.write({
      id: problem === 'id' ? 100 : 1, ok: true,
      data: { nested: [req[problem]] }, image: problem === 'image' ? 'data:image/jpeg;base64,' + jpeg : jpeg
    });
    assert.equal(decode(await pending).error, problem === 'release' ? 'released' : 'invalid_response');
    await peer.closed;
    assert.equal(decode(await f.call('status')).state, 'idle');
  }
});

check('stdio parse errors recover, overlong unterminated UTF-8 input fails closed', async t => {
  const f = fixture(t);
  await f.init();
  f.child.stdin.write('{\n');
  f.child.stdin.write(Buffer.from([123, 255, 125, 10]));
  const errors = await f.waitForReplies(2);
  assert.deepEqual(errors.map(msg => msg.error.code), [-32700, -32700]);
  assert.deepEqual((await f.rpc('ping')).result, {});
  await f.request();
  f.child.stdin.write('界'.repeat(22000));
  assert.equal((await f.exited)[0], 0);
  assert.equal((await f.waitForReplies(3)).at(-1).error.message, 'Input too large');
  assert.deepEqual(f.files(), []);
});

check('socket 12 MiB limit in bytes inclusive, no newline needed to stop an overflow', async t => {
  const f = fixture(t);
  await f.init();
  const peer = await f.authorize(await f.request());
  const limit = 12 * 1024 * 1024;
  const screenshot = f.call('screenshot');
  await peer.next();
  const valid = JSON.stringify({ id: 1, ok: true, data: { name: '界' } });
  peer.socket.write(valid + ' '.repeat(limit - Buffer.byteLength(valid)) + '\n');
  assert.deepEqual(decode(await screenshot), { name: '界' });
  const oversized = f.call('screenshot');
  await peer.next();
  peer.socket.write('{' + '界'.repeat(limit / 3));
  assert.equal((await oversized).result.isError, true);
  await peer.closed;
});

if (!win) check('refuse redirected pairing directory', async t => {
  const f = fixture(t);
  await f.init();
  mkdirSync(join(f.dir, '..'), { mode: 0o700 });
  symlinkSync('..', f.dir);
  assert.equal(decode(await f.call('request_access')).error, 'pairing_failed');
  assert.deepEqual(f.files(), ['.farlink']);
});
