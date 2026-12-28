/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include <iterator>
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/SenpOwnerPublication.h"

#include "workbench/commands/CommandArgumentsJson.h"
#include "workbench/tree/SenpTreeView.h"

#include <algorithm>
#include <utility>

namespace workbench {
namespace {
using CatalogStatus = layout::EWorkbenchContributionChangeStatus;
using ProjectionStatus = ESenpOwnerProjectionStatus;
constexpr std::string_view kTreeProvider = "senp.tree";

std::optional<std::string> ToUtf8Strict(const std::wstring_view value)
{
	auto bytes = commands::json::ToUtf8(value);
	if (!value.empty() && bytes.empty()) return std::nullopt;
	const auto roundTrip = commands::json::ToWideStrict(bytes);
	return roundTrip && *roundTrip == value ? std::optional<std::string>(std::move(bytes)) : std::nullopt;
}

bool SameOwnerContext(const senp::ContributionOwnerIdentity& owner,
	const senp::effect::OperationContext& context) noexcept
{
	return context.ownerGeneration == owner.Generation()
		&& context.workspaceRevision == owner.WorkspaceRevision()
		&& context.accountGeneration == owner.AccountGeneration();
}
}

class CSenpOwnerPublicationHub::State final {
public:
	State(CSenpOwnerPublicationHub& hub, senp::ContributionOwnerIdentity owner,
		layout::WorkbenchContributionOwner catalogOwner,
		std::unique_ptr<ISenpOwnerProjectionTarget> target) noexcept
		: m_hub(hub), m_owner(std::move(owner)), m_catalogOwner(std::move(catalogOwner)),
		m_target(std::move(target)) {}

	~State() { Close(senp::effect::StopReason::Shutdown); }
	State(const State&) = delete;
	State& operator=(const State&) = delete;

	bool Initialize(SenpOwnerPublicationOptions options)
	{
		if (!m_target) return false;
		const bool declared = static_cast<bool>(options.DeclaredTreeFactory());
		if (!declared && (!options.HasValidParkingParent() || options.Containers().empty())) return false;
		m_projection = std::make_unique<CSenpOwnerProjection>(m_hub.m_owners, m_owner, *m_target);

		auto trees = options.TakeTrees();
		if (trees.empty() || trees.size() > 64) return false;
		std::vector<SenpOwnerBoundTree> bindings;
		if (declared) bindings.reserve(trees.size());
		std::vector<layout::WorkbenchViewDescriptor> views;
		std::vector<viewcontainer::SenpNativeViewDefinition> nativeViews;
		views.reserve(trees.size());
		nativeViews.reserve(trees.size());
		for (auto& contribution : trees) {
			const auto descriptor = contribution.Descriptor();
			if (descriptor.provider != kTreeProvider) return false;
			const auto viewId = commands::json::ToWideStrict(descriptor.id);
			const auto title = commands::json::ToWideStrict(descriptor.title);
			if (!viewId || !title) return false;
			std::vector<std::wstring> commands;
			for (const auto& command : contribution.TakeCommands()) {
				auto converted = commands::json::ToWideStrict(command);
				if (!converted) return false;
				commands.push_back(std::move(*converted));
			}
			if (!m_projection->RegisterTree(*viewId, std::move(commands), contribution.TakeItemActions())) return false;
			auto provider = m_projection->Tree(*viewId);
			if (!provider) return false;
			m_viewIds.push_back(*viewId);
			if (declared) {
				bindings.emplace_back(*viewId, std::move(provider));
				continue;
			}
			auto bodyFactory = options.TreeBodyFactory();
			nativeViews.push_back({ descriptor,
				[bodyFactory = std::move(bodyFactory), provider, title = *title](
					viewcontainer::SenpViewBodyHost host) -> std::unique_ptr<viewcontainer::ISenpViewBody> {
					if (bodyFactory) return bodyFactory(std::move(host), provider, title);
					return tree::CSenpTreeView::Create({ std::move(host), provider, title });
				}, {}, false });
			views.push_back(std::move(descriptor));
		}

		if (declared) {
			m_declaredTrees = options.DeclaredTreeFactory()(m_owner, std::move(bindings));
			return m_declaredTrees && m_declaredTrees->CanCommit();
		}

		std::ranges::transform(options.Containers(), std::back_inserter(m_containerIds),
			[](const auto& container) -> const auto& { return container.id; });

		auto containerOptions = options.BuildContainerOptions(m_catalogOwner, std::move(nativeViews),
			[](std::string_view, std::string_view) { return false; });
		m_views = viewcontainer::CSenpViewContainers::Create(std::move(containerOptions));
		if (!m_views) return false;

		auto catalog = m_hub.m_contributions.PrepareOwnerReplacement(
			m_catalogOwner, 0, options.Containers(), views);
		if (catalog.status != CatalogStatus::Prepared || !catalog.Change()) return false;
		m_catalogChange = std::move(catalog).TakeChange();
		m_pageChange.emplace(m_hub.m_pages.PrepareContributedPages(m_views->PageDescriptors()));
		return m_pageChange->Succeeded();
	}

