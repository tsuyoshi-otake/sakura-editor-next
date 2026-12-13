# Linux folder settings (#318 F15, #463)

`RemoteSettings` owns the read-only display and auto-stash settings of one confirmed
remote folder. The window binds it after connection and explicitly calls
`Reload` on relevant changes. There is no independent timer or implicit
workspace discovery. Call `Reset` before releasing the view, files or session.

* The exact folder URI is both workspace and folder in the configuration
  target. Only validated profile IDs and sessions with complete remote
  project identity are accepted. The target is a readiness indicator.
  Use `ReadSnapshot` on the adapter, never on the shared configuration
  service with this target. Generic URI comparisons can fold authority
  case and Windows drive-like prefixes that are distinct on Linux.
* Each binding owns a private `CConfigurationService`. A coherent snapshot
  of trusted application and selected profile values supplies its base
  layer. It imports no local workspace or language source. Folder settings
  remain private. Dropping the binding destroys the source, and an old
  epoch cannot serve values even before the host calls `Reset`.
* Load only `.vscode/settings.json` through `RemoteFiles`. Require a regular
  single-link file within the JSONC parser's 1 MiB limit. Pin the stat
  version on the read. Reload requests during stat or read supersede the
  stale result, with at most one follow-up request queued. No retry on error.
* After bounded JSONC parsing, select the eight implemented native minimap
  properties, `editor.guides.indentation` and `git.autoStash` by exact name before passing the
  resulting object to `CJsoncConfigurationSource`. The built-in descriptors
  validate all values in a single replacement with revision checks. Other
  keys, including language overrides, remain outside every source. The
  agent never receives a settings write.
* `GitAutoStash()` returns an effective boolean only for a current, ready,
  idle binding with no diagnostic. An unavailable value prevents pull and
  sync. A last-good display layer cannot authorize auto-stash. The SCM
  owner captures the value before confirmation and rechecks it afterwards.
* Confirmed absence on initial stat clears the folder layer. A disappearing
  file during read, a rejected value, malformed JSONC or a transport error
  retains the last valid layer for this binding only. Notifications report
  changed values, initial readiness and diagnostic transitions. Diagnostics
  contain no remote paths, parser payloads or untrusted agent messages.

`src/test/cpp/tests1/remote/RemoteSettingsTest.cpp` drives the real session
worker, file protocol and configuration service with a scripted transport.
The Linux agent, live SSH/WSL and editor rendering need separate verification.
