# Debug Adapter Protocol

- `CDapProtocolCodec` accepts only canonical Content-Length framing with CRLF,
  strict UTF-8 and JSON, unique members and a valid envelope. Bound headers,
  bodies, nesting and completed messages. Keep earlier complete frames on error.
  Never resynchronize. Failure or Stop requires Reset on a new stream.
- `CDapSession` exclusively owns the injected byte transport. Serialize sends,
  allocate monotonic sequence numbers and correlate replies once. Bound pending
  and retained requests, keep cancellation and expiry tombstones, reject sequence
  exhaustion and saturate drop counts. Let the caller drive timeouts.
- On transport or codec failure, Close or Stop, finalize every request and close
  once. Dispatch server requests and events outside locks. Isolate listener faults.
  External Stop drains callbacks. Finalize callback-originated Stop on return
  from delivery. Never destroy the session from a borrowed callback.
- Exercise `DapProtocolCodec.*` and `DapSession.*` with fragmented input, a bad
  trailing frame, concurrent sends and listener teardown. Test the real adapter
  separately under the [runtime rules](../CLAUDE.md).
