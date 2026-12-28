/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/editor/DocumentRegistry.h"

#include <utility>

namespace workbench::editor {

DocumentRegistry::Entry::Entry(const ResolvedEditorDocument& source)
	: m_identity(source.identity), m_revision(source.documentRevision), m_dirty(source.dirty) {}

bool DocumentRegistry::Entry::Matches(const ResolvedEditorDocument& source) const noexcept
{
	return m_revision == source.documentRevision && m_dirty == source.dirty;
}

DocumentRegistry::AcquireResult DocumentRegistry::Entry::Acquire(Reference owner, bool added) noexcept
{
	auto& count = owner == Reference::Input ? m_inputs : m_resolvers;
	++count;
	return { .added = added, .documentRevision = m_revision, .dirty = m_dirty };
}

bool DocumentRegistry::Entry::Release(Reference owner) noexcept
{
	auto& count = owner == Reference::Input ? m_inputs : m_resolvers;
	if (count == 0) return false;
	--count;
	return true;
}

bool DocumentRegistry::Entry::Unreferenced() const noexcept
{
	return m_inputs == 0 && m_resolvers == 0;
}

bool DocumentRegistry::Entry::SetState(bool dirty, std::uint64_t revision) noexcept
{
	if (m_dirty == dirty && m_revision == revision) return false;
	m_dirty = dirty;
	m_revision = revision;
	return true;
}

EditorDocumentSnapshot DocumentRegistry::Entry::Snapshot(const std::wstring& key) const
{
	return { key, m_identity, m_revision, m_dirty, m_inputs, m_resolvers };
}

DocumentRegistry::AcquireResult DocumentRegistry::AcquireResolver(const ResolvedEditorDocument& document)
{
	return Acquire(document, Reference::Resolver);
}

DocumentRegistry::AcquireResult DocumentRegistry::AcquireInput(const ResolvedEditorDocument& document)
{
	return Acquire(document, Reference::Input);
}

std::optional<DocumentRegistry::AcquireResult> DocumentRegistry::AcquireExistingInput(const std::wstring& documentKey)
{
	const auto found = m_entries.find(documentKey);
	if (found == m_entries.end()) return std::nullopt;
	return found->second.Acquire(Reference::Input);
}

DocumentRegistry::AcquireResult DocumentRegistry::Acquire(const ResolvedEditorDocument& document, Reference owner)
{
	std::wstring key;
	if (!document.identity.TryComparisonKey(key)) return { .authoritativeStateConflict = true };
	// Only first insertion copies the identity. There is no allocation after
	// acquiring the reference, including while returning the public receipt.
	const auto [found, added] = m_entries.try_emplace(std::move(key), document);
	if (!found->second.Matches(document)) return { .authoritativeStateConflict = true };
	return found->second.Acquire(owner, added);
}

bool DocumentRegistry::ReleaseResolver(const std::wstring& documentKey) noexcept
{
	return Release(documentKey, Reference::Resolver);
}

bool DocumentRegistry::ReleaseInput(const std::wstring& documentKey) noexcept
{
	return Release(documentKey, Reference::Input);
}

bool DocumentRegistry::Release(const std::wstring& documentKey, Reference owner) noexcept
{
	const auto found = m_entries.find(documentKey);
	if (found == m_entries.end() || !found->second.Release(owner)) return false;
	if (found->second.Unreferenced()) m_entries.erase(found);
	return true;
}

std::optional<EditorDocumentSnapshot> DocumentRegistry::Find(const std::wstring& documentKey) const
{
	const auto found = m_entries.find(documentKey);
	if (found == m_entries.end()) return std::nullopt;
	return found->second.Snapshot(found->first);
}

bool DocumentRegistry::SetState(const std::wstring& documentKey, bool dirty, std::uint64_t documentRevision)
{
	const auto found = m_entries.find(documentKey);
	return found != m_entries.end() && found->second.SetState(dirty, documentRevision);
}

std::vector<EditorDocumentSnapshot> DocumentRegistry::Snapshot() const
{
	std::vector<EditorDocumentSnapshot> snapshot;
	snapshot.reserve(m_entries.size());
	for (const auto& [key, entry] : m_entries) {
		snapshot.push_back(entry.Snapshot(key));
	}
	return snapshot;
}

} // namespace workbench::editor
