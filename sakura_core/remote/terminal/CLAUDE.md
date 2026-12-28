# Linux PTY (#318)

## Connection and I/O

- Bind only to a verified, rooted `RemoteSessionSnapshot`. Each PTY has
  its own worker, WSL or non-PTY SSH transport and Windows Job. Keep PTY
  RPCs off the workspace connection. Repeat hello and openFolder to check
  machine, account and workspace. Close tabs when the parent epoch changes.
- `Start` launches a worker. Accept input only after a confirmed launch
  reaches `Running`. Start `/bin/bash -i` with the Linux environment in
  the verified workspace. Never inherit Windows profiles, paths or commands.
- [Serialize frames](../../../docs/subsystems/remote.md#linux-pty-lifetime). Preserve raw bytes, advance by acknowledged counts
  and never replay after loss. Keep I/O, arguments, environment and
  remote error text out of logs.
- Separate PTY EOF, shell exit, signal and worker failure. Bound shutdown.
  Distinguish `stopConfirmed` from `localCleanupConfirmed`. No retention,
  reattachment or guarantee of stopping detached descendants.

## Transfers and tasks

- [RemoteTransfer and PtyService](../../../docs/subsystems/remote.md#file-transfer)
  serialize one bounded batch per PTY. Reserve quota before staging,
  validate sizes and hashes and publish atomically without replacement.
  Require confirmation and recheck the original foreground Bash and files
  before writing quoted paths once without Enter. Never delete or replay
  accepted or uncertain input on cancellation or close.
- [Task PTYs](../../../docs/subsystems/remote.md#task-ptys)
  require caller authorization beyond syntax validation. Allow one launch
  attempt per dedicated connection, no transfers. Validate rooted cwd,
  filter environment and preserve argv. Shell tasks explicitly use Bash.
  Never retry as another program or run locally.

## Verification

Exercise `RemoteTerminalBackendTest.*`, Linux `test_pty_transfer.py` and
`test_pty_tasks.py`. Run `RemoteTerminalLiveTest.Wsl` and `.Ssh` on disposable
fixtures for resize, foreground interrupt and exit.
