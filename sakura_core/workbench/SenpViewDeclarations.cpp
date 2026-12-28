/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "workbench/SenpViewDeclarations.h"
#include "workbench/commands/CommandArgumentsJson.h"
#include <iterator>
#include <algorithm>
#include <utility>

namespace workbench {
namespace {
using Status = SenpViewDeclarationStatus;
using CatalogStatus = layout::EWorkbenchContributionChangeStatus;
class DeclarationCall final {
public:
	explicit DeclarationCall(bool& entered) noexcept : m_entered(entered) { m_entered = true; }
	~DeclarationCall() { m_entered = false; }
private:
	bool& m_entered;
};
}

class CSenpViewDeclarations::Entry final {
public:
	Entry(CSenpViewDeclarations& declarations, layout::WorkbenchContributionOwner owner,
		std::vector<layout::WorkbenchViewContainerDescriptor> containers,
		std::vector<layout::WorkbenchViewDescriptor> views, SenpViewTitleActions titleActions) noexcept
		: m_declarations(declarations), m_owner(std::move(owner)),
		m_containers(std::move(containers)), m_views(std::move(views)), m_titleActions(std::move(titleActions)) {}
	~Entry() { Close(); }
private:
	friend class CSenpViewDeclarations;
	bool Prepare(const std::wstring& extensionId)
	{
		m_bodies = CSenpDeclaredTreeViews::Create(extensionId, m_views,
			m_declarations.m_requestActivation, m_declarations.m_githubCliDiagnostic);
		if (!m_bodies) return false;
		std::vector<viewcontainer::SenpNativeViewDefinition> native;
		native.reserve(m_views.size()); m_containerIds.reserve(m_containers.size());
		for (const auto& view : m_views) {
			const auto id = commands::json::ToWideStrict(view.id);
			if (!id) return false;
			const auto actions = m_titleActions.find(view.id);
			native.push_back({ view, [bodies = m_bodies, id = *id](viewcontainer::SenpViewBodyHost host) {
				return bodies->CreateBody(id, std::move(host));
			}, actions == m_titleActions.end() ? std::vector<viewcontainer::SenpViewTitleAction>{} : actions->second });
		}
		std::ranges::transform(m_containers, std::back_inserter(m_containerIds),
			[](const auto& container) -> const auto& { return container.id; });
		// The title bar outlives runtime generations; each click asks the bodies
		// which runtime, if any, is bound now. The weak reference keeps a button
		// that outlives its declaration from reaching a closed cohort.
		m_native = viewcontainer::CSenpViewContainers::Create({ m_declarations.m_pages.ParkingParent(),
			m_owner, m_containers, std::move(native), m_declarations.m_requestFocus,
			[bodies = std::weak_ptr(m_bodies)](std::string_view viewId, std::string_view commandId) {
				const auto current = bodies.lock();
				return current && current->ExecuteTitleCommand(viewId, commandId);
			} });
		if (!m_native) return false;
		auto catalog = m_declarations.m_catalog.PrepareOwnerReplacement(m_owner, 0, m_containers, m_views);
		if (catalog.status != CatalogStatus::Prepared || !catalog.Change()) return false;
		m_catalogChange = std::move(catalog).TakeChange();
		m_pageChange.emplace(m_declarations.m_pages.PrepareContributedPages(m_native->PageDescriptors()));
		return m_pageChange->Succeeded();
	}
	bool Commit() noexcept
	{
		if (!m_catalogChange || !m_pageChange || !m_native->IsUsable() || !m_bodies->IsUsable()
			|| !m_declarations.m_catalog.CanCommit(*m_catalogChange)
			|| !m_declarations.m_pages.CanCommit(*m_pageChange)) return false;
		if (!m_declarations.m_pages.Commit(*m_pageChange).Succeeded()) return false;
		if (m_declarations.m_catalog.Commit(std::move(m_catalogChange)) != CatalogStatus::Committed) return false;
		m_committed = true; return true;
	}
	void Close() noexcept
	{
		if (m_closed) return;
		m_closed = true;
		if (m_committed && m_declarations.m_catalog.IsOwnerCurrent(m_owner)) {
			(void)m_declarations.m_pages.RemoveContributedPages(m_containerIds);
			(void)m_declarations.m_catalog.DisposeOwner(m_owner);
		}
		if (m_native) m_native->Close();
		if (m_bodies) m_bodies->Close();
	}
	CSenpViewDeclarations& m_declarations;
	layout::WorkbenchContributionOwner m_owner;
	std::vector<layout::WorkbenchViewContainerDescriptor> m_containers;
	std::vector<layout::WorkbenchViewDescriptor> m_views;
	SenpViewTitleActions m_titleActions;
	std::vector<std::string> m_containerIds;
	std::shared_ptr<CSenpDeclaredTreeViews> m_bodies;
	std::shared_ptr<viewcontainer::CSenpViewContainers> m_native;
	std::unique_ptr<layout::PreparedWorkbenchContributions> m_catalogChange;
	std::optional<viewcontainer::CViewContainerPages::PreparedContributedPages> m_pageChange;
	bool m_committed{}, m_closed{};
};

CSenpViewDeclarations::CSenpViewDeclarations(layout::WorkbenchContributionRegistry& catalog,
	viewcontainer::CViewContainerPages& pages,
	SenpDeclaredViewActivation requestActivation, std::function<bool(std::string_view)> requestFocus,
	SenpGitHubCliDiagnosticQuery githubCliDiagnostic)
	: m_catalog(catalog), m_pages(pages),
	m_requestActivation(std::move(requestActivation)), m_requestFocus(std::move(requestFocus)),
	m_githubCliDiagnostic(std::move(githubCliDiagnostic)) {}
CSenpViewDeclarations::~CSenpViewDeclarations() { Close(); }

SenpViewDeclarationStatus CSenpViewDeclarations::Register(layout::WorkbenchContributionOwner owner,
	std::vector<layout::WorkbenchViewContainerDescriptor> containers,
	std::vector<layout::WorkbenchViewDescriptor> views, SenpViewTitleActions titleActions) noexcept
{
	if (m_closed) return Status::Stopped;
	if (m_entered) return Status::Conflict;
	DeclarationCall call(m_entered);
	try {
		const auto id = commands::json::ToWideStrict(owner.Id());
		if (!id || !layout::WorkbenchContributionRegistry::IsValidStableId(owner.Id())
			|| !owner.Generation() || containers.empty() || containers.size() > 64 || views.empty() || views.size() > 64
			|| !::IsWindow(m_pages.ParkingParent()) || !m_requestActivation || !m_requestFocus) return Status::Invalid;
		const auto found = m_entries.find(*id);
		if (found != m_entries.end()) return found->second->m_containers == containers && found->second->m_views == views
			&& found->second->m_titleActions == titleActions && m_catalog.IsOwnerCurrent(found->second->m_owner) && found->second->m_native->IsUsable()
			? Status::Unchanged : Status::Conflict;
		if (m_entries.size() >= 64) return Status::Invalid;
		// Allocate the map node before either authority commits. Insertion after
		// both commits transfers this prepared node and cannot allocate or call UI.
		decltype(m_entries) prepared;
		auto entry = std::make_unique<Entry>(*this, std::move(owner), std::move(containers), std::move(views),
			std::move(titleActions));
		if (!entry->Prepare(*id)) return Status::Failed;
		auto inserted = prepared.emplace(*id, std::move(entry));
		if (!inserted.first->second->Commit()) return Status::Conflict;
		m_entries.insert(prepared.extract(inserted.first));
		return Status::Registered;
	} catch (const std::exception&) {
		// CSenpDeclaredTreeViews::Create, CSenpViewContainers::Create,
		// PrepareOwnerReplacement and PrepareContributedPages are all noexcept;
		// only std container/allocation work in this block can throw here.
		return Status::Failed;
	}
}

std::unique_ptr<ISenpDeclaredTreePublication> CSenpViewDeclarations::Bind(
	const senp::ContributionOwnerIdentity& runtimeOwner, std::vector<SenpOwnerBoundTree> trees) noexcept
{
	if (m_closed || m_entered) return {};
	DeclarationCall call(m_entered);
	const auto found = m_entries.find(runtimeOwner.ExtensionId());
	return found != m_entries.end() && m_catalog.IsOwnerCurrent(found->second->m_owner)
		&& found->second->m_native->IsUsable()
		? found->second->m_bodies->PrepareBinding(runtimeOwner, std::move(trees)) : nullptr;
}

bool CSenpViewDeclarations::Pump(std::wstring_view extensionId, SenpExtensionActivationState state) noexcept
{
	if (m_closed || m_entered) return false;
	DeclarationCall call(m_entered);
	const auto found = m_entries.find(extensionId);
	return found != m_entries.end() && m_catalog.IsOwnerCurrent(found->second->m_owner)
		&& found->second->m_native->IsUsable() && found->second->m_bodies->Pump(state);
}

void CSenpViewDeclarations::RefreshStrings() noexcept
{
	if (m_closed || m_entered) return;
	DeclarationCall call(m_entered);
	for (const auto& [id, entry] : m_entries) if (entry->m_bodies) entry->m_bodies->RefreshStrings();
}

bool CSenpViewDeclarations::ApplyLayout(const layout::WorkbenchLayoutStateSnapshot& snapshot) noexcept
{
	if (m_closed || m_entered) return false;
	DeclarationCall call(m_entered);
	for (const auto& [id, entry] : m_entries) {
		if (!m_catalog.IsOwnerCurrent(entry->m_owner)
			|| entry->m_native->ApplyLayout(snapshot) != viewcontainer::ESenpViewProjectionStatus::Applied) return false;
	}
	return true;
}

bool CSenpViewDeclarations::FocusView(std::string_view viewId) noexcept
{
	if (m_closed || m_entered) return false;
	DeclarationCall call(m_entered);
	for (const auto& [id, entry] : m_entries) {
		if (std::ranges::any_of(entry->m_views, [&](const auto& view) { return view.id == viewId; }))
			return m_catalog.IsOwnerCurrent(entry->m_owner) && entry->m_native->FocusView(viewId);
	}
	return false;
}

bool CSenpViewDeclarations::Remove(std::wstring_view extensionId) noexcept
{
	if (m_closed || m_entered) return false;
	DeclarationCall call(m_entered);
	const auto found = m_entries.find(extensionId);
	if (found == m_entries.end()) return true;
	auto removed = m_entries.extract(found);
	removed.mapped()->Close(); return true;
}

void CSenpViewDeclarations::Close() noexcept
{
	if (m_closed) return;
	m_closed = true; m_requestActivation = {}; m_requestFocus = {};
	for (auto& [id, entry] : m_entries) entry->Close();
	m_entries.clear();
}

} // namespace workbench
