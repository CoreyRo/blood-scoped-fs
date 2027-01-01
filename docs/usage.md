# Using scopedfs

## Add the package

Use Blood 0.0.30. Pin the Git revision containing the library and specify the `library` subdirectory. The placeholders below stand for a trusted repository URL or absolute local checkout path and its full commit ID. For a local checkout, obtain that ID with `git rev-parse HEAD`.

```blood
Dep {
    name: "scopedfs",
    source: .Git { url: "<repository>", rev: "<full-commit-id>", path: "library" },
    allow_ffi: true
}
```

Use this dependency entry in every package that directly depends on the fetched `scopedfs` package, including a consumer with `caps: []`. Each direct dependency needs `allow_ffi: true` to link the native library. The consumer can still declare only `needs { scopedfs.ReadOps }`. The trusted entry point supplies the services and delegates the handle. A component with independent filesystem or native access retains that authority.

Run `blood pkg lock` from the consuming workspace and commit its generated `package.lock`. The first resolution needs access to the pinned repository. After the exact revision is cached locally, `blood check --frozen --offline` and `blood build --frozen --offline` can verify and build against the lock. The library manifest declares version 0.1.0. Its full Git revision pins the source used by your build.

## Delegate an exact read

Choose the root and relative name in trusted host code. Provide `scopedfs.Bootstrap` and `scopedfs.ReadOps` at the host entry point. Pass only the resulting `ExactRead` to the consumer.

```blood
namespace owner

pub fn read_summary(directory: str) -> Option<Vec<u8>> needs { scopedfs.Bootstrap, scopedfs.ReadOps } {
    let .Some(root) = scopedfs.open_owner(directory) else { return .None }
    defer scopedfs.close_owner(root)
    let .Some(file) = scopedfs.grant_read(root, "reports/summary.txt", 16384) else { return .None }
    consumer.observe(file)
}
```

A grant accepts a relative name with 1–64 slash-separated components. The full name is limited to 4,096 UTF-8 bytes and each component to 255 bytes. Absolute paths, empty or dot components, backslashes, Windows device names, alternate streams, trailing spaces or dots, and wildcard characters are rejected. Use a nonzero read limit up to 2,097,152 bytes.

Grant creation validates the name and limit. Each read resolves the name under the pinned directory and checks the resulting regular file. A missing file, oversized file, revoked handle, or rejected link returns `.None`. An empty file returns `.Some` with zero bytes. Replacing the file at the approved name can change what the next read sees. Coordinate concurrent updates if your reader requires a consistent version.

Handles may be copied. Closing the owner invalidates future reads through all its grants. An operation that already acquired a native handle may finish. Keep the owner alive for the entire delegation.

## Checkpoint a bounded result

For a new ledger, call `initialize_checkpoints(root)` with `Bootstrap` and `CheckpointAdmin`. It exclusively creates `checkpoints.bin` in the root. To reopen an existing valid ledger, use `open_checkpoints(root)`. Both return an optional `CheckpointOwner`. Select one slot with `grant_checkpoint(owner, slot)`. Close the checkpoint owner before closing the root. Keep the ledger file and its containing directory under host control.

```blood
namespace consumer

pub fn publish_once(slot: scopedfs.CheckpointSlot, data: [u8]) -> bool needs { scopedfs.CheckpointOps } {
    if data.len > scopedfs.CHECKPOINT_LIMIT { return false }
    if !scopedfs.checkpoint_claim(slot) { return false }
    scopedfs.checkpoint_commit(slot, data)
}
```

Valid slot numbers are 0 through 1,023. `checkpoint_state` returns 0 for empty, 1 for claimed, 2 for published, and −1 for invalid or unavailable. Only the checkpoint owner that acquired a claim can commit it. A claim left behind by a stopped process remains claimed when reopened. Choose an unused slot or reconcile the operation in the host before retrying. A published record can be read with `checkpoint_read`; it cannot be overwritten through this API.

To maintain a replaceable memory record, the host can separately issue a `CheckpointMemory` with `grant_memory(owner)`. The recipient can call `checkpoint_memory_read` and `checkpoint_memory_replace` with `CheckpointOps`. The limit is 65,536 bytes.

## Inspect a session directory

A host with the `Bootstrap` and `SessionInventory` services can call `session_inventory(root)`. It recognizes only `memory.txt`, `state-0.json` through `state-128.json`, `claim-0` through `claim-127`, and `checkpoints.bin`. An unrecognized entry causes the inventory to return `.None`. An empty recognized directory yields an empty vector.

To read a version 1 record, call `session_v1_read(root, name)` with `Bootstrap` and `ReadOps`. It accepts up to 64 KiB for memory, 128 KiB for state and 8 bytes for a claim. Claims must contain the exact bytes `claimed\n` with a final newline. The binary checkpoint ledger has its own slot API. During migration, `session_v1_unchanged` rechecks the recognized names and their bytes. `session_v1_retire` requires the separate `SessionRetirement` service and exclusively records a claim at a validated frontier.

## Publish a generation slot

Use a dedicated, host-controlled index directory. `open_index(root)` produces an optional `IndexOwner`. If the input files live in another root, use `index_separate(index, corpus)` to check the two roots before delegating storage. `grant_index(owner, generation, slot)` accepts a 64-character lowercase hexadecimal generation ID and a slot from 0 through 3. The generation is a caller-supplied identifier. Applications that use a content digest compute and verify it themselves.

`index_publish(slot, payload)` requires `IndexOps` and accepts 1–1,048,576 bytes. `index_read(slot)` returns an optional byte vector. The filename is derived from the generation and slot. Readers are responsible for validating the payload format. Publication installs a completed file at the final name without replacing any existing entry. Linux flushes the file and parent directory. Windows flushes the file before renaming it; parent-directory persistence after power loss is filesystem-dependent. A crash can leave an unreferenced temporary file when named staging is used. Use the index for rebuildable data, and verify its payload before reuse.

## Platform requirements

- **Linux.** Root paths start at `/`. The reader walks directories using file descriptors and requires an accessible procfs `/proc/self/fd` to reopen a checked file. The final file must be regular and single-linked. A private index directory must be owned by the effective user and have no group or other permission bits.
- **Windows.** Use an absolute drive-letter root on a fixed, removable, or RAM drive. UNC paths, network drives and reparse points are rejected. The reader opens children relative to the pinned directory handle and requires a single-linked disk file. Provision index and checkpoint directories with access controls appropriate to the host.

Opening an existing checkpoint ledger on Linux also requires kernel procfs at `/proc/self/fd`. A checkpoint initialization or write that cannot perform its required flush returns failure. Physical power-loss behavior depends on the filesystem and storage device and has not been tested.
