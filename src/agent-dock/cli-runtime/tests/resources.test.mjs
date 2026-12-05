import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs/promises';
import { createHash } from 'node:crypto';
import os from 'node:os';
import path from 'node:path';
import { createOwnedPlan, readOwnedPlan, cleanupOwnedPlan } from '../common/resources.mjs';

async function fixture(t) {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'owned-plan-'));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  return {
    operation: 'prepare-resume',
    requestId: 'op',
    client: { kind: 'codex', configuredPath: 'C:/codex.exe' },
    scope: { workspaceId: 'p', agentId: 'a', projectPath: root },
    session: { appSessionId: 's', nativeSessionId: 'exactResumeId' },
    instance: { id: 'i', generation: 1 },
    privateResourceDirectory: path.join(root, 'private')
  };
}

const launch = {
  configuredPath: 'C:/codex.exe',
  resolvedExecutable: 'C:/codex.exe',
  version: '1',
  argv: ['--resume', 'exactResumeId'],
  cwd: 'C:/project',
  mode: 'resume',
  expectedNativeSessionId: 'exactResumeId',
  allowedEnvironmentChanges: {}
};
const cleanup = (request, result) => ({
  ...request, operation: 'cleanup-plan', launchPlanId: result.launchPlanId
});

test('create/read/idempotence/cleanup preserve exact resume and extra sentinel', async t => {
  const request = await fixture(t);
  const result = await createOwnedPlan(request, launch, { 'config.json': '{}' });
  assert.deepEqual(await createOwnedPlan(request, launch, { 'config.json': '{}' }), result);
  const query = cleanup(request, result);
  const plan = await readOwnedPlan(query);
  assert.equal(plan.expectedNativeSessionId, 'exactResumeId');
  assert.deepEqual(plan.argv, ['--resume', 'exactResumeId']);
  await fs.writeFile(path.join(request.privateResourceDirectory, 'sentinel'), 'safe');
  assert.deepEqual(await cleanupOwnedPlan(query), {});
  assert.equal(await fs.readFile(path.join(request.privateResourceDirectory, 'sentinel'), 'utf8'), 'safe');
  await assert.rejects(cleanupOwnedPlan(query));
});

test('same operation rejects changed launch and every nested owner field', async t => {
  const request = await fixture(t);
  const result = await createOwnedPlan(request, launch);
  await assert.rejects(createOwnedPlan(request, { ...launch, version: '2' }));
  const drifts = [
    ['client', 'kind', 'other'], ['client', 'configuredPath', 'C:/other.exe'],
    ['scope', 'workspaceId', 'other'], ['scope', 'agentId', 'other'],
    ['scope', 'projectPath', 'C:/other'], ['session', 'appSessionId', 'other'],
    ['session', 'nativeSessionId', 'other'], ['instance', 'id', 'other'],
    ['instance', 'generation', 2]
  ];
  for (const [field, key, value] of drifts) {
    const changed = { ...request, [field]: { ...request[field], [key]: value } };
    await assert.rejects(readOwnedPlan(cleanup(changed, result)));
    await assert.rejects(cleanupOwnedPlan(cleanup(changed, result)));
    await assert.rejects(createOwnedPlan(changed, launch));
    await fs.access(result.planPath);
  }
  await assert.rejects(readOwnedPlan({ ...cleanup(request, result), requestId: 'other' }));
  await assert.rejects(readOwnedPlan({ ...cleanup(request, result), launchPlanId: 'unknown' }));
});

test('incomplete identity and invalid native recovery reject before directory creation', async t => {
  const variants = [
    r => { delete r.requestId; },
    r => { delete r.operation; },
    r => { delete r.client.kind; },
    r => { delete r.client.configuredPath; },
    r => { delete r.scope.workspaceId; },
    r => { delete r.scope.agentId; },
    r => { delete r.scope.projectPath; },
    r => { delete r.session.appSessionId; },
    r => { delete r.session.nativeSessionId; },
    r => { delete r.instance.id; },
    r => { r.instance.generation = 0; }
  ];
  for (const mutate of variants) {
    const request = await fixture(t);
    mutate(request);
    await assert.rejects(createOwnedPlan(request, launch));
    await assert.rejects(fs.access(request.privateResourceDirectory));
  }
  const request = await fixture(t);
  await assert.rejects(createOwnedPlan(request, { ...launch, expectedNativeSessionId: 'other' }));
  await assert.rejects(fs.access(request.privateResourceDirectory));
});

