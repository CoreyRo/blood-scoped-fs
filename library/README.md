# scopedfs

Blood library 0.1.0 for Windows and Linux, built with Blood 0.0.30. The host owns the directory handle and chooses the permitted file or storage slot. Consumers receive opaque handles and the services needed for their operations.

Use this directory as the `path: "library"` subdirectory in a Git dependency pinned to a full commit ID. Every package directly depending on the fetched library, including a consumer with `caps: []`, sets `allow_ffi: true` on that dependency to link the native implementation. Keep the owner handle and `Bootstrap` service on the trusted side of the application.

The [repository README](../README.md) lists the handles and build commands. The [usage guide](../docs/usage.md) includes host and consumer examples, checkpoint recovery behavior and platform requirements.
