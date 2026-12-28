/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/viewcontainer/ViewContainerPageRegistry.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <new>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace workbench::viewcontainer {

std::unique_ptr<IViewContainerPage> ViewContainerPageDescriptor::Create() const noexcept
{
	if (!m_factory) return {};
	return platform::foundation::CallbackBoundary::Invoke(m_factory,
		[]() noexcept { return std::unique_ptr<IViewContainerPage>{}; });
}

HostViewPageProjectionResult::HostViewPageProjectionResult(
	const EHostViewPageProjectionStatus statusValue,
	std::vector<ViewContainerPageDescriptor> descriptorValues) noexcept
	: m_descriptors(std::move(descriptorValues))
	, status(statusValue)
	, descriptors(m_descriptors)
{
}

HostViewPageProjectionResult::HostViewPageProjectionResult(
	const HostViewPageProjectionResult& other)
	: HostViewPageProjectionResult(other.status, other.m_descriptors)
{
}

HostViewPageProjectionResult::HostViewPageProjectionResult(
	HostViewPageProjectionResult&& other) noexcept
	: HostViewPageProjectionResult(other.status, std::move(other.m_descriptors))
{
}

HostViewPageProjectionResult ProjectHostViewPages(
	const layout::WorkbenchContributionSnapshot& snapshot,
	const std::span<const HostViewProviderDescriptor> providers) noexcept
{
	if (!layout::WorkbenchContributionRegistry::IsValidContributionSnapshot(snapshot)) {
		return { EHostViewPageProjectionStatus::InvalidContribution, {} };
	}
	// A product provider can throw while constructing or copying a page factory.
	// Publish no partial descriptor list, including for non-standard exceptions.
	return platform::foundation::CallbackBoundary::Invoke([&]() -> HostViewPageProjectionResult {
		std::unordered_map<std::string_view, const HostViewProviderDescriptor*> byId;
		byId.reserve(providers.size());
		const bool validProviders = std::ranges::all_of(providers, [&](const auto& provider) {
			return layout::WorkbenchContributionRegistry::IsValidStableId(provider.id)
				&& static_cast<bool>(provider.factory) != static_cast<bool>(provider.factoryForContainer)
				&& byId.emplace(provider.id, &provider).second;
		});
		if (!validProviders) return { EHostViewPageProjectionStatus::InvalidProvider, {} };

		std::vector<ViewContainerPageDescriptor> descriptors;
		std::unordered_map<std::string_view, std::string_view> projectedContainers;
		for (const auto& registeredView : snapshot.Views()) {
			const auto& view = registeredView.Descriptor();
			if (view.provider.empty()) continue;
			const auto found = byId.find(view.provider);
			if (found == byId.end()) {
				return { EHostViewPageProjectionStatus::UnknownProvider, {} };
			}
			const auto* const provider = found->second;
			const auto container = std::ranges::find(snapshot.ViewContainers(),
				view.containerId, [](const auto& entry) -> const std::string& {
					return entry.Descriptor().id;
				});
			if (container == snapshot.ViewContainers().end()) {
				return { EHostViewPageProjectionStatus::InvalidContribution, {} };
			}
			const auto [projected, inserted] = projectedContainers.emplace(container->Descriptor().id, provider->id);
			if (!inserted) {
				if (projected->second != provider->id || !provider->factoryForContainer)
					return { EHostViewPageProjectionStatus::DuplicateContainerId, {} };
				continue;
			}
			auto factory = provider->factoryForContainer
				? provider->factoryForContainer(container->Descriptor().id) : provider->factory;
			if (!factory) return { EHostViewPageProjectionStatus::InvalidProvider, {} };
			descriptors.emplace_back(container->Descriptor().id,
				container->Descriptor().supportedLocations, std::move(factory));
		}
		const auto status = descriptors.empty() ? EHostViewPageProjectionStatus::NotApplicable
			: EHostViewPageProjectionStatus::Projected;
		return { status, std::move(descriptors) };
	}, []() noexcept -> HostViewPageProjectionResult {
		return { EHostViewPageProjectionStatus::Failed, {} };
	});
}

ViewContainerPageRegistry::PreparedBatch::PreparedBatch(
	ViewContainerPageRegistry* const registry, const std::uint64_t baseRevision,
	const EViewContainerPageRegistrationStatus status, const std::size_t preparedCount,
	DescriptorMap descriptors) noexcept
	: m_registry(registry)
	, m_baseRevision(baseRevision)
	, m_status(status)
	, m_preparedCount(preparedCount)
	, m_descriptors(std::move(descriptors))
{
}

ViewContainerPageRegistry::PreparedBatch::PreparedBatch(PreparedBatch&& other) noexcept
	: m_registry(std::exchange(other.m_registry, nullptr))
	, m_baseRevision(other.m_baseRevision)
	, m_status(other.m_status)
	, m_preparedCount(other.m_preparedCount)
	, m_descriptors(std::move(other.m_descriptors))
	, m_consumed(other.m_consumed)
{
	other.m_consumed = true;
}

ViewContainerPageRegistry::PreparedBatch&
ViewContainerPageRegistry::PreparedBatch::operator=(PreparedBatch&& other) noexcept
{
	if (this == &other) return *this;
	m_registry = std::exchange(other.m_registry, nullptr);
	m_baseRevision = other.m_baseRevision;
	m_status = other.m_status;
	m_preparedCount = other.m_preparedCount;
	m_descriptors = std::move(other.m_descriptors);
	m_consumed = other.m_consumed;
	other.m_consumed = true;
	return *this;
}

ViewContainerPageRegistry::PreparedBatch ViewContainerPageRegistry::PrepareBatch(
	std::vector<ViewContainerPageDescriptor> descriptors) noexcept
{
	if (descriptors.empty()) {
		return { this, m_revision, EViewContainerPageRegistrationStatus::NotApplicable,
			0, {} };
	}
	try {
		std::unordered_set<std::string_view> batchIds;
		batchIds.reserve(descriptors.size());
		for (const auto& descriptor : descriptors) {
			if (!descriptor.IsValid()) {
				return { this, m_revision, EViewContainerPageRegistrationStatus::InvalidDescriptor,
					0, {} };
			}
			if (m_descriptors.contains(descriptor.ContainerId())
				|| !batchIds.emplace(descriptor.ContainerId()).second) {
				return { this, m_revision,
					EViewContainerPageRegistrationStatus::DuplicateContainerId, 0, {} };
			}
		}

		auto candidate = m_descriptors;
		const auto preparedCount = descriptors.size();
		for (auto& descriptor : descriptors) {
			auto registration = std::make_shared<const ViewContainerPageDescriptor>(std::move(descriptor));
			candidate.emplace(registration->ContainerId(), registration);
		}
		return { this, m_revision, EViewContainerPageRegistrationStatus::Registered,
			preparedCount, std::move(candidate) };
	} catch (const std::bad_alloc&) {
		return { this, m_revision, EViewContainerPageRegistrationStatus::Failed, 0, {} };
	} catch (const std::length_error&) {
		return { this, m_revision, EViewContainerPageRegistrationStatus::Failed, 0, {} };
	}
}

bool ViewContainerPageRegistry::CanCommit(const PreparedBatch& prepared) const noexcept
{
	return prepared.m_registry == this && !prepared.m_consumed
		&& prepared.m_baseRevision == m_revision && prepared.Succeeded();
}

ViewContainerPageRegistrationResult ViewContainerPageRegistry::Commit(
	PreparedBatch& prepared) noexcept
{
	if (!CanCommit(prepared)) {
		return { EViewContainerPageRegistrationStatus::Failed, 0 };
	}
	prepared.m_consumed = true;
	if (prepared.m_status == EViewContainerPageRegistrationStatus::NotApplicable) {
		return { EViewContainerPageRegistrationStatus::NotApplicable, 0 };
	}
	// The candidate owns every allocation. Publication is one non-throwing swap.
	m_descriptors.swap(prepared.m_descriptors);
	++m_revision;
	return { EViewContainerPageRegistrationStatus::Registered, prepared.m_preparedCount };
}

ViewContainerPageRegistrationResult ViewContainerPageRegistry::RegisterBatch(
	std::vector<ViewContainerPageDescriptor> descriptors) noexcept
{
	auto prepared = PrepareBatch(std::move(descriptors));
	if (!prepared.Succeeded()) return { prepared.Status(), 0 };
	return Commit(prepared);
}

bool ViewContainerPageRegistry::Remove(const std::string_view containerId) noexcept
{
	const auto found = m_descriptors.find(containerId);
	if (found == m_descriptors.end()) return false;
	// Remove authority before destroying captured factory state.
	auto removed = m_descriptors.extract(found);
	++m_revision;
	return true;
}

const ViewContainerPageDescriptor* ViewContainerPageRegistry::Find(
	const std::string_view containerId) const noexcept
{
	const auto found = m_descriptors.find(containerId);
	return found != m_descriptors.end() ? found->second.get() : nullptr;
}

ViewContainerPageRegistry::Registration ViewContainerPageRegistry::RetainFactory(
	const std::string_view containerId) const noexcept
{
	const auto found = m_descriptors.find(containerId);
	return found != m_descriptors.end() ? found->second : nullptr;
}

bool ViewContainerPageRegistry::StillRegistered(
	const Registration& factory, const std::uint64_t revision) const noexcept
{
	// Publishing another container preserves this registration. Removing and
	// re-registering the same id must never admit the old factory's product.
	return revision == m_revision || Find(factory->ContainerId()) == factory.get();
}

} // namespace workbench::viewcontainer
