#Requires -Version 7.2
<#
.SYNOPSIS
Runs the bounded Windows regression subset of #318. See verify-remote-development.md.
.DESCRIPTION
No remote process is requested unless -DisposableFixture is supplied with
explicit test settings. The supplied local directory must be new or empty.
Exit 2 = incomplete evidence, 1 = execution failure, 0 reserved for full proof.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Wsl', 'Ssh')][string]$Transport,
    [Parameter(Mandatory)][ValidateNotNullOrEmpty()][string]$Scenario,
    [Parameter(Mandatory)][ValidateNotNullOrEmpty()][string]$FixtureRoot,
    [ValidateRange(1, 3600)][int]$TimeoutSeconds = 240,
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Debug',
    [switch]$DisposableFixture
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$started = [Environment]::TickCount64
$deadline = $started + 1000L * $TimeoutSeconds
$Transport = if ($Transport -eq 'Ssh') { 'Ssh' } else { 'Wsl' }
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$exe = Join-Path $repo "x64\$Configuration\tests1.exe"

# Every filter is an exact allowlisted name. A missing test is an execution
# failure, not an empty successful suite. Keep unsupported leaves observable.
$session = "RemoteSessionLiveTest.$Transport"
$development = "RemoteDevelopmentLiveTest.$Transport"
$edit = "RemoteEditLiveTest.$Transport"
$fileKinds = "RemoteFileKindsLiveTest.$Transport"
$openFile = "RemoteOpenFileLiveTest.$Transport"
$markdown = "RemoteMarkdownLiveTest.$Transport"
$tex = "RemoteTexLiveTest.$Transport"
$terminal = "RemoteTerminalLiveTest.$Transport"
$ports = "PortForwardingController.$($Transport)WorkspaceLoopbackForwarding"
$explorer = "RemoteExplorerLiveTest.$Transport"
$gitWrite = "RemoteGitLiveTest.$Transport"
$gitSync = "RemoteGitSyncLiveTest.$Transport"
$tasks = "RemoteTaskLiveTest.$Transport"
$transfer = "RemoteTransferLiveTest.$Transport"
$live = @($session, $development, $edit, $fileKinds, $openFile, $markdown, $tex, $terminal, $ports, $gitWrite, $gitSync, $transfer, $explorer, $tasks)
$leaves = @('terminal-launch', 'terminal-job-control', 'terminal-io', 'terminal-reconnect', 'terminal-integration')
$plan = [ordered]@{
    identity = @(
        'EditorCoreService.RemoteSaveAsDistinguishesDriveLikePosixNamesAndReplaysOnlyTheSameTarget'
        'RemoteIdentity.UriPreservesLinuxSpellingAndEscapesDecodedNamesExactlyOnce'
        'RemoteIdentity.ExplicitReconnectRequiresEveryBindingFieldButIgnoresSessionTokens'
        'RemoteEditorTest.RecoveryIsBoundToProfileAccountMachineRootAndUnchangedEditor'
        $session
    )
    files = @(
        'WorkbenchCommandRegistry.LinuxOpenFileUsesOnlyTheConnectedPickerWithOrWithoutAnEditor'
        'RemoteOpenFileDialogTest.SelectsAnExistingCaseSensitiveVersionWithoutOverwriteOrRefresh'
        'RemoteOpenFileDialogTest.MissingDeniedAndInvalidPathsCannotCreateOrEscape'
        'RemoteOpenFileDialogTest.StartsBesideCurrentFileAndResolvesRelativeDirectories'
        'RemoteOpenFileDialogTest.CancellationAndLostConnectionNeverReturnASelection'
        $openFile
        'RemoteFilesTest.PathsUsePosixComponentsAndUtf8ByteLimits'
        'RemoteFilesTest.PageKeepsCaseSymlinksAndSkippedNameCountAndConsumesCursorOnce'
        'RemoteFilesTest.ReadsBoundedChunksAndPinsVersionUntilEof'
        $fileKinds
        $session
    )
    save = @(
        'WorkbenchCommandRegistry.LinuxSaveAsRoutesOnlyTheExplicitPickerAcrossPaletteMenuAndKeybinding'
        'RemoteSaveAsDialogTest.NavigatesOnlyWithinWorkspaceAndCreatesExclusivelyAfterNotFound'
        'RemoteSaveAsDialogTest.KeepsExactSelectionAndVersionAcrossPagesAndOverwriteVeto'
        'RemoteSaveAsDialogTest.LostSessionDuringConfirmationCannotReturnATarget'
        'RemoteEditorTest.SaveAsCreatesOnlyTheDestinationAndMovesTheCleanPointWithoutReloading'
        'RemoteEditorTest.SaveAsUsesPinnedDestinationVersionAndKeepsNewerEditsAndHistoryDirty'
        'RemoteEditorTest.SaveAsSameNameCannotRefreshAwayAnExternalWrite'
        'RemoteEditorTest.SaveAsAcknowledgedButNotAdoptedLeavesTheOriginalBindingAndDirtyText'
        'RemoteEditorTest.SaveAsNeverUpgradesAnExclusiveCreateOrRetriesAnOverwriteConflict'
        'RemoteEditorTest.SaveAsLostAckSurvivesRestartAndReadsTheDestinationWithoutReplay'
        $edit
        'RemoteEditorTest.SaveBeforeCloseRequiresTheSameCleanDocumentAndConnectionAtDispatch'
        'RemoteEditorTest.SaveRequiresConsentAndOnlyCleansTheSubmittedRevision'
        'RemoteEditorTest.DisconnectInvalidatesVersionAndARejectedWriteNeverClearsEdits'
        'RemoteFilesTest.LostCommitAckFencesMutationAfterReconnectUntilFreshInspection'
        'RemoteSessionTest.LostCommitAckIsUnknownQueuedWorkIsNotReplayedAndEpochAdvances'
    )
    restore = @(
        'RemoteEditorTest.SaveAsLostAckSurvivesRestartAndReadsTheDestinationWithoutReplay'
        'RemoteEditorTest.SaveAsKeepOriginalRequiresConsentAndOriginalBytes'
        'RemoteRecoveryTest.SaveAsPreservesOldBaselineDestinationSubmittedBytesAndNewerEdits'
        'RemoteRecoveryTest.InvalidSaveAsCannotReplaceTheLastGoodCheckpoint'
        'RemoteRecoveryTest.LongProfileRoundTripsBeyondTheLegacyPathLimit'
        'RemoteEditorTest.OfflineRecoveryRequiresSeparateConsentAndRebindBeforeSaving'
        'RemoteEditorTest.OfflineLostAckEvidenceSurvivesRestartAndNeverReplays'
        'RemoteEditorTest.SavedOfflineBindingCannotGrantAccessToARecreatedDistro'
        'RemoteEditorTest.EncryptedDraftRequiresConsentAndFreshReadAndIsRetiredBySuccessfulSave'
        'RemoteEditorTest.DamageToCiphertextRetainsTheRecordAndDoesNotOfferTheFile'
        'RemoteEditorTest.OfflineUnencodableTextSurvivesAndAnOldGenerationCannotRestoreIt'
    )
    encoding = @(
        'RemoteEditorTest.BinaryInputAndImplicitDiscardOfAnEncodingChangeAreRejected'
        'RemoteEditorTest.OfflineUnencodableTextSurvivesAndAnOldGenerationCannotRestoreIt'
    )
    'explorer-watch' = @(
        'ExplorerTool.RemoteCreatesUseSelectedLinuxParentAndReconcileWithoutAWatcher'
        'ExplorerTool.RemoteCreateFailuresAndDisconnectNeverCommitToLocalStorageOrRetry'
        'ExplorerTool.RemoteRevealFollowsOnlyExactAncestorsWithoutReopeningOrTakingFocus'
        'ExplorerTool.RemoteRevealYieldsToNavigationStopsAtPageLimitAndDropsOldSessions'
        'ExplorerTool.RemoteWatchReconcilesOnlyExpandedListingsAndRetainsRowsOnFailure'
        'ExplorerTool.RemoteWatchStagesTheDisclosedPagesBeforeReplacingTheSnapshot'
        'RemoteFilesTest.OverflowReconcilesBeforeRearmingAndRepeatedOverflowSuspends'
        'RemoteFilesTest.LateWatchRegistrationDoesNotNotifyAReplacedTree'
        'RemoteFilesTest.ExplicitRefreshInspectsBothLostRenameEndpointsAndNeverReplays'
        'ExplorerToolRemoteMutation.RenameRequiresApprovalAndReconcilesTheExactCase'
        'ExplorerToolRemoteMutation.PermanentRemovalRejectsNonemptyFoldersAndNeverFallsBackFromPlainDelete'
        'ExplorerToolRemoteMutation.StaleVersionsDuringEditOrPromptNeverAuthorizeAReplacement'
        'ExplorerToolRemoteMutation.LostAcknowledgementForbidsReplayUntilExplicitRefresh'
        $explorer
    )
    'search-replace' = @(
        'RemoteWordTest.NativeWordCandidatesUseTheOriginalCaseAndDiscardPartialIdentifiers'
        'RemoteWordTest.PinnedBytesMustAlsoHaveWordBoundariesBeyondThePreview'
        'RemoteReplaceTest.PreservesUtf16ByteOrderBomAndAstralCharacters'
        'RemoteReplaceTest.InvalidUtf16NeverUploadsOrSwitchesToUtf8'
        'SearchRequestSafetyTest.RemoteReplaceRequiresFreshConsentAfterChangingWordBoundaries'
        'RemoteReplaceTest.FilePreservesBomMixedEndingsAstralColumnsAndExactMatchedCase'
        'RemoteReplaceTest.PreserveCaseMatchesPreviewForMixedAndPairedWords'
        'RemoteReplaceTest.BatchChecksAllPinsBeforeAdmissionAndKeepsOrderedReceipts'
        'RemoteReplaceTest.BatchStopsAtConflictOrUnknownAndKeepsTheConfirmedPrefix'
        'RemoteReplaceTest.CancelDuringBatchProgressNeverUploadsNoOpOrLaterFiles'
        'RemoteReplaceTest.BatchCancelDuringCommitWaitsForReceiptAndStopsBeforeNextRead'
        'SearchRequestSafetyTest.RemoteReplaceAllConfirmsOnlyRemainingMatchesAndCaseMode'
        'SearchRequestSafetyTest.RemoteReplaceAllReportsProgressAndStopsAtConfirmedPrefix'
        'SearchRequestSafetyTest.RemoteReplaceAllRejectsReorderedReceiptsAndAcceptsVerifiedNoOp'
        'RemoteReplaceTest.LostAckKeepsOriginalScopeAndReconnectInvalidatesRows'
        'RemoteReplaceTest.InvalidBytesWrongRangesAndChangedVersionNeverUpload'
        'SearchRequestSafetyTest.RemoteReplaceBlocksStaleConfirmationAndIncompleteResults'
        'SearchRequestSafetyTest.RemoteFileReplaceRetainsUnknownOutcomeUntilExplicitReadAndIgnoresOldEpoch'
        'RemoteDevelopmentTest.SearchGroupsExactCasePathsAndBindsTheSelectedFileVersion'
        'RemoteDevelopmentTest.InvalidScopeAndUnsupportedSearchNeverReachTheTransport'
        $development
        $edit
    )
    git = @(
        'RemoteDevelopmentTest.LinuxPorcelainPreservesIndexWorktreeAndStagedDiff'
        'RemoteScmTest.NativeActivationAsksLinuxForStagedAndWorkingPatchesOnly'
        'RemoteGitTest.ConsentIsBoundToCapturedUserSessionEpochAndRoot'
        'RemoteGitTest.CompareResolvesBothSidesOrUsesOnlyTheMatchingEditorBuffer'
        'RemoteGitTest.CompareRejectsForeignPartialAndLateResults'
        'RemoteScmTest.OpenChangeUsesTheTwoEndpointsOfTheSelectedGroup'
        'WorkbenchCommandRegistry.LinuxGitDiffUsesOnlyTheExplicitRemoteArgumentHandler'
        'SenpReadonlyEditorControllerTest.GitComparisonsRefreshAndCloseWithoutLosingDirtyEditor'
        'RemoteGitTest.RevisionIsBoundToLiteralLinuxPathRefAndAuthorizedSession'
        'RemoteGitTest.InvalidRevisionOrReplyNeverBecomesAnEditorInput'
        'RemoteScmTest.OpenHeadFileUsesTheSelectedGroupsLeftUriThroughOpen'
        'WorkbenchCommandRegistry.LinuxGitOpenUsesOnlyTheExplicitRemoteArgumentHandler'
        'RemoteGitTest.LostPushAckReportsOriginalScopeAndReconnectCannotReplay'
        'RemoteScmTest.NativeGitNeedsExplicitWorkspaceTrustAndRechecksAfterThePrompt'
        'RemoteScmTest.NativeGitStagesTheSelectedAreaAndCommitsOnlyTheRemoteDraft'
        'RemoteScmTest.NativeGitSelectsOnlyTheNumberedHunkAndFencesWorkingTreeMutations'
        'WorkbenchCommandRegistry.LinuxGitRequiresItsProviderAndCannotInvokeLocalExecutors'
        $development
        $gitWrite
        'RemoteSettingsTest.GitAutoStashIsBoundToReadyFolderAndCurrentProfile'
        'RemoteGitTest.PullAndSyncBindTheBranchUpstreamRebaseAndAutoStash'
        'RemoteScmTest.NativeSyncRequiresAnUnchangedSettingAndConfirmedUpload'
        'RemoteScmTest.RecoveryInstructionsWrapAboveTheDraftUntilManualRefresh'
        $gitSync
    )
    terminal = @()
    'terminal-launch' = @(
        'RemoteTerminalBackendTest.NewAgentMustProveSameProjectBeforeLaunchingShell'
        'TerminalTool.RemotePanelIsolatesLinuxSplitsRestartsAndDisconnectFromLocalShells'
        $terminal
    )
    'terminal-job-control' = @(
        'RemoteTerminalBackendTest.ExplicitCloseConfirmsRemoteAndLocalCleanupSeparately'
        $terminal
    )
    'terminal-io' = @(
        'RemoteTerminalBackendTest.BinaryInputOutputResizeAndExitCodeAreIndependentOfFrameBoundaries'
        'TerminalTool.RemoteRendererRejectsEarlyOrFailedInputAndDropsAnOldWakeAfterDisconnect'
        $terminal
    )
    'terminal-reconnect' = @(
        'RemoteTerminalBackendTest.LostInputAckNeverReplaysOrConfirmsRemoteShutdown'
        'TerminalTool.UnverifiedRemoteBindingCannotFallBackToLocalOrReplayInput'
    )
    'terminal-integration' = @(
        'TerminalTool.RemoteTaskProjectionTracksTheExactPtyWithNoInteractiveOrLocalFallback'
        $tasks
        'TerminalLink.RemoteLocalhostRequiresAnExplicitLiveForwardingLease'
        'TerminalLink.RemoteAmbiguousHostsNeverReachTheWindowsBrowser'
        'PortForwardingController.NativePanelHidesLocalAddressUntilReadyAndKeepsItDuringFocusChanges'
        $ports
    )
    'image-paste' = @(
        'TerminalClipboardPaste.RemoteDibV5PreservesStraightAlphaAndPngBytesOutliveTheSource'
        'TerminalClipboardPaste.RemoteDibHandlesRowPaddingOrientationAndDecodedLimits'
        'TerminalRemoteTransferTest.IMEAndPaneChangesDuringConsentFenceInputAndPreserveCancellation'
        'RemoteTransferTest.PublishesExactPathsAndRequiresFreshConfirmationWithoutReplay'
        $transfer
    )
    'transfers-harness' = @(
        'TerminalClipboardPaste.RemoteCaptureBoundsConcurrentSnapshotsAndRejectsInvalidDropsAtomically'
        'TerminalRemoteTransferTest.DropWaitsForExplicitOriginalPaneConsentAndNeverReplays'
        'TerminalRemoteTransferTest.CancelDuringTransferAndRejectDuplicateWhileTheWorkerIsBusy'
        'RemoteTransferTest.LostAndPartialInputAcknowledgementsAreNeverRetriedOrDeleted'
        'RemoteTransferTest.RejectsUnverifiedPathsIdsAndOffsetsWithoutPasting'
        $transfer
    )
    projects = @(
        'RemoteConnectionDialog.SelectsOnlyDirectoriesWithoutWindowsPathConversion'
        'ProjectCatalogService.RemoteBindingsMigrateLocalEntriesAndPreserveExactTargetsAndOrder'
        'ProjectCatalogService.RemoteRebindingAndDamagedEvidenceNeverReplaceAcceptedProjects'
        'ProjectsPage.PassiveRemoteRowsNeverResolveRepositoryRootsOrActivateConnections'
        'RecentlyOpenedWorkspaceService.RemoteMruPreservesBindingsCaseAndLabelsOnReopen'
        $session
    )
    'workspace-features' = @(
        'RemoteEditorTest.TeXSourceResolvesFromTheLinuxLeafAndIndexesSections'
        'MarkdownPreviewCommandState.LinuxIdentityIsExactAndReplacementOwnsTheMinimap'
        'MarkdownMath.DistinguishesInlineDisplayCodeEscapesAndOpenDelimiters'
        'MarkdownParser.RemoteDocumentResolvesPosixResourcesOnceWithoutWindowsFallback'
        'MarkdownParser.RemoteDocumentRejectsTraversalUnboundAndForeignTargets'
        'MarkdownRemoteImageFetcher.RemoteWorkspaceNeverUsesWindowsLoopbackOrImplicitRedirects'
        $markdown
        $tex
        'RemoteEditorTest.RemoteMarkdownOutlineUsesTheNearestExistingAncestorAcrossSkippedLevels'
        'RemoteEditorTest.RemoteOutlineRetiresTheOldGenerationWithoutOpeningACollapsedView'
        'RemoteEditorTest.RemoteOutlineUsesOnlyInMemoryParsersAndRejectsLocalRuleFilesAndPlugins'
        'RemoteEditorTest.RemoteOutlineDistinguishesCFromCppOnTheSameNativeDocument'
        'OutlineParserWorker.SnapshotParserReturnsLogicalPositionsWithoutLayoutFence'
        'OutlineParserWorker.EditCancelsObsoleteActiveWorkBeforeDebounceFires'
        'RemoteTaskCatalogTest.NoBrowseOrOfflineFallbackAndNoReplayAfterDisconnect'
        $tasks
        'RemoteSettingsTest.FiltersBeforeLanguageExpansionAndNeverPublishesIntoSharedTargets'
        'RemoteSettingsTest.InvalidDocumentAndChangedReadRetainLastGoodUntilRecovery'
        'RemoteSettingsTest.DisconnectAndRebindNeverCarryForwardAnOldFolderSource'
        $edit
    )
    'tasks-ports' = @(
        'WorkbenchCommandRegistry.LinuxTasksAreOptInAndNeverAcceptLocalArguments'
        'RemoteTaskCatalogTest.PromptSelectionCannotCrossReloadReplacementOrChangedCommand'
        'TaskProblemCollector.RemoteSplitPtySequencesFeedLiveOutputAndTerminalProblemsOnce'
        'BottomPanelComposite.DoubleClickOnPaintedProblemTextOpensTheExactResourceAndPosition'
        $tasks
        'PortForwardingController.DisconnectAndReplacementFenceLateReadiness'
        'PortForwardingController.NativePanelHidesLocalAddressUntilReadyAndKeepsItDuringFocusChanges'
        $ports
    )
    'reconnect-load' = @(
        'RemoteSessionTest.QueueCountIsBoundedAndDisconnectSettlesEveryAcceptedRequest'
        'RemoteSessionTest.TimeoutWithoutAnAckTerminatesSessionAndNeverRetries'
        'RemoteSessionTest.BootstrapCancellationAndIdleLossExposeCleanupState'
    )
    security = @(
        'RemoteIdentity.InvalidNamesCannotEscapeOrAliasTheWorkspace'
        'RemoteSessionTest.IsolatedBootstrapUsesOnlyAnExplicitTargetAndStrictBatchSsh'
        'RemoteSessionTest.RejectsInvalidHandshakeWithoutReplay'
        'RemoteFilesTest.WatchRejectsTraversalDuplicateOversizedAndUnexpectedHints'
    )
    packaging = @(
        'RemoteSessionTest.PackagedApplicationContainsBothTestedAgentResources'
        'RemoteSessionTest.IncompatibleAgentCannotOpenFolderOrDisruptCurrentSession'
        $session
        $terminal
    )
    'local-regression' = @(
        'ProjectCatalogService.PersistsStableEntriesSeparatelyFromRecentHistory'
        'RecentlyOpenedWorkspaceService.RemovesOnlyOnExplicitConfirmedNotFoundAndNormalizesUriIdentity'
        'RemoteSessionTest.NoImplicitLaunchInvalidTargetsOrLocalWorkspaceFallback'
    )
}
$plan.terminal = @($leaves | ForEach-Object { $plan[$_] } | Sort-Object -Unique)
# Name at least one outstanding acceptance check even when every individual
# regression passes. The complete acceptance matrix remains in issue #318.
$missing = @{
    identity = 'Simultaneous multi-host, account and profile isolation across real windows'
    files = 'Full-window file operations, destructive fallback and permission changes during commit'
    save = 'Real disconnect, disk-full and external-writer injection across commit boundaries'
    restore = 'Application crash and offline recovery against a retargeted host'
    encoding = 'Byte, metadata, undo and IME parity against the Windows baseline'
    'explorer-watch' = 'Real inotify overflow and UI resnapshot with worker cleanup'
    'search-replace' = 'Regex, legacy encodings, zero-width and multiline parity, legacy Grep, full-window dirty-buffer and cancellation coverage on both transports'
    git = 'Live Git authentication, signing, sync interruption and uncertain mutation reconciliation'
    terminal = 'All five terminal leaves and independent cleanup evidence on both systems'
    'terminal-launch' = 'Profiles, rc files, locale, environment and multi-root launch matrix'
    'terminal-job-control' = 'Interactive programs, job suspension, detached processes and remote reap'
    'terminal-io' = 'IME, keyboard layouts, mouse, hidden panes and queue saturation'
    'terminal-reconnect' = 'Live interruptions, reattach, expiry, output gaps and window races'
    'terminal-integration' = 'Shell integration, forged escape sequences, remote links and clipboard isolation'
    'image-paste' = 'Clipboard through the full window, interactive CLI receivers, restart and expiry'
    'transfers-harness' = 'Cross-harness transfer, cancellation, retention and stale-target isolation'
    projects = 'Window restart, project reopen, workspace switching and failed authentication'
    'workspace-features' = 'Remote settings, tasks, launch, language tools, extensions and GitHub scope'
    'tasks-ports' = 'Native task consent, diagnostic click navigation and a real Windows browser'
    'reconnect-load' = 'Multiple live windows under latency, suspension and agent restarts'
    security = 'Host-key change, untrusted workspace and agent injection with side-effect checks'
    packaging = 'Signed release, offline installations, ABI coverage and upgrade or rollback across actual versions'
    'local-regression' = 'Complete Windows regressions, performance, encoding, static and architecture gates'
}
if ($Scenario -eq 'All') {
    $selected = @($plan.Keys)
} elseif ($Scenario -eq 'terminal') {
    $selected = @('terminal') + $leaves
} elseif ($plan.Contains($Scenario)) {
    $selected = @($plan.Keys | Where-Object { $_ -eq $Scenario })
} else {
    throw "Unknown #318 scenario. Choose All or $($plan.Keys -join ', ')."
}
$requested = @($selected | ForEach-Object { $plan[$_] } | Sort-Object -Unique)

