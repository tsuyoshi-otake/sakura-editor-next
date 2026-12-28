/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "theme/CThemeService.h"
#include "cxx/WindowMessage.hpp"
#include "workbench/IWorkbenchTool.h"
#include "workbench/scm/GitDiffModel.h"
#include "workbench/scm/GitHistoryModel.h"
#include "workbench/scm/GitInitCloneCommands.h"
#include "workbench/scm/ScmViewStackLayout.h"
#include "workbench/scm/GitScmModel.h"
#include "workbench/scm/SourceControlService.h"
#include "workbench/scm/ScmNativeSurfaceAdapter.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remote {
class RemoteDevelopment;
struct RemoteGitDiff;
struct RemoteSessionSnapshot;
}

namespace workbench::scm {

class GitOutputSink;

//! Native UI services for a verified Linux repository. These callbacks run
//! on the owning UI thread. None of them may resolve paths on Windows.
struct RemoteGitViewActions final {
	std::function<std::optional<std::wstring>(std::wstring_view title, std::wstring_view placeholder)> prompt;
	std::function<void(std::wstring_view title, std::wstring_view body)> showText;
	std::function<bool()> allowMutation;
	std::function<void()> changed;
	std::function<void()> contextChanged;
	//! Current Linux profile/folder value. No value while changing connection or reloading.
	std::function<std::optional<bool>()> autoStash;
	//! Default presenter is a warning with No as its default button.
	std::function<bool(std::wstring_view title, std::wstring_view prompt)> confirm;
};

//! The terminal destination for a wheel that reaches the SCM frame itself.
//! `Consume` is also the explicit result for an unavailable or collapsed view.
enum class EScmWheelRoute : unsigned char {
	Consume,
	Changes,
	Graph,
};

[[nodiscard]] constexpr bool ScmWheelYInBounds(const ScmVerticalBounds& bounds, int y) noexcept
{
	return bounds.top <= y && y < bounds.bottom;
}

//! Resolves the SCM frame's semantic wheel owner without touching native window state.
//! The native window uses the same result to route headers to their sibling list
//! and to terminate every non-scrollable state explicitly.
[[nodiscard]] constexpr EScmWheelRoute ResolveScmWheelRoute(
	const ScmViewStackLayout& layout, bool graphFrameVisible,
	bool changesListVisible, bool graphListVisible, int y) noexcept
{
	if (graphFrameVisible && (ScmWheelYInBounds(layout.graphHeader, y)
		|| ScmWheelYInBounds(layout.graphBody, y))) {
		return graphListVisible ? EScmWheelRoute::Graph : EScmWheelRoute::Consume;
	}
	if (ScmWheelYInBounds(layout.changesHeader, y)
		|| ScmWheelYInBounds(layout.changesBody, y)) {
		return changesListVisible ? EScmWheelRoute::Changes : EScmWheelRoute::Consume;
	}
	return EScmWheelRoute::Consume;
}

class CScmWorkbenchTool final : public IWorkbenchTool {
public:
	using FileActivationCallback = std::function<void(std::wstring_view)>;
	/*!
		@brief 公開済みプロバイダーの statusBarCommands を通知する

		実 VS Code の SCMStatusBarController は `SourceControl.statusBarCommands`
		をそのままステータスバーへ出す。ここで `GitScmState` を渡してしまうと、
		ステータスバーだけが解析結果を直接読む 2 本目の描画経路になり、ビューと
		食い違い得る。空のリストは「表示すべき SCM 項目が無い」を意味する。
	*/
	using StatusBarCommandsCallback = std::function<void(const std::vector<ScmCommand>&)>;
	/*!
		@brief Runs a published `ScmCommand`: the command id and its JSON arguments.

		Returns whether the host **recognized** the command, not whether running
		it succeeded. A recognized command is terminal, exactly as the native
		command route requires; an unrecognized one lets the caller fall back,
		which is what keeps `git.openFile` opening the file while no diff editor
		exists to register it against.
	*/
	using CommandCallback = std::function<bool(std::string_view, std::string_view)>;
	/*!
		@brief Publishes the Git decorations for every resource this view rendered.

		Upstream's Git extension registers a `FileDecorationProvider` beside its
		source-control provider, and the File Explorer reads the decorations service
		rather than the SCM service. This callback is that separation: the payload is
		the provider-neutral decoration model, so nothing downstream learns that Git
		produced it. An empty table means "no decorated resource", which is what a
		clean tree and a non-repository root both publish.
	*/
	using FileDecorationsCallback = std::function<void(std::vector<decorations::FileDecorationEntry>)>;
	using TextResolver = ScmTextResolver;
	//! Resolves presentation strings serialized into the published Git provider.
	//! Unlike `TextResolver`, this covers publication-only labels and diff titles.
	using PublicationTextResolver = GitDiffTextResolver;
	//! The retained Changes list's native projection boundary. The sink owns
	//! asynchronous registration/update/close/submit and must never make this
	//! UI thread wait for a compositor or a GPU operation.
	using NativeSurfaceSink = ScmNativeSurfaceSink;