	bool Validate(const senp::InvocationResult& result) const noexcept
	{
		if (m_closed || !SameOwnerContext(m_owner, result.context)
			|| (result.status != senp::InvocationStatus::EffectsReady && !result.effects.empty())) return false;
		return std::ranges::all_of(result.effects, [&](const auto& effect) {
			return std::visit([&](const auto& value) {
				using T = std::decay_t<decltype(value)>;
				if constexpr (std::is_same_v<T, senp::effect::InvalidateTree>) return OwnsView(value.viewId);
				else if constexpr (std::is_same_v<T, senp::effect::PublishTreePage>) return !result.activation && OwnsView(value.viewId);
				else return !result.activation;
			}, effect);
		});
	}

	bool Commit() noexcept
	{
		if (m_closed || m_committed) return false;
		if (m_declaredTrees) {
			if (!m_declaredTrees->CanCommit() || !m_declaredTrees->Commit()) return false;
			m_committed = true;
			SeedWorkspace();
			return true;
		}
		if (!m_catalogChange || !m_pageChange
			|| !m_hub.m_contributions.CanCommit(*m_catalogChange)
			|| !m_hub.m_pages.CanCommit(*m_pageChange)) return false;
		const auto pages = m_hub.m_pages.Commit(*m_pageChange);
		if (!pages.Succeeded()) return false;
		const auto catalog = m_hub.m_contributions.Commit(std::move(m_catalogChange));
		if (catalog != CatalogStatus::Committed) return false;
		m_committed = true;
		SeedWorkspace();
		return true;
	}

	//! Delivers the workspace the hub already holds to a publication that has
	//! just committed. Without it a package that activates between two workspace
	//! changes hears nothing at all, and one that reads the current branch fails
	//! closed for the rest of the session.
	void SeedWorkspace() noexcept
	{
		if (m_hub.m_workspace && m_projection) (void)m_projection->PublishWorkspace(*m_hub.m_workspace);
	}

	//! True when the snapshot reached everything that could receive it. A
	//! publication that has not committed is not yet an audience: it is seeded
	//! from the hub when it commits, so silence here is not a refusal.
	bool PublishWorkspace(const senp::effect::WorkspaceChanged& workspace) noexcept
	{
		if (!IsPublished() || !m_projection) return true;
		return m_projection->PublishWorkspace(workspace);
	}

	bool Apply(senp::InvocationResult result) noexcept
	{
		if (!m_committed || !Validate(result)) return false;
		if (!result.activation) return m_projection->Publish(std::move(result));
		// Validate accepts only owned invalidations at activation. Reserve the
		// entire batch before moving any view IDs into the committed queue.
		if (result.effects.size() > m_invalidations.max_size() - m_invalidations.size()) return false;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			m_invalidations.reserve(m_invalidations.size() + result.effects.size());
		})) return false;
		std::ranges::transform(result.effects, std::back_inserter(m_invalidations), [](auto& effect) {
			return std::move(std::get<senp::effect::InvalidateTree>(effect).viewId);
		});
		return true;
	}

	ProjectionStatus Pump(const senp::CSenpRuntimeSession::Time now) noexcept
	{
		if (!IsPublished()) return ProjectionStatus::Closed;
		if (m_pumping) return ProjectionStatus::Busy;
		m_pumping = true;
		const auto status = platform::foundation::CallbackBoundary::Invoke([&] {
			if (m_declaredTrees && !m_declaredTrees->Pump()) return ProjectionStatus::Rejected;
			// A refresh can synchronously revoke this publication. Never iterate
			// the live queue across native callbacks, or refresh a retired view.
			const auto pending = std::exchange(m_invalidations, {});
			for (const auto& id : pending) {
				if (!IsPublished()) return ProjectionStatus::Closed;
				const auto provider = m_projection->Tree(id);
				if (!provider) return ProjectionStatus::Rejected;
				provider->Refresh(now);
			}
			return IsPublished() ? m_projection->Pump(now) : ProjectionStatus::Closed;
		}, []() noexcept { return ProjectionStatus::Rejected; });
		m_pumping = false;
		return IsPublished() ? status : ProjectionStatus::Closed;
	}

	void Close(const senp::effect::StopReason) noexcept
	{
		if (m_closed) return;
		m_closed = true;
		m_invalidations.clear();
		if (!m_declaredTrees && m_committed && m_hub.m_contributions.IsOwnerCurrent(m_catalogOwner)) {
			(void)m_hub.m_pages.RemoveContributedPages(m_containerIds);
		}
		if (m_declaredTrees) m_declaredTrees->Close();
		if (m_views) m_views->Close();
		if (m_projection) m_projection->Close();
		if (!m_declaredTrees && m_committed) (void)m_hub.m_contributions.DisposeOwner(m_catalogOwner);
		m_committed = false;
	}

	void Reject()
	{
		Close(senp::effect::StopReason::ProtocolError);
		if (m_hub.m_owners.IsCurrent(m_owner)) {
			(void)m_hub.m_owners.Revoke(m_owner.ExtensionId(), senp::effect::StopReason::ProtocolError);
		}
	}

