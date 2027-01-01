# Security policy

Use the repository's private security reporting channel when available, or ask
a maintainer for a private contact without putting sensitive material in an
issue. Include the source revision, operating system, compiler version and the
expected capability boundary. Use synthetic filenames and data.

Review the exact locked source and native grants before adoption. Native code
executes in the host process. Keep bootstrap and administration effects in
trusted code. Pass consumers only their typed grants and matching operations.
Pinned directory objects prevent name-based redirection through symlinks and
reparse points. A component with ambient filesystem or process authority can
independently exercise those permissions outside this API.

Each exact read opens the current directory entry under the approved root and
checks the open file. A writer with access to that file may change its contents
during a read. Use an immutable version or verify a trusted digest when the
consumer requires specific bytes. Revocation prevents later operations from
acquiring the root. An operation that already acquired its handle can finish.

The prototype targets Blood 0.0.30 on Windows x64 and Linux x86-64. Review and
test both backends for changes to handle lifetimes, publication or recovery.
