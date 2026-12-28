# Self-update and relaunch

`UpdateService` owns state, scheduling and staging. Keep dependencies toward
platform and config. Window, commands and theme own presentation and dispatch.

- Preserve [VS Code identifiers and transitions](../../docs/subsystems/update.md#compatibility),
  including literal `updateState` strings and disabled progress entries. The title
  indicator currently shows only the three actionable states with `update.titleBar`.
- Each window reads one configuration snapshot and restores from the shared stage.
  Require the scheduler. `none` blocks all checks, `manual` allows explicit checks,
  `start` adds one startup check and `default` also rearms after idle or a busy tick.
  Use weak callbacks and stop the single-slot timer before the executor.
- Use only [stable releases for the recorded origin](../../docs/subsystems/update.md#release-trust).
  Refuse disabled TLS verification. Require matching architecture, size and a valid
  matching SHA-256 before publishing the manifest. The digest proves integrity only.
- [ResolveInstallTarget](../../docs/subsystems/update.md#install-target)
  prefers adjacent `unins000.exe`, then an existing registered install directory.
  A development build may therefore update the installed copy. Without a target,
  Archive opens the release page.

## Restart

1. Arm `applyOnExit` and run ordinary `workbench.action.quit` with save prompts.
   Quit may destroy the window synchronously. Only a still-connected weak state gate
   permits `AbortQuitAndInstall()`. Never access an unguarded `this` after quit.
2. The last Control process launches [detached Inno Setup](../../docs/subsystems/update.md#relaunch).
   Retain `/UPDATERELAUNCH=1`, omit `/CURRENTUSER` and `/NOICONS`, bound the mutex
   wait to 30 seconds without dialogs and keep silent and interactive relaunch exclusive.
3. Disarm and record launch failure. On success leave the manifest armed until
   initialization observes that the staged version is no longer newer.

Use `UpdateServiceTest` with `FakeScheduler` and `UpdateInstallLocationTest` offline.
Check invalid feeds, cancellation and installer arguments. [Real-world evidence](../../docs/subsystems/update.md#verification)
covers one per-user Inno installation only.
