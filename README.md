# blood-scoped-fs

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
