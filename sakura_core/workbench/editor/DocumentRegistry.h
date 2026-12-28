/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/editor/EditorCoreTypes.h"

#include <map>
#include <optional>

namespace workbench::editor {

//! Shared resolved documents, deliberately separate from visible editor inputs and active selection.
//! The owning EditorCoreService serializes all access to this pure model.
class DocumentRegistry final {
public:
	//! Only the state needed for the pending event crosses the reference boundary.
	//! Returning a receipt after acquisition must not allocate or throw.
	struct AcquireResult {
		const bool added = false;
		const bool authoritativeStateConflict = false;
		const std::uint64_t documentRevision = 0;
		const bool dirty = false;
	};

	//! Adds a resolver-owned reference. This is intentionally independent of visible editor inputs.
	[[nodiscard]] AcquireResult AcquireResolver(const ResolvedEditorDocument& document);
	//! Adds an editor-input reference. Existing canonical documents must agree with the resolver's state.
	[[nodiscard]] AcquireResult AcquireInput(const ResolvedEditorDocument& document);
	//! Adds an input reference to a resolver/opened document without receiving a second resolver state payload.
	[[nodiscard]] std::optional<AcquireResult> AcquireExistingInput(const std::wstring& documentKey);
	//! Non-allocating release of exactly one reference. False means none was held.
	[[nodiscard]] bool ReleaseResolver(const std::wstring& documentKey) noexcept;
	[[nodiscard]] bool ReleaseInput(const std::wstring& documentKey) noexcept;
	[[nodiscard]] std::optional<EditorDocumentSnapshot> Find(const std::wstring& documentKey) const;
	[[nodiscard]] bool SetState(const std::wstring& documentKey, bool dirty, std::uint64_t documentRevision);
	[[nodiscard]] std::vector<EditorDocumentSnapshot> Snapshot() const;

private:
	enum class Reference { Input, Resolver };

	class Entry final {
	public:
		explicit Entry(const ResolvedEditorDocument& source);
		[[nodiscard]] bool Matches(const ResolvedEditorDocument& source) const noexcept;
		[[nodiscard]] AcquireResult Acquire(Reference owner, bool added = false) noexcept;
		[[nodiscard]] bool Release(Reference owner) noexcept;
		[[nodiscard]] bool Unreferenced() const noexcept;
		[[nodiscard]] bool SetState(bool dirty, std::uint64_t revision) noexcept;
		[[nodiscard]] EditorDocumentSnapshot Snapshot(const std::wstring& key) const;

	private:
		const EditorDocumentIdentity m_identity;
		std::uint64_t m_revision;
		bool m_dirty;
		std::size_t m_inputs{};
		std::size_t m_resolvers{};
	};

	[[nodiscard]] AcquireResult Acquire(const ResolvedEditorDocument& document, Reference owner);
	[[nodiscard]] bool Release(const std::wstring& documentKey, Reference owner) noexcept;

	std::map<std::wstring, Entry> m_entries;
};

} // namespace workbench::editor