function Get-LocalFixturePath([string]$Path) {
    if (!$IsWindows -or $Path -notmatch '^[a-z]:[\\/]' -or $Path.Substring(2) -match '[:*?"<>|\x00-\x1f]' -or
        $Path -match '[. ]([\\/]|$)') { throw 'Use an absolute local Windows fixture path.' }
    $full = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($Path))
    $drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($full))
    if ($drive.DriveType -ne [IO.DriveType]::Fixed -or $full -eq $drive.Name) {
        throw 'A dedicated fixture directory on a fixed drive is required.'
    }
    for ($entry = [IO.DirectoryInfo]::new($full); $entry; $entry = $entry.Parent) {
        if ($entry.FullName -eq $repo -or $entry.Name -eq '.ssh' -or $entry.Name -eq '.git' -or
            (Test-Path -LiteralPath (Join-Path $entry.FullName '.git'))) {
            throw 'Fixture paths must be outside repositories and user SSH directories.'
        }
        if ((Test-Path -LiteralPath $entry.FullName) -and
            ([IO.File]::GetAttributes($entry.FullName) -band [IO.FileAttributes]::ReparsePoint)) {
            throw 'Fixture paths cannot cross a reparse point.'
        }
    }
    return $full
}

# Only the selected transport's explicit, disposable test settings enter the
# child. Never inherit GTEST_FILTER, repeat/shard flags, a user PATH or keys.
function Get-LiveBlocker([string]$Case, [hashtable]$Settings) {
    if (!$DisposableFixture) { return 'DisposableFixture opt-in missing' }
    $targetKey = if ($Transport -eq 'Wsl') { 'SAKURA_REMOTE_TEST_WSL_DISTRO' } else { 'SAKURA_REMOTE_TEST_SSH_HOST' }
    $target = [Environment]::GetEnvironmentVariable($targetKey)
    if ($target -cnotmatch '\A[a-zA-Z0-9_][a-zA-Z0-9_.-]{0,254}\z') { return "Missing or invalid $targetKey" }
    $folder = if ($Case -in @($edit, $fileKinds, $openFile, $explorer, $markdown, $tex)) { $env:SAKURA_REMOTE_TEST_EDIT_FOLDER } else { $env:SAKURA_REMOTE_TEST_FOLDER }
    if ($Case -eq $tasks) {
        $folder = $env:SAKURA_REMOTE_TEST_TASK_FOLDER
        if ($folder -cnotmatch '/senext-tasks-fixture\z') {
            return 'Separate SAKURA_REMOTE_TEST_TASK_FOLDER ending in /senext-tasks-fixture required'
        }
    }
    if ($Case -eq $gitWrite) {
        $folder = $env:SAKURA_REMOTE_TEST_GIT_FOLDER
        if ($folder -cnotmatch '/senext-git-fixture\z') {
            return 'Separate SAKURA_REMOTE_TEST_GIT_FOLDER ending in /senext-git-fixture required'
        }
    }
    if ($Case -eq $gitSync) {
        $folder = $env:SAKURA_REMOTE_TEST_SYNC_FOLDER
        if ($env:SAKURA_REMOTE_TEST_SYNC -cne '1' -or $folder -cnotmatch '/senext-sync-fixture\z') {
            return 'Explicit SAKURA_REMOTE_TEST_SYNC=1 and a separate disposable SAKURA_REMOTE_TEST_SYNC_FOLDER are required'
        }
    }
    if ($Case -eq $transfer -and $env:SAKURA_REMOTE_TEST_TRANSFER -cne '1') {
        return 'Missing SAKURA_REMOTE_TEST_TRANSFER=1 opt-in for the Linux transfer fixture'
    }
    if ($Case -in @($edit, $fileKinds, $openFile, $explorer, $markdown, $tex) -and $folder -cnotmatch '/senext-edit-fixture\z') {
        return 'A separate SAKURA_REMOTE_TEST_EDIT_FOLDER ending in /senext-edit-fixture is required'
    }
    if ($folder -notmatch '^/[^/]+/[^/]' -or $folder -match '(?:^|/)\.{1,2}(?:/|$)|//|/$|[\\\x00-\x1f]' -or
        $folder -match '^/(?:home/[^/]+$|(?:proc|sys|dev|etc|mnt/[a-z])(?:/|$))') {
        return 'Missing or unsafe disposable SAKURA_REMOTE_TEST_FOLDER'
    }
    if ($Transport -eq 'Ssh') {
        try {
            $config = Get-LocalFixturePath $env:SAKURA_REMOTE_TEST_SSH_CONFIG
            if (![IO.File]::Exists($config)) { throw 'missing' }
        } catch { return 'Missing or unsafe disposable SAKURA_REMOTE_TEST_SSH_CONFIG' }
        $Settings.SAKURA_REMOTE_TEST_SSH_CONFIG = $config
    }
    $Settings[$targetKey] = $target
    if ($Case -in @($edit, $fileKinds, $openFile, $explorer, $markdown, $tex)) { $Settings.SAKURA_REMOTE_TEST_EDIT_FOLDER = $folder }
    elseif ($Case -eq $tasks) { $Settings.SAKURA_REMOTE_TEST_TASK_FOLDER = $folder }
    elseif ($Case -eq $gitSync) {
        $Settings.SAKURA_REMOTE_TEST_SYNC = '1'
        $Settings.SAKURA_REMOTE_TEST_SYNC_FOLDER = $folder
    }
    elseif ($Case -eq $gitWrite) { $Settings.SAKURA_REMOTE_TEST_GIT_FOLDER = $folder }
    else { $Settings.SAKURA_REMOTE_TEST_FOLDER = $folder }
    if ($Case -eq $tex) { $Settings.SAKURA_REMOTE_TEX_FIXTURE = 'generated' }
    if ($Case -eq $transfer) { $Settings.SAKURA_REMOTE_TEST_TRANSFER = '1' }
    if ($Case -eq $development) {
        $file = $env:SAKURA_REMOTE_TEST_GIT_FILE
        if (!$file -or $file -match '^/|(?:^|/)\.{1,2}(?:/|$)|//|[\\\x00-\x1f]' -or !$env:SAKURA_REMOTE_TEST_QUERY) {
            return 'Missing or unsafe SAKURA_REMOTE_TEST_GIT_FILE or SAKURA_REMOTE_TEST_QUERY'
        }
        $Settings.SAKURA_REMOTE_TEST_GIT_FILE = $file
        $Settings.SAKURA_REMOTE_TEST_QUERY = $env:SAKURA_REMOTE_TEST_QUERY
    } elseif ($Case -eq $ports) {
        if ($env:SAKURA_PORTS_TEST_HTTP_PORT -notmatch '\A[1-9][0-9]{0,4}\z' -or [int]$env:SAKURA_PORTS_TEST_HTTP_PORT -gt 65535) {
            return 'Missing or invalid SAKURA_PORTS_TEST_HTTP_PORT'
        }
        $Settings.SAKURA_PORTS_TEST_HTTP_PORT = $env:SAKURA_PORTS_TEST_HTTP_PORT
    }
    return $null
}