test('unsafe names and aliases reject before creation', async t => {
  const invalid = [
    { '../x': 'x' }, { '/x': 'x' }, { 'C:\\x': 'x' }, { 'x//y': 'x' },
    { X: '1', x: '2' }, { 'launch-plan.json': 'x' },
    { 'owned-resources.json': 'x' }, { 'x\\y': '1', 'x/y': '2' }
  ];
  for (const files of invalid) {
    const request = await fixture(t);
    await assert.rejects(createOwnedPlan(request, launch, files));
    await assert.rejects(fs.access(request.privateResourceDirectory));
  }
});

test('file and manifest tampering never partially deletes', async t => {
  for (const target of ['config.json', 'owned-resources.json']) {
    const request = await fixture(t);
    const result = await createOwnedPlan(request, launch, { 'config.json': '{}' });
    await fs.appendFile(path.join(request.privateResourceDirectory, target), 'tampered');
    await assert.rejects(cleanupOwnedPlan(cleanup(request, result)));
    await fs.access(result.planPath);
  }
});

test('valid hash sentinel injection and canonical root tampering reject without deletion', async t => {
  for (const mutateRoot of [false, true]) {
    const request = await fixture(t);
    const result = await createOwnedPlan(request, launch, { 'config.json': '{}' });
    const sentinel = path.join(request.privateResourceDirectory, 'sentinel');
    await fs.writeFile(sentinel, 'safe');
    const manifest = JSON.parse(await fs.readFile(result.manifestPath, 'utf8'));
    if (mutateRoot) {
      manifest.canonicalResourceDirectory = path.dirname(request.privateResourceDirectory);
    } else {
      manifest.files.push({
        path: 'sentinel', sha256: createHash('sha256').update('safe').digest('hex')
      });
    }
    await fs.writeFile(result.manifestPath, JSON.stringify(manifest));
    await assert.rejects(cleanupOwnedPlan(cleanup(request, result)));
    await fs.access(result.planPath);
    await fs.access(path.join(request.privateResourceDirectory, 'config.json'));
    assert.equal(await fs.readFile(sentinel, 'utf8'), 'safe');
  }
});

test('junction to outside rejected and sentinel remains', async t => {
  const request = await fixture(t);
  const outside = path.join(path.dirname(request.privateResourceDirectory), 'outside');
  await fs.mkdir(outside);
  await fs.writeFile(path.join(outside, 'sentinel'), 'safe');
  await fs.symlink(outside, request.privateResourceDirectory, 'junction');
  await assert.rejects(createOwnedPlan(request, launch));
  assert.equal(await fs.readFile(path.join(outside, 'sentinel'), 'utf8'), 'safe');
});

test('malformed, duplicate-key, oversized and invalid UTF8 manifest reject intact', async t => {
  const badContents = [
    Buffer.from('['),
    Buffer.from('{"manifestVersion":1,"manifestVersion":1}'),
    Buffer.alloc(1024 * 1024 + 1, 32),
    Buffer.from([0x7b, 0xff, 0x7d])
  ];
  for (const content of badContents) {
    const request = await fixture(t);
    const result = await createOwnedPlan(request, launch);
    await fs.writeFile(result.manifestPath, content);
    await assert.rejects(cleanupOwnedPlan(cleanup(request, result)));
    await fs.access(result.planPath);
  }
});