private:
	[[nodiscard]] bool IsPublished() const noexcept { return m_committed && !m_closed; }

	bool OwnsView(const std::wstring_view id) const noexcept
	{
		return std::ranges::find(m_viewIds, id) != m_viewIds.end();
	}

	CSenpOwnerPublicationHub& m_hub;
	senp::ContributionOwnerIdentity m_owner;
	layout::WorkbenchContributionOwner m_catalogOwner;
	std::unique_ptr<ISenpOwnerProjectionTarget> m_target;
	std::unique_ptr<CSenpOwnerProjection> m_projection;
	std::shared_ptr<viewcontainer::CSenpViewContainers> m_views;
	std::unique_ptr<ISenpDeclaredTreePublication> m_declaredTrees;
	std::unique_ptr<layout::PreparedWorkbenchContributions> m_catalogChange;
	std::optional<viewcontainer::CViewContainerPages::PreparedContributedPages> m_pageChange;
	std::vector<std::string> m_containerIds;
	std::vector<std::wstring> m_viewIds;
	std::vector<std::wstring> m_invalidations;
	bool m_pumping{};
	bool m_committed{};
	bool m_closed{};
};

class CSenpOwnerPublicationHub::Publication final : public senp::ISenpOwnerPublication {
public:
	explicit Publication(std::shared_ptr<State> state) noexcept : m_state(std::move(state)) {}
	bool Validate(const senp::InvocationResult& result) const noexcept override { return m_state->Validate(result); }
	bool Commit() noexcept override { return m_state->Commit(); }
	bool Apply(senp::InvocationResult result) noexcept override { return m_state->Apply(std::move(result)); }
	void Revoke(const senp::effect::StopReason reason) noexcept override { m_state->Close(reason); }
private:
	std::shared_ptr<State> m_state;
};

CSenpOwnerPublicationHub::CSenpOwnerPublicationHub(senp::CSenpContributionOwners& owners,
	layout::WorkbenchContributionRegistry& contributions,
	viewcontainer::CViewContainerPages& pages) noexcept
	: m_owners(owners), m_contributions(contributions), m_pages(pages) {}

CSenpOwnerPublicationHub::~CSenpOwnerPublicationHub() { Close(); }

std::unique_ptr<senp::ISenpOwnerPublication> CSenpOwnerPublicationHub::Prepare(
	const senp::ContributionOwnerIdentity& candidate,
	const senp::ContributionOwnerIdentity* previous,
	SenpOwnerPublicationOptions options) noexcept
{
	if (m_closed || (previous && !options.DeclaredTreeFactory()) || candidate.Generation() <= 0) return {};
	// The provisional state owns every native rollback, including failures
	// inside a declared tree factory or a reentrant hub shutdown.
	return platform::foundation::CallbackBoundary::Invoke([&]() -> std::unique_ptr<senp::ISenpOwnerPublication> {
		const auto ownerId = ToUtf8Strict(candidate.ExtensionId());
		if (!ownerId) return {};
		auto state = std::make_shared<State>(*this, candidate,
			layout::WorkbenchContributionOwner{ *ownerId, static_cast<std::uint64_t>(candidate.Generation()) },
			options.TakeTarget());
		if (!state->Initialize(std::move(options)) || m_closed) return {};
		auto publication = std::make_unique<Publication>(state);
		m_publications.push_back(state);
		return publication;
	}, []() noexcept { return std::unique_ptr<senp::ISenpOwnerPublication>{}; });
}

bool CSenpOwnerPublicationHub::PublishWorkspace(const senp::effect::WorkspaceChanged& workspace) noexcept
{
	if (m_closed || !senp::effect::ValidateWorkspace(workspace)) return false;
	try {
		m_workspace = workspace;
	} catch (const std::exception&) {
		// Only the std::optional/struct copy above can throw here.
		return false;
	}
	bool accepted = true;
	for (auto it = m_publications.begin(); it != m_publications.end();) {
		auto state = it->lock();
		if (!state) { it = m_publications.erase(it); continue; }
		if (!state->PublishWorkspace(workspace)) accepted = false;
		++it;
	}
	return accepted;
}

bool CSenpOwnerPublicationHub::Pump(const senp::CSenpRuntimeSession::Time now) noexcept
{
	if (m_closed) return false;
	std::erase_if(m_publications, [](const auto& weak) { return weak.expired(); });
	const auto count = m_publications.size();
	bool accepted = true;
	// Pump can prepare another cohort or close the hub. Keep only a strong
	// state reference across it, never an iterator into the live vector.
	for (std::size_t i = 0; i < count && i < m_publications.size(); ++i) {
		auto state = m_publications[i].lock();
		if (!state) continue;
		if (state->Pump(now) == ProjectionStatus::Rejected) {
			state->Reject();
			accepted = false;
		}
		if (m_closed) return false;
	}
	return accepted;
}

void CSenpOwnerPublicationHub::Close() noexcept
{
	if (m_closed) return;
	m_closed = true;
	for (auto& weak : m_publications) if (auto state = weak.lock())
		state->Close(senp::effect::StopReason::Shutdown);
	m_publications.clear();
}

} // namespace workbench
