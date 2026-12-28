/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/files/RemoteFiles.h"
#include <sakura/uri/UriIdentity.h>

#include <functional>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

class CEditDoc;
enum ECodeType : int;

namespace remote {

struct RemoteProjectIdentity;

//! UI-thread bridge for the single native working copy. The document, session
//! and file service outlive the bridge. Poll RemoteSession on the UI thread.
class RemoteEditor final {
public:
	using Adopt = std::function<bool()>;
	using Completion = std::function<void(RemoteFileResult)>;
	static constexpr std::size_t kMaximumBytes = 16U << 20;

	RemoteEditor(CEditDoc& document, RemoteSession& session, RemoteFiles& files);
	~RemoteEditor();
	RemoteEditor(const RemoteEditor&) = delete;
	RemoteEditor& operator=(const RemoteEditor&) = delete;

	[[nodiscard]] bool IsOpen() const noexcept;
	[[nodiscard]] bool Busy() const noexcept;
	[[nodiscard]] bool OutcomeUnknown() const noexcept;
	//! Recheck immediately before resuming a close after an acknowledged
	//! save. A newer revision, unresolved write or changed session vetoes it.
	[[nodiscard]] bool CanResumeClose(std::wstring_view uri, std::uint64_t epoch, std::uint64_t revision) const noexcept;
	[[nodiscard]] std::wstring_view Path() const noexcept;
	[[nodiscard]] std::wstring_view Uri() const noexcept;
	//! Snapshot the retained Linux document without saving, including when
	//! a readonly tab currently owns focus. Never read a detached document.
	[[nodiscard]] std::optional<std::wstring> WorkingText() const;

	//! Accepts a completed read for exactly this connection and resource.
	//! A search may pin its decoder. CODE_AUTODETECT in this argument means
	//! strict remote UTF-8 or BOM UTF-16. Ordinary opens retain profile detection.
	//! Adopt publishes the native swap to Editor Core. False rolls it back.
	[[nodiscard]] RemoteFileResult Open(std::wstring path, platform::uri::Uri uri,
		RemoteContent content, const Adopt& adopt, std::optional<ECodeType> searchEncoding = std::nullopt);

	//! Completion can run inline. A successful result describes the submitted
	//! snapshot only. The document may already contain newer, dirty edits.
	//! Ordinary optimistic writes require consent on every invocation.
	void Save(bool allowOptimistic, Completion completion);
	//! Save the current snapshot to an explicitly chosen Linux path. No
	//! expected version means exclusive create. Only a confirmed write
	//! may change the document URI. If Adopt refuses, published_not_adopted
	//! means the target exists but the source is still the current document.
	void SaveAs(std::wstring path, std::optional<RemoteVersion> expected, bool consent,
		Adopt adopt, Completion completion);
	//! Empty unless a Save As may have reached a different file.
	[[nodiscard]] std::wstring_view PendingSaveAsPath() const noexcept;
	//! Explicitly leave the uncertain destination alone and compare the
	//! original file against its old baseline. Never writes to either path.
	void KeepOriginal(bool consent, Completion completion);
	void Reload(bool discardDirty, Adopt adopt, Completion completion);
	//! Explicit reconciliation after reconnect or a lost acknowledgement.
	//! Requires the original machine/user/root and an exact byte comparison.
	//! Never submits a write or replaces local edits.
	//! An unconfirmed Save As requires an adoption callback and checks the
	//! destination, never the old path, against the submitted snapshot.
	void Rebind(Completion completion, Adopt adopt = {});

	//! Explicitly enable Windows user-scoped encrypted checkpoints in this
	//! profile. Poll on the UI thread, including while offline. Each local
	//! checkpoint failure is surfaced once. Only an explicit Save request
	//! can dispatch a write after its recovery checkpoint completes.
	[[nodiscard]] bool EnableRecovery(std::filesystem::path profileDirectory);
	std::optional<RemoteFileResult> PollRecovery();
	//! Probe after an explicit connection. An empty path means no offer.
	//! A declined offer remains encrypted on disk until explicitly discarded.
	void ProbeRecovery(Completion completion);
	[[nodiscard]] std::wstring_view RecoveryPath() const noexcept;
	void RestoreRecovery(bool consent, Adopt adopt, Completion completion);
	//! Explicit saved-project recovery with no network access. The session
	//! must remain disconnected or failed. Consent for a live offer cannot
	//! be reused here. A recovered buffer has no usable remote version until
	//! a fresh Rebind validates the original or previously submitted bytes.
	void ProbeOfflineRecovery(const RemoteProjectIdentity& saved, Completion completion);
	void RestoreOfflineRecovery(bool consent, Adopt adopt, Completion completion);
	//! Only after the user explicitly discarded this document.
	void DiscardRecovery() noexcept;

private:
	struct Impl;
	std::shared_ptr<Impl> m_impl;
};

} // namespace remote