function Initialize-FixtureJob {
    if ('Sakura.RemoteFixtureJob' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace Sakura {
    // Put the process in our unnamed job at creation. No child can run
    // unowned between starting tests1 and assigning it to a job.
    public sealed class RemoteFixtureJob {
        [StructLayout(LayoutKind.Sequential)]
        struct Startup {
            public int size;
            public IntPtr reserved, desktop, title;
            public uint x, y, width, height, columns, rows, fill, flags;
            public ushort show, reservedCount;
            public IntPtr reservedBytes, input, output, error, attributes;
        }
        [StructLayout(LayoutKind.Sequential)]
        struct ProcessInfo { public IntPtr process, thread; public uint pid, tid; }
        [StructLayout(LayoutKind.Sequential)]
        struct Limits {
            public long processTime, jobTime;
            public uint flags;
            public UIntPtr minWorking, maxWorking;
            public uint activeLimit;
            public UIntPtr affinity;
            public uint priority, scheduling;
            public ulong reads, writes, other, bytesRead, bytesWritten, otherBytes;
            public UIntPtr processMemory, jobMemory, peakProcess, peakJob;
        }
        [StructLayout(LayoutKind.Sequential)]
        struct Accounting {
            public long user, kernel, periodUser, periodKernel;
            public uint faults, total, active, terminated;
        }

        const string K = "kernel32.dll";
        [DllImport(K, SetLastError=true)] static extern IntPtr CreateJobObject(IntPtr attr, string name);
        [DllImport(K, SetLastError=true)] static extern bool SetInformationJobObject(IntPtr job, int type, ref Limits limits, int size);
        [DllImport(K, SetLastError=true)] static extern bool QueryInformationJobObject(IntPtr job, int type, out Accounting info, int size, IntPtr count);
        [DllImport(K, SetLastError=true)] static extern bool InitializeProcThreadAttributeList(IntPtr list, int count, int flags, ref IntPtr size);
        [DllImport(K, SetLastError=true)] static extern bool UpdateProcThreadAttribute(IntPtr list, int flags, IntPtr key, IntPtr value, IntPtr size, IntPtr prev, IntPtr result);
        [DllImport(K)] static extern void DeleteProcThreadAttributeList(IntPtr list);
        [DllImport(K, SetLastError=true, CharSet=CharSet.Unicode)] static extern bool CreateProcess(string path, StringBuilder command, IntPtr processAttr, IntPtr threadAttr, bool inherit, uint flags, IntPtr environment, string cwd, ref Startup startup, out ProcessInfo process);
        [DllImport(K, SetLastError=true)] static extern uint WaitForSingleObject(IntPtr handle, uint ms);
        [DllImport(K, SetLastError=true)] static extern bool GetExitCodeProcess(IntPtr process, out uint code);
        [DllImport(K, SetLastError=true)] static extern bool TerminateProcess(IntPtr process, uint code);
        [DllImport(K, SetLastError=true)] static extern bool TerminateJobObject(IntPtr job, uint code);
        [DllImport(K)] static extern bool CloseHandle(IntPtr handle);

        public uint ParentPid, Processes, Remaining;
        public uint? ExitCode;
        public bool TimedOut, ParentExited, ForcedCleanup, CleanupConfirmed;
        public int NativeError;
        static uint Left(long deadline) { return (uint)Math.Max(0L, deadline - Environment.TickCount64); }
        static void Check(bool ok) { if (!ok) throw new Win32Exception(Marshal.GetLastWin32Error()); }

        void Reap(IntPtr job, IntPtr parent, long deadline) {
            // A failed/expired parent is stopped first to prevent respawns.
            if (WaitForSingleObject(parent, 0) != 0) {
                ForcedCleanup = true;
                TerminateProcess(parent, 1);
                WaitForSingleObject(parent, Math.Min(250u, Left(deadline)));
            }
            ParentExited = WaitForSingleObject(parent, 0) == 0;
            long grace = Math.Min(deadline, Environment.TickCount64 + 100);
            while (true) {
                Accounting info;
                Check(QueryInformationJobObject(job, 1, out info, Marshal.SizeOf<Accounting>(), IntPtr.Zero));
                Processes = info.total;
                Remaining = info.active;
                if (Remaining == 0) {
                    ParentExited = WaitForSingleObject(parent, 0) == 0;
                    CleanupConfirmed = ParentExited;
                    return;
                }
                if (Environment.TickCount64 >= grace) {
                    ForcedCleanup = true;
                    Check(TerminateJobObject(job, 1));
                    grace = long.MaxValue;
                }
                if (Left(deadline) == 0) return;
                Thread.Sleep(10);
            }
        }

        public void Run(string exe, string filter, string cwd, string[] environment, long deadline) {
            IntPtr job = IntPtr.Zero, slot = IntPtr.Zero, block = IntPtr.Zero;
            var pi = new ProcessInfo();
            var startup = new Startup { size = Marshal.SizeOf<Startup>() };
            bool initialized = false;
            try {
                job = CreateJobObject(IntPtr.Zero, null);
                Check(job != IntPtr.Zero);
                var limits = new Limits { flags = 0x2000 }; // KILL_ON_JOB_CLOSE
                Check(SetInformationJobObject(job, 9, ref limits, Marshal.SizeOf<Limits>()));
                IntPtr size = IntPtr.Zero;
                InitializeProcThreadAttributeList(IntPtr.Zero, 1, 0, ref size);
                Check(size != IntPtr.Zero);
                startup.attributes = Marshal.AllocHGlobal(size);
                Check(InitializeProcThreadAttributeList(startup.attributes, 1, 0, ref size));
                initialized = true;
                slot = Marshal.AllocHGlobal(IntPtr.Size);
                Marshal.WriteIntPtr(slot, job);
                Check(UpdateProcThreadAttribute(startup.attributes, 0, new IntPtr(0x2000D),
                    slot, new IntPtr(IntPtr.Size), IntPtr.Zero, IntPtr.Zero));
                Array.Sort(environment, StringComparer.OrdinalIgnoreCase);
                block = Marshal.StringToHGlobalUni(string.Join("\0", environment) + "\0");
                var command = new StringBuilder("\"" + exe + "\" --gtest_color=no --gtest_repeat=1 --gtest_output=xml:cases.xml --gtest_filter=" + filter);
                if (Left(deadline) < 200) { TimedOut = true; return; }
                Check(CreateProcess(exe, command, IntPtr.Zero, IntPtr.Zero, false, 0x08080400, block, cwd, ref startup, out pi));
                ParentPid = pi.pid;
                try {
                    var reserve = Math.Min(1500u, Left(deadline) / 5);
                    var status = WaitForSingleObject(pi.process, Left(deadline - reserve));
                    if (status == 258) TimedOut = true;
                    else {
                        Check(status == 0);
                        uint code;
                        Check(GetExitCodeProcess(pi.process, out code));
                        ExitCode = code;
                    }
                } finally { Reap(job, pi.process, deadline); }
            } catch (Win32Exception e) {
                NativeError = e.NativeErrorCode == 0 ? -1 : e.NativeErrorCode;
            } finally {
                if (initialized) DeleteProcThreadAttributeList(startup.attributes);
                Marshal.FreeHGlobal(startup.attributes);
                Marshal.FreeHGlobal(slot);
                Marshal.FreeHGlobal(block);
                if (pi.thread != IntPtr.Zero) CloseHandle(pi.thread);
                if (pi.process != IntPtr.Zero) CloseHandle(pi.process);
                if (job != IntPtr.Zero) CloseHandle(job);
            }
        }
    }
}
'@
}

function Read-CaseEvidence([string]$Path, [string[]]$Expected, $Cases) {
    if (![IO.File]::Exists($Path) -or ([IO.FileInfo]::new($Path)).Length -gt 8MB -or
        ([IO.File]::GetAttributes($Path) -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Expected a bounded GoogleTest report.'
    }
    $settings = [Xml.XmlReaderSettings]::new()
    $settings.DtdProcessing = [Xml.DtdProcessing]::Prohibit
    $settings.XmlResolver = $null
    $settings.MaxCharactersInDocument = 8MB
    $reader = [Xml.XmlReader]::Create($Path, $settings)
    $xml = [Xml.XmlDocument]::new()
    try { $xml.Load($reader) } finally { $reader.Dispose() }
    $nodes = $xml.SelectNodes('/testsuites/testsuite/testcase')
    if (!$nodes.Count -or $nodes.Count -ne $Expected.Count -or
        [int]$xml.DocumentElement.GetAttribute('tests') -ne $nodes.Count) {
        throw 'Missing expected GoogleTest cases.'
    }
    $remaining = [Collections.Generic.HashSet[string]]::new($Expected, [StringComparer]::Ordinal)
    foreach ($node in $nodes) {
        $id = $node.GetAttribute('classname') + '.' + $node.GetAttribute('name')
        if (!$remaining.Remove($id)) { throw 'Unexpected or duplicated case.' }
        $entry = $Cases[$id]
        $entry.seconds = [double]::Parse($node.GetAttribute('time'), [Globalization.CultureInfo]::InvariantCulture)
        if ($node.SelectSingleNode('failure|error')) {
            $entry.status = 'failed'
        } elseif ($node.SelectSingleNode('skipped') -or $node.GetAttribute('status') -ne 'run' -or
            $node.GetAttribute('result') -ne 'completed') {
            $entry.status = 'skipped'
        } else {
            $entry.status = 'passed'
        }
    }
    if ($remaining.Count) { throw 'Missing expected case.' }
    # Keep the actual GoogleTest rows, but strip assertion contents, custom
    # properties and local source paths from the retained report.
    foreach ($node in $xml.SelectNodes('//failure|//error|//skipped')) { $node.RemoveAll() }
    foreach ($node in $xml.SelectNodes('//properties')) { $null = $node.ParentNode.RemoveChild($node) }
    foreach ($node in $nodes) { $node.RemoveAttribute('file') }
    $xml.Save((Join-Path $root 'cases.xml'))
}

function Get-CoverageStatus([object[]]$Rows) {
    $status = 'not-covered'
    foreach ($row in $Rows) {
        if ($row.status -eq 'failed') { return 'failed' }
        if ($row.status -eq 'passed') { $status = 'partial' }
    }
    return $status
}

$root = Get-LocalFixturePath $FixtureRoot
if ([IO.Directory]::Exists($root)) {
    $entries = [IO.Directory]::EnumerateFileSystemEntries($root).GetEnumerator()
    try {
        if ($entries.MoveNext()) { throw 'FixtureRoot must be a new or empty directory.' }
    } finally { $entries.Dispose() }
}
$null = [IO.Directory]::CreateDirectory($root)
$lockPath = Join-Path $root '.remote-runner.lock'
$lock = [IO.File]::Open($lockPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
$scratch = Join-Path $root ('work-' + [Guid]::NewGuid().ToString('N'))
$report = [ordered]@{
    issue = 318; transport = $Transport; scenario = $Scenario; configuration = $Configuration
    fixtureOptIn = $DisposableFixture.IsPresent; timeoutSeconds = $TimeoutSeconds
    status = 'not-covered'; complete = $false; failure = $null; runner = $null
    windowsJobCleanup = 'not-started'; remoteProcessInventory = 'not-observed'
    scratchRemoved = $false; evidence = $null; cases = @(); scenarios = @()
}
$observed = [ordered]@{}
$phase = 'fixture'
try {
    $settings = @{}
    foreach ($id in $requested) {
        $kind = 'windows-contract'
        $reason = $null
        if ($live -contains $id) {
            $kind = 'live-agent'
            $reason = Get-LiveBlocker $id $settings
        } elseif ($id -match '^(ExplorerTool(RemoteMutation)?\.|ProjectsPage\.|TerminalTool\.|TerminalRemoteTransferTest\.|SearchRequestSafetyTest\.Remote|PortForwardingController\.Native|RemoteScmTest\.(Native|RecoveryInstructions))') {
            $kind = 'windows-control'
        }
        $observed[$id] = [ordered]@{ name = $id; kind = $kind; status = 'not-run'; reason = $reason; seconds = $null }
    }
    $eligible = @($requested | Where-Object { !$observed[$_].reason })
    if ($eligible.Count) {
        $phase = 'locate-tests1'
        if (![IO.File]::Exists($exe)) { throw 'Build tests1 with build-sln.bat before running this script.' }
        $phase = 'prepare-child-environment'
        $profileRoot = Join-Path $scratch 'profile'
        $temp = Join-Path $scratch 'tmp'
        $settings.USERPROFILE = $profileRoot
        $settings.HOME = $profileRoot
        $settings.HOMEDRIVE = $profileRoot.Substring(0, 2)
        $settings.HOMEPATH = $profileRoot.Substring(2)
        $settings.APPDATA = Join-Path $profileRoot 'AppData\Roaming'
        $settings.LOCALAPPDATA = Join-Path $profileRoot 'AppData\Local'
        $settings.TEMP = $settings.TMP = $temp
        foreach ($path in @($settings.APPDATA, $settings.LOCALAPPDATA, $temp)) {
            $null = [IO.Directory]::CreateDirectory($path)
        }
        foreach ($name in @('SystemDrive','SystemRoot','windir','ALLUSERSPROFILE','ProgramData','ProgramFiles',
            'ProgramFiles(x86)','CommonProgramFiles','ComSpec','OS','USERNAME','USERDOMAIN','PROCESSOR_ARCHITECTURE')) {
            $value = [Environment]::GetEnvironmentVariable($name)
            if ($value) { $settings[$name] = $value }
        }
        $settings.PATH = "$env:SystemRoot\System32;$env:SystemRoot;$env:SystemRoot\System32\OpenSSH"
        $settings.SSH_ASKPASS_REQUIRE = 'never'
        $block = [string[]]@($settings.GetEnumerator() | ForEach-Object { $_.Key + '=' + $_.Value })
        $phase = 'create-job'
        Initialize-FixtureJob
        $runner = [Sakura.RemoteFixtureJob]::new()
        $report.runner = $runner
        $phase = 'run-tests1'
        $runner.Run($exe, ($eligible -join ':'), $scratch, $block, $deadline)
        if ($runner.ParentPid) {
            $report.windowsJobCleanup = if ($runner.CleanupConfirmed) { 'confirmed' } else { 'unknown' }
        }
        if ($runner.TimedOut) {
            $report.failure = 'deadline'
        } elseif ($runner.NativeError -or !$runner.CleanupConfirmed) {
            $report.failure = 'job-or-cleanup'
        } else {
            $phase = 'verify-exact-test-set'
            Read-CaseEvidence (Join-Path $scratch 'cases.xml') $eligible $observed
            $report.evidence = 'cases.xml'
            if ($runner.ForcedCleanup) { $report.failure = 'descendants-survived' }
            elseif ($runner.ExitCode -ne 0) { $report.failure = 'tests1-exit' }
        }
    }
} catch {
    # Do not echo remote text or paths from exception messages to the report.
    $report.failure = $phase
    $report.errorLine = $_.InvocationInfo.ScriptLineNumber
} finally {
    try {
        if ([IO.Directory]::Exists($scratch)) {
            if ([IO.File]::GetAttributes($scratch) -band [IO.FileAttributes]::ReparsePoint) {
                throw 'Scratch directory was replaced.'
            }
            [IO.Directory]::Delete($scratch, $true)
        }
        $report.scratchRemoved = $true
    } catch {
        $report.failure = 'scratch-cleanup'
        $report.recoveryDirectory = [IO.Path]::GetFileName($scratch)
    }
    $lock.Dispose()
    [IO.File]::Delete($lockPath)
}

$report.cases = @($observed.Values)
foreach ($id in $selected) {
    $names = @($plan[$id])
    $rows = @($names | ForEach-Object { if ($observed.Contains($_)) { $observed[$_] } })
    $windows = @($rows | Where-Object { $_.kind -eq 'windows-control' })
    $agent = @($rows | Where-Object { $_.kind -eq 'live-agent' })
    $report.scenarios += [ordered]@{
        id = $id; status = Get-CoverageStatus $rows; tests = $names
        windowsControls = Get-CoverageStatus $windows
        remoteAgent = Get-CoverageStatus $agent
        fullWindowAndAgentScenario = 'not-covered'
        missingEvidence = $missing[$id]
    }
}
$report.elapsedMilliseconds = [Environment]::TickCount64 - $started
if (!$report.failure -and [Environment]::TickCount64 -ge $deadline) { $report.failure = 'deadline' }
$report.status = if ($report.failure -eq 'deadline') { 'timed-out' }
    elseif ($report.failure) { 'failed' }
    else { Get-CoverageStatus $report.cases }
$report.exitCode = if ($report.status -in 'failed','timed-out') { 1 } else { 2 }
$result = Join-Path $root 'result.json'
[IO.File]::WriteAllText($result, ($report | ConvertTo-Json -Depth 10), [Text.UTF8Encoding]::new($false))
Write-Output "$($report.status) $result"
exit $report.exitCode
