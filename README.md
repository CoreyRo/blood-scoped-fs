# blood-scoped-fs

<p align="center">
  <a href="https://blood-lang.org/"><img alt="Blood 0.0.30" src="https://img.shields.io/badge/Blood-0.0.30-ff6156?style=flat-square"></a>
  <a href="https://github.com/anomalyco/blood"><img alt="Canonical Blood repository" src="https://img.shields.io/badge/Canonical-anomalyco%2Fblood-dc1f3a"></a>
  <a href="docs/usage.md#platform-requirements"><img alt="Windows x64" src="https://img.shields.io/badge/Windows-x64-22252c?style=flat-square"></a>
  <a href="docs/usage.md#platform-requirements"><img alt="Linux x64" src="https://img.shields.io/badge/Linux-x64-22252c?style=flat-square"></a>
  <a href="LICENSE"><img alt="MIT license" src="https://img.shields.io/badge/License-MIT-22252c?style=flat-square"></a>
  <a href="https://github.com/CoreyRo/blood-scoped-fs/actions/runs/53215585719"><img alt="Blood Scanner 0.20.2 · 92/100 (A) · repository at d931cbe" src="https://img.shields.io/badge/Blood%20Scanner%200.20.2-92%2F100%20(A)%20%C2%B7%20d931cbe-238636?style=flat-square"></a>
  <a href="https://github.com/CoreyRo/blood-scoped-fs/actions/workflows/scan.yml"><img alt="Blood scan on main" src="https://github.com/CoreyRo/blood-scoped-fs/actions/workflows/scan.yml/badge.svg?branch=main"></a>
  <a href="https://github.com/CoreyRo/blood-scoped-fs/actions/workflows/test.yml"><img alt="Native checks on main" src="https://github.com/CoreyRo/blood-scoped-fs/actions/workflows/test.yml/badge.svg?branch=main"></a>
</p>

`scopedfs` is a Blood library for giving a component access to one file or one storage slot. The host opens a directory and chooses the permitted operation. A read consumer receives an opaque handle and a byte limit. Its API has no path parameter.

```blood
namespace consumer

pub fn observe(approved: scopedfs.ExactRead) -> Option<Vec<u8>> needs { scopedfs.ReadOps } {
    scopedfs.read(approved)
}
```

For example, a host can grant a renderer access to `reports/summary.txt` up to 16 KiB. The renderer can read updated contents under that name while the owner remains open. Closing the owner revokes subsequent reads through every copy of the grant.

| Handle | What the host selects | What the consumer can do |
| --- | --- | --- |
| `ExactRead` | One relative filename and a byte limit | Read its entire contents, up to 2 MiB |
| `CheckpointSlot` | One of 1,024 slots in a provisioned ledger | Check its state, claim it, commit up to 128 KiB, and read the published record |
| `CheckpointMemory` | The memory record in one ledger | Read or replace up to 64 KiB |
| `IndexSlot` | One generation and slot in a private index directory | Read or publish up to 1 MiB at that location, subject to the supplied services |

## Build locally

The library manifest declares **scopedfs 0.1.0**. The workspace pins **Blood 0.0.30**. The library lives in [library/](library/) and includes native C code for Windows and Linux. Use the matching Blood compiler and a C toolchain supported by that compiler. From the repository root, run:

```sh
blood check --frozen --offline
blood build --frozen --offline owner.main
```

The [host example](host/main.blood) reads the file named `allowed.txt` under the directory supplied in `SCOPED_FS_FIXTURE_ROOT`. The [consumer package](consumer/observe.blood) receives only the delegated read handle.

[Using scopedfs](docs/usage.md) covers Git dependency pins, host and consumer wiring, storage slots, revocation, and platform requirements.

[Blood resource manifest](blood-resource.json)