test('oversized otherwise valid manifest is refused before cleanup', async t => {
  const request = await fixture(t);
  const result = await createOwnedPlan(request, launch);
  const original = await fs.readFile(result.manifestPath);
  await fs.writeFile(result.manifestPath, Buffer.concat([original, Buffer.alloc(1024 * 1024, 32)]));
  await assert.rejects(cleanupOwnedPlan(cleanup(request, result)));
  await fs.access(result.planPath);
});

test('prepare-new nested file map creates and removes only owned empty directories', async t => {
  const request = await fixture(t);
  request.operation = 'prepare-new';
  delete request.session.nativeSessionId;
  const initialLaunch = { ...launch, mode: 'new', argv: [] };
  delete initialLaunch.expectedNativeSessionId;
  const result = await createOwnedPlan(request, initialLaunch, { 'plugin/config.json': '{"中文":true}' });
  assert.equal(await fs.readFile(path.join(request.privateResourceDirectory, 'plugin/config.json'), 'utf8'), '{"中文":true}');
  assert.equal((await readOwnedPlan(cleanup(request, result))).mode, 'new');
  assert.deepEqual(await cleanupOwnedPlan(cleanup(request, result)), {});
  await assert.rejects(fs.access(request.privateResourceDirectory));
});

test('missing or linked listed file prevents any cleanup', async t => {
  for (const linked of [false, true]) {
    const request = await fixture(t);
    const result = await createOwnedPlan(request, launch, { 'config.json': '{}' });
    const config = path.join(request.privateResourceDirectory, 'config.json');
    await fs.unlink(config);
    if (linked) {
      const outside = path.join(path.dirname(request.privateResourceDirectory), 'external');
      await fs.mkdir(outside);
      await fs.symlink(outside, config, 'junction');
    }
    await assert.rejects(cleanupOwnedPlan(cleanup(request, result)));
    await fs.access(result.planPath);
    await fs.access(result.manifestPath);
  }
});


test('oversized serialized plan rejects before new or existing empty directory writes', async t => {
  for (const existing of [false, true]) {
    const request = await fixture(t);
    if (existing) await fs.mkdir(request.privateResourceDirectory);
    const oversizedLaunch = { ...launch, argv: ['中'.repeat(400000)] };
    await assert.rejects(createOwnedPlan(request, oversizedLaunch), { code: 'OwnedResourceInvalid' });
    if (existing) assert.deepEqual(await fs.readdir(request.privateResourceDirectory), []);
    else await assert.rejects(fs.access(request.privateResourceDirectory));
  }
});

test('oversized serialized manifest rejects before any mapped files are written', async t => {
  const files = Object.fromEntries(Array.from({ length: 5000 }, (_, index) => [
    `${'中'.repeat(50)}-${index}.json`, ''
  ]));
  for (const existing of [false, true]) {
    const request = await fixture(t);
    if (existing) await fs.mkdir(request.privateResourceDirectory);
    await assert.rejects(createOwnedPlan(request, launch, files), { code: 'OwnedResourceInvalid' });
    if (existing) assert.deepEqual(await fs.readdir(request.privateResourceDirectory), []);
    else await assert.rejects(fs.access(request.privateResourceDirectory));
  }
});

test('mapped file count and path byte limits reject without directory creation', async t => {
  const excessiveCount = Object.fromEntries(Array.from({ length: 8193 }, (_, index) => [`${index}.json`, '']));
  for (const files of [excessiveCount, { ['中'.repeat(342)]: '' }]) {
    const request = await fixture(t);
    await assert.rejects(createOwnedPlan(request, launch, files), { code: 'OwnedResourceInvalid' });
    await assert.rejects(fs.access(request.privateResourceDirectory));
  }
});

