# Remote development (#318)

## Window and transport

- Enter through `status.host` or `workbench.action.remote.showMenu` in an empty
  editor window. Browsing permits read-only selection of one root. A late
  candidate must never replace a dirty editor, local folder or live binding.
- [RemoteSession](session/CLAUDE.md) owns epochs, bounded requests and teardown.
  Use explicit WSL distributions or trusted SSH aliases with strict host keys,
  batch authentication and no transport PTY. Run only the packaged agent
  via isolated Python stdin. No startup discovery, installation or new trust
  on error. Follow [protocol v1](agent/PROTOCOL.md).
- Bind case-sensitive Linux URIs to machine, account, transport, target,
  root path, device and inode. Never translate them to Win32 paths or
  infer trust from identity. One explicit reconnect attempt never replays
  mutations or input. Release Windows leases on loss.

## Data and permissions

- [Files](files/CLAUDE.md) owns versions and staging. The [editor](editor/CLAUDE.md)
  adopts complete reads and pins save revisions. Linux replacement is
  optimistic. Require consent for each write, retain dirty text on lost
  acknowledgement and reconcile by reading again.
- Connection grants no task, hook, extension or credential permissions.
  Keep Git passive until separately authorized. Never forward Windows credentials.
- Projects retain registration order, Recent retains usage order. Preserve
  local-only v1 and remote v2 records. Passive rendering cannot connect,
  invoke Git or prune offline entries.

## Verification

Run the [bounded runner](../../tools/verify-remote-development.md) on disposable
WSL and SSH targets separately. On Linux run `python3 -I -B -m unittest discover -s src/test/python/remote`.
Report gaps against the [scenario checks](../../docs/subsystems/remote.md#functional-matrix-and-verification-464-458).
Mocks and missing fixtures cannot establish live coverage. Keep the
[user guide](../../docs/remote-development.md) explicit about experimental limits.
