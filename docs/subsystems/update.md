# Update compatibility and installer behavior

[Service and ownership rules](../../sakura_core/update/CLAUDE.md)

## Compatibility

VS Code's `updateState` is the raw `StateType` string, including spaces.
The initial value is `uninitialized`. The `7_update` gear group contains
`update.check`, `update.checking`, `update.downloadNow`, `update.downloading`,
`update.install`, `update.updating`, `update.cancelling` and `update.restart`.
The palette uses `update.checkForUpdate`, `update.downloadUpdate`,
`update.installUpdate`, `update.restartToUpdate` and `update.showUpdateInfo`.

`workbench.actions.updateIndicator` occupies order 0 in `MenuId.TitleBarUpdate`.
Sakura shows it for `available for download`, `downloaded` and `ready`.
The newer progress, restart and chat-suppression rules in VS Code's
`updateTitleBarEntry.ts` at `db129c638` remain unported. With no release-notes
editor, `update.showUpdateInfo` opens the release page. The registered
`update.showReleaseNotes` setting currently has no consumer.

## Release trust

A build derives GitHub's `releases/latest` endpoint from `GIT_REMOTE_ORIGIN_URL`
in generated `githash.h` because the fork has no central update service.
An absent origin disables lookup. Drafts and prereleases yield no candidate.
Reject an absent or malformed `sha256:` field, including anything other than
64 lowercase hex digits after the prefix. Length alone cannot authenticate bytes.
Trust rests on TLS to GitHub and Windows launch checks. The updater does not
verify an Authenticode publisher for the installer.

Each editor process owns its service because Control has no workbench.
A later window recovers Ready from the staged manifest and verified installer.
Two simultaneous downloads can duplicate work. Atomic publication protects
the file but supplies no cross-window download mutex.

## Install target

| Probe, in priority order | Effect of Update |
| --- | --- |
| `unins000.exe` next to the running executable | Install beside that executable, even without a registry entry. |
| Existing uninstall-key `InstallLocation` | Install and relaunch there, even from a development build. |
| No existing destination | Remain at available for download and open the release page. |

The second case differs from VS Code's Archive behavior. A matching Inno
installer can update the registered copy even when the running copy is portable.
A stale registration never authorizes creating a new destination.

## Relaunch

The final Control process starts Setup before releasing `MutexSakuraEditor`.

```text
/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /DIR="<InstallLocation>" /UPDATERELAUNCH=1 /LOG="<staging>\install.log"
```

`/SUPPRESSMSGBOXES` cannot dismiss the custom retry form. The silent branch
therefore polls the mutex and aborts on timeout. Setup lacks privilege override
support, so `/CURRENTUSER` fails. `/NOICONS` would remove existing shortcuts.
A dedicated `[Run]` entry gated by `ShouldRelaunchAfterUpdate` skips both
`postinstall` and `skipifsilent` to start the updated executable exactly once.

## Verification

- With `FakeScheduler.Fire()`, distinguish the 30-second initial delay from
  the one-hour recurring interval. Check failed checks, cancellation, busy
  ticks and missing scheduler (Disabled) without waiting on a real clock.
- Inject registry and filesystem probes into `ResolveInstallTarget`. Cover all
  three rows, including a deleted installation. Test quit cancellation against
  the surviving state gate and launch failure against the disarmed manifest.
- One per-user Inno run verified the adjacent-uninstaller path through Setup's
  log, relaunch and executable version. Registry fallback, Archive and elevated
  installations remain unverified on hardware.
