'use strict';

// Native scanner CLI, no baseline, remote reporting or repository config.
// Match the same version on both platforms before scanning any package.
const { spawnSync } = require('node:child_process');
const { createHash } = require('node:crypto');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const expected = {
  linux: '4ed9dc6b03c88496964c24e12078ae9400be73bc483f4da3c7c0b6dd24a9aa89',
  win32: '5930a1faeeabd9995bb339493c1a9bb8cc969e609a6e49c73ddafad58d0f5f84'
};
const root = path.resolve(__dirname, '../..');
const scanner = process.argv[2];
if (process.argv.length !== 3 || !path.isAbsolute(scanner) || !expected[process.platform] || process.arch !== 'x64') {
  throw Error('Pass the absolute path of the verified Blood Scanner 0.20.2 for Windows or Linux x64.');
}
const stage = fs.mkdtempSync(path.join(os.tmpdir(), 'scopedfs-scan-'));
try {
  const binary = path.join(stage, path.basename(scanner));
  fs.copyFileSync(scanner, binary, fs.constants.COPYFILE_EXCL);
  if (createHash('sha256').update(fs.readFileSync(binary)).digest('hex') !== expected[process.platform]) {
    throw Error('Blood Scanner checksum mismatch.');
  }
  fs.chmodSync(binary, 0o700);
  const env = process.platform === 'win32' ? { SystemRoot: process.env.SystemRoot } : { PATH: '/usr/bin:/bin', HOME: stage };
  for (const target of ['.', 'library']) {
    const args = ['scan', path.join(root, target), '--profile', 'default', '--min-score', '90',
      '--fail-on-severity', 'high', '--format', 'json'];
    const { status, stdout } = spawnSync(binary, args, {
      cwd: stage, env, encoding: 'utf8', timeout: 120000, maxBuffer: 4 * 1024 * 1024
    });
    if (![0, 1, 3].includes(status)) throw Error('Blood Scanner failed for ' + target);
    const result = JSON.parse(stdout);
    const { decision, coverage, severityCounts, tool } = result;
    if (result.schemaVersion !== 'blood-scan-result.v2' || tool.name !== 'blood-scanner' || tool.version !== '0.20.2') {
      throw Error('Unexpected scanner report version.');
    }
    console.log(target + ': ' + JSON.stringify({ grade: decision.grade, score: decision.score, gate: decision.gate,
      complete: coverage.complete, checked: coverage.filesChecked, seen: coverage.filesSeen,
      high: severityCounts.high, critical: severityCounts.critical,
      findings: result.rules.filter(rule => rule.outcome === 'failed').map(rule => rule.id) }));
    if (status !== 0 || !Number.isInteger(decision.score) || decision.score < 90 ||
        coverage.complete !== true || coverage.filesChecked < 1 || coverage.gaps.some(gap => gap.required) ||
        severityCounts.high !== 0 || severityCounts.critical !== 0) process.exitCode = 1;
  }
} finally {
  fs.rmSync(stage, { recursive: true, force: true });
}