	CScmWorkbenchTool();
	~CScmWorkbenchTool() override;
	CScmWorkbenchTool(const CScmWorkbenchTool&) = delete;
	CScmWorkbenchTool& operator=(const CScmWorkbenchTool&) = delete;

	bool Create(cxx::WindowMessage::Handle parent) override;
	void Layout(const RECT& contentRect, unsigned int dpi) override;
	void Activate() override;
	void Deactivate() override;
	bool PreTranslateMessage(MSG& message) override;
	void Close() override;

	void SetRoot(std::wstring root);
	//! The borrowed service outlives the binding. Epoch zero keeps the local
	//! provider fenced while offline. Only nullptr explicitly restores it.
	//! The callback receives a successful nonempty patch for a read-only view.
	//! Untracked files have no index comparison and open by relative path.
	void SetRemoteSource(remote::RemoteDevelopment* source, std::uint64_t epoch,
		std::function<void(remote::RemoteGitDiff)> openPatch,
		std::function<void(std::wstring)> openUntracked = {},
		const remote::RemoteSessionSnapshot* connected = nullptr, RemoteGitViewActions actions = {});
	//! True means consumed, including explicit unsupported/denied outcomes.
	//! No remote command may be retried through a Windows repository.
	[[nodiscard]] bool RunRemoteGitCommand(std::string_view command);
	[[nodiscard]] bool RemoteGitBusy() const noexcept;
	[[nodiscard]] bool HasRemoteRepository() const noexcept;
	//! Projects the runtime's explicit workspace kind into the Source Control
	//! view. The distinction is observable in upstream's four Git welcome
	//! variants, so a boolean "has folder" is insufficient here.
	void SetWelcomeWorkspaceState(EGitScmWelcomeWorkspaceState workspaceState);
	void SetPalette(const theme::ThemePalette& palette);
	//! Effective `scm.inputMinLineCount` / `scm.inputMaxLineCount`. The commit box
	//! opens at the minimum and auto-grows to the maximum, exactly as upstream's
	//! `InputRenderer` sizes it; the composition root resolves both through the
	//! configuration service rather than the view reading settings itself.
	void SetInputLineCountRange(int minLineCount, int maxLineCount);
	void SetFileActivationCallback(FileActivationCallback callback);
	void SetStatusBarCommandsCallback(StatusBarCommandsCallback callback);
	void SetCommandCallback(CommandCallback callback);
	void SetFileDecorationsCallback(FileDecorationsCallback callback);
	//! Re-publishes the last decorations without re-running git, for a consumer whose
	//! own settings changed rather than the repository.
	void RepublishFileDecorations();
	void SetTextResolver(TextResolver resolver);
	void SetPublicationTextResolver(PublicationTextResolver resolver);
	void SetNativeSurfaceSink(NativeSurfaceSink sink);
	[[nodiscard]] bool SetNativeSurfaceTarget(const ScmNativeSurfaceTarget& target) noexcept;
	void ClearNativeSurfaceTarget() noexcept;
	//! Re-resolves visible SCM presentation text after a runtime language change.
	void RefreshStrings();
	//! Borrow the runtime-owned SCM authority. The tool never stops or owns it.
	void SetSourceControlService(SourceControlService* service);
	//! The Output channel the Git provider mirrors its own invocations into.
	//! A null `service` inside the sink reduces the background poll to the
	//! bare `RunGit` calls it has always made; logging is strictly best-effort.
	void SetGitOutputSink(GitOutputSink sink);
	//! Re-read the immutable provider snapshot on the next UI turn.
	void SetVisible(bool visible);
	void Refresh();
	[[nodiscard]] const GitScmState& State() const noexcept;
	//! Local providers eligible for the `gitOpenRepositoryCount` command gate.
	//! A read-only remote provider cannot contribute local Git commands.
	//! The composition root projects this into the command context so
	//! `git.checkout` and friends are gated exactly as VS Code gates them.
	[[nodiscard]] std::size_t OpenRepositoryCount() const noexcept;
	//! The commit message the input box currently holds. `git.commit` reads it
	//! here rather than from `SourceControlService::Snapshot`, which deep-copies
	//! every provider and must not run on a command path.
	[[nodiscard]] std::wstring CommitMessage() const;
	//! The Graph's copy of one commit, by id. Nothing when the Graph holds no
	//! such commit, which is what makes a stale menu selection fail closed
	//! rather than copy the wrong row.
	[[nodiscard]] std::optional<GitHistoryItem> HistoryItem(std::wstring_view id) const;
	//! Replace the commit message, control and published input-box state
	//! together. Upstream clears it after a successful commit
	//! (`repository.inputBox.value = ''`), which is the only caller here.
	void SetCommitMessage(std::wstring value);
	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept;

	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);

private:
	//! Paints the commit box's placeholder, which `EM_SETCUEBANNER` cannot:
	//! that message is documented for single-line edit controls only, and
	//! upstream's box grows to `scm.inputMaxLineCount` lines.
	static LRESULT CALLBACK InputSubclassProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR data);
	static LRESULT CALLBACK ListSubclassProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR data);

	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::scm