test('separate bounded config files may together exceed metadata byte limit', async t => {
  const request = await fixture(t);
  const files = { 'one.json': 'a'.repeat(600000), 'two.json': 'b'.repeat(600000) };
  const result = await createOwnedPlan(request, launch, files);
  assert.equal((await readOwnedPlan(cleanup(request, result))).launchPlanId, result.launchPlanId);
  assert.deepEqual(await cleanupOwnedPlan(cleanup(request, result)), {});
  await assert.rejects(fs.access(request.privateResourceDirectory));
});
test('generated identity requires new mode and explicit nonempty marker and never bypasses resume owner', async t => {
 const resume=await fixture(t);
 await assert.rejects(createOwnedPlan(resume,{...launch,nativeIdentityOrigin:'generated'}),{code:'OwnedResourceInvalid'});
 await assert.rejects(createOwnedPlan(resume,{...launch,expectedNativeSessionId:'other',nativeIdentityOrigin:'generated'}),{code:'OwnedResourceInvalid'});
 const request={...resume,operation:'prepare-new',session:{appSessionId:'s'}};
 for(const value of [
 {...launch,mode:'new'},
 {...launch,mode:'resume',nativeIdentityOrigin:'generated'},
 {...launch,mode:'invalid',nativeIdentityOrigin:'generated'},
 {...launch,mode:'new',nativeIdentityOrigin:'generated',expectedNativeSessionId:''},
 {...launch,mode:'new',nativeIdentityOrigin:'generated',expectedNativeSessionId:undefined}
 ]) await assert.rejects(createOwnedPlan(request,value),{code:'OwnedResourceInvalid'});
 const valid={...launch,mode:'new',nativeIdentityOrigin:'generated'};
 const result=await createOwnedPlan(request,valid);
 assert.equal((await readOwnedPlan(cleanup(request,result))).nativeIdentityOrigin,'generated');
 await cleanupOwnedPlan(cleanup(request,result));
 await assert.rejects(fs.stat(request.privateResourceDirectory),{code:'ENOENT'});
});

test('execution receipt binds owner, rejects concurrent consumption and protects foreign receipt', async t => {
  const { consumeOwnedPlan } = await import('../common/resources.mjs');
  const request = await fixture(t);
  const result = await createOwnedPlan(request, launch);
  const query = cleanup(request, result);
  const outcomes = await Promise.allSettled([consumeOwnedPlan(query), consumeOwnedPlan(query)]);
  assert.equal(outcomes.filter(value => value.status === 'fulfilled').length, 1);
  await readOwnedPlan(query);
  const receipt = path.join(request.privateResourceDirectory, 'execution-receipt.json');
  const original = await fs.readFile(receipt, 'utf8');
  const foreign = JSON.parse(original);
  foreign.owner.instance.generation++;
  await fs.writeFile(receipt, JSON.stringify(foreign));
  await assert.rejects(readOwnedPlan(query));
  await assert.rejects(cleanupOwnedPlan(query));
  assert.equal(await fs.readFile(receipt, 'utf8'), JSON.stringify(foreign));
  await fs.writeFile(receipt, original);
  await cleanupOwnedPlan(query);
  await assert.rejects(fs.stat(receipt));
});

test('late claim after complete cleanup cannot return an executable plan', async t => {
  const { consumeOwnedPlan } = await import('../common/resources.mjs');
  const { default: mutableFs } = await import('node:fs/promises');
  const { syncBuiltinESMExports } = await import('node:module');
  const request = await fixture(t);
  const result = await createOwnedPlan(request, launch);
  const query = cleanup(request, result);
  await fs.writeFile(path.join(request.privateResourceDirectory, 'sentinel'), 'keep');
  const original = mutableFs.writeFile;
  let release, reached;
  const paused = new Promise(resolve => { reached = resolve; });
  const gate = new Promise(resolve => { release = resolve; });
  mutableFs.writeFile = async function(target, ...args) {
    if (path.basename(target) === 'execution-receipt.json') { reached(); await gate; }
    return original.call(this, target, ...args);
  };
  syncBuiltinESMExports();
  try {
    const late = consumeOwnedPlan(query);
    const rejected = assert.rejects(late);
    await paused;
    await cleanupOwnedPlan(query);
    release();
    await rejected;
    assert.equal(await fs.readFile(path.join(request.privateResourceDirectory, 'sentinel'), 'utf8'), 'keep');
  } finally {
    release(); mutableFs.writeFile = original; syncBuiltinESMExports();
  }
});
