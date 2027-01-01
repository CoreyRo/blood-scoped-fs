'use strict';

// Exercise the Git package resolver, including the library subdirectory and
// native grant, without publishing this checkout or contacting any remote.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { execFileSync } = require('node:child_process');


const project = path.resolve(__dirname, '../..');
const stage = fs.mkdtempSync(path.join(os.tmpdir(), 'scopedfs-consumer-'));
const app = path.join(stage, 'client');
const fixture = path.join(stage, 'files');
const exe = path.join(stage, process.platform === 'win32' ? 'client.exe' : 'client-bin');
const blood = process.env.BLOOD_BIN || 'blood';
const env = {
  ...process.env, BLOOD_TOOLCHAIN: 'local', BLOOD_TOOLCHAIN_AUTO: '0',
  BLOOD_CACHE_DIR: path.join(stage, 'cache'), BLOOD_PKG_CACHE: path.join(stage, 'packages')
};

function run(command, args, cwd, options = {}) {
  return execFileSync(command, args, { cwd, env, encoding: 'utf8', timeout: 120000, ...options });
}

try {
  const revision = run('git', ['rev-parse', '--verify', 'HEAD'], project).trim();
  assert.match(revision, /^[0-9a-f]{40}$/);
  const source = project.replaceAll('\\', '/');
  const dep = '.Git { url: ' + JSON.stringify(source) + ', rev: "' + revision + '", path: "library" }';
  fs.mkdirSync(app);
  fs.mkdirSync(fixture);
  fs.writeFileSync(path.join(fixture, 'allowed.txt'), 'delegated read');
  for (const file of ['host/main.blood', 'consumer/observe.blood']) {
    fs.mkdirSync(path.join(app, path.dirname(file)));
    fs.writeFileSync(path.join(app, file), run('git', ['show', revision + ':' + file], project));
  }
  fs.writeFileSync(path.join(app, 'workspace.blood'), 'Workspace { toolchain: "0.0.30", members: [".", "consumer"] }\n');
  fs.writeFileSync(path.join(app, 'package.blood'), 'Package { name: "owner", src: "host", entry: "owner.main", caps: [.Env, .Stdio], deps: [Dep { name: "scopedfs", source: ' + dep + ', allow_ffi: true }, Dep { name: "consumer" }] }\n');
  // Every direct edge to a fetched native package requires explicit consent.
  // This flag trusts the library's C code. It grants the consumer no host caps.
  fs.writeFileSync(path.join(app, 'consumer', 'package.blood'),
    'Package { name: "consumer", src: ".", caps: [], deps: [Dep { name: "scopedfs", source: ' + dep + ', allow_ffi: true }] }\n');
  run(blood, ['pkg', 'lock'], app);
  const lock = fs.readFileSync(path.join(app, 'package.lock'), 'utf8');
  assert.ok(lock.includes(revision) && lock.includes('library'), 'Missing pinned subdirectory');
  run(blood, ['check', '--frozen', '--offline'], app);
  run(blood, ['build', '--frozen', '--offline', 'owner.main', '-o', exe], app);
  assert.equal(run(exe, [], app, { env: { ...env, SCOPED_FS_FIXTURE_ROOT: fixture } }), 'delegated read');
  assert.equal(fs.readFileSync(path.join(app, 'package.lock'), 'utf8'), lock);
  const observation = path.join(app, 'consumer', 'observe.blood');
  const sourceText = fs.readFileSync(observation, 'utf8');
  const call = 'scopedfs.read(approved)';
  assert.ok(sourceText.includes(call), 'Consumer fixture needs updating');
  for (const [body, expected] of [
    ['provide { scopedfs.Bootstrap } { let _ = scopedfs.open_owner("."); .None }', /service_wiring: cannot provide .scopedfs\.Bootstrap/],
    ['let _ = scopedfs.Bootstrap.acquire(b"."); .None', /sealed_field_write: acquire is sealed/],
    ['provide { std.os.Libc } { .None }', /service_wiring: cannot provide .std\.os\.Libc/]
  ]) {
    fs.writeFileSync(observation, sourceText.replace(call, body));
    assert.throws(() => run(blood, ['check', '--offline', '--frozen'], app, { stdio: 'pipe' }),
      err => err.status === 1 && expected.test(err.stderr) && err.stderr.includes('consumer/observe.blood'));
  }
  console.log('External dependency at ' + revision + ' passed a delegated read and three authority checks.');
} finally {
  fs.rmSync(stage, { recursive: true, force: true });
}
