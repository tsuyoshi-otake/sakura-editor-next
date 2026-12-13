# PORTS state and native forwarding

`PortForwardingService` is a process-local, pure model of the VS Code PORTS
surface. It owns discovered port metadata, an explicit forwarding lifecycle,
and a copied snapshot only. It must never bind sockets, open tunnels, launch a
process, poll, retry, or infer backend success from endpoint data.

- A producer is identified by `PortOwner { id, generation }`. A newer
  generation atomically evicts the prior generation's ports; an exact owner
  disposal creates a tombstone that fences late work. Do not weaken this to an
  owner-ID-only operation. Owner identities, including tombstones, are bounded
  by `maximumOwners`; capacity failure is explicit and tombstones are never
  silently evicted in a way that could revive stale producers.
- Match VS Code's address direction: the discovered identity is the remote
  host/port, while a successful tunnel supplies a local address and optional
  local port. Preserve protocol, privacy, source description, process
  description, label, and closeability as projection metadata.
- A host/backend adapter explicitly drives `Discovered -> Forwarding ->
  Forwarded|Failed` and `Forwarding|Forwarded -> Stopping -> Stopped`. Terminal
  states remain observable in snapshots until owner disposal or service Stop.
- Every accepted mutation has an operation ID and optional expected revision.
  Remembered exact replay returns `Replayed`; altered reuse conflicts. Revision
  never wraps and exhaustion is explicit.
- Snapshot order is stable port-ID order. Notifications are queued in committed
  revision order, drained outside the lock, and listener exceptions are
  contained. A bounded notification queue may drop advisory delivery; snapshots
  remain authoritative and expose the drop count.
- An external `Stop` waits for active listener callbacks to drain. A
  callback-originated Stop returns a typed deferred result and is finalized by
  the safe outer delivery boundary. Destruction from inside a callback is
  unsupported because the callback still borrows the service. Terminal Stop
  clears ports, operation history, and listeners. There is no autonomous retry
  or background worker to join.

## Connected-workspace adapter (#458, #318 F17)

- `CPortsTool` projects a remote loopback port and a distinct local address in
  the Panel's `~remote.forwardedPortsContainer`. A blank local port means the
  same number as the remote port. Enter submits an explicit request. Delete
  stops the selected mapping. Hiding a page or moving focus preserves the lease.
- `PortForwardingController` accepts the active authority, its Ready
  `RemoteProjectIdentity` and a strictly increasing connection epoch from
  the window. Only the host may supply a
  distro or SSH target. A repeated connection is idempotent, while stale
  connects and results from retired leases cannot repopulate the table.
  Disconnect destroys the listeners and jobs before disposing the model owner.
  Poll observes state on the UI thread even while the page is hidden.
  `CPortsTool::ForwardedLocalPort` only resolves an explicit loopback mapping
  after publication and while its live lease is Ready. A failed lease is
  unavailable to consumers even before the next UI poll.
- `PortTunnel` owns one worker and one supervised WSL or OpenSSH client per
  explicitly forwarded port. It binds Windows IPv4 loopback exclusively, waits
  for the isolated Linux Python 3 helper to reach its own loopback service, then
  listens and advertises the local address. The relay uses the session's
  bootstrap, environment, `host_info` and `Workspace` implementation. It opens
  the requested root and reports the machine, account and directory evidence
  from this specific relay process. Windows compares it with the accepted
  session binding before sending even the destination port. A changed alias
  or replaced root cannot inherit authority from an earlier connection.
  The probe opens and closes a TCP
  connection without writing application data. Multiplexed streams have
  distinct, non-reused IDs. Stopping drops every accepted stream. The adapter
  has no automatic discovery, credential prompt, fallback host, or retries.
- The relay uses the transport's standard streams, independent of WSL NAT,
  mirrored networking and host localhost proxy settings. No remote file is
  installed. SSH requires a previously trusted host and non-interactive
  credentials. The client uses a dedicated job to make disconnect definitive.
  A missing interpreter, remote refusal, occupied local port or failed relay
  cannot publish a successful mapping.
- The VS Code reference is `tunnelView.ts` at `b0c938524` and its
  `remote.tunnel.forwardInline` / `remote.tunnel.closeInline` actions.
  This adapter deliberately limits both endpoints to IPv4 loopback. Public
  exposure, arbitrary remote host routing and automatic alternate local port
  selection require additional authority or an explicit user decision. A
  conflict remains visible until the user picks a different local port.
- Run `PortForwardingService.*` and `PortForwardingController.*`. Set
  `SAKURA_DEBUGPY_TEST_PYTHON` to an absolute, isolated test Python path for
  the binary relay exercise. That test uses real loopback sockets and process
  pipes without SSH credentials. A live remote session is a separate check.

### Explicit remote fixtures

The following integration tests run only when an operator supplies a test
target, its canonical Linux folder in `SAKURA_REMOTE_TEST_FOLDER`, and
`SAKURA_PORTS_TEST_HTTP_PORT`. Use a disposable Linux service bound to
its own IPv4 loopback. It must handle repeated connections, including a
readiness probe that closes immediately. Serve `GET /` with HTTP 200, a body
of `sakura-ports-ok` with an optional final newline, then close the connection.
The operator owns startup and shutdown of that service.

- For `PortForwardingController.WslWorkspaceLoopbackForwarding`, supply the
  explicitly authorized test distro in `SAKURA_REMOTE_TEST_WSL_DISTRO`.
- For `PortForwardingController.SshWorkspaceLoopbackForwarding`, set
  `SAKURA_REMOTE_TEST_SSH_HOST` to the fixture alias and
  `SAKURA_REMOTE_TEST_SSH_CONFIG` to an absolute Windows path to a trusted,
  disposable OpenSSH configuration. Set HostName, User, Port, IdentityFile,
  IdentitiesOnly yes, UserKnownHostsFile and StrictHostKeyChecking yes for
  that alias. Pin the fixture's actual host key beforehand. Only the test
  process appends `-F`, disables the SSH agent and excludes global known hosts.
  The application never reads these test variables.

Each fixture opens a real session to obtain its binding, occupies the requested
local port and checks that no address is advertised. It rejects a second
attempt with an intentionally mismatched root inode before probing the HTTP
service. With the original proof it reads the expected body through the tunnel,
disconnects, rejects reuse of the old epoch, reconnects on a second port and
explicitly stops it. A new TCP connection must fail after each teardown.
