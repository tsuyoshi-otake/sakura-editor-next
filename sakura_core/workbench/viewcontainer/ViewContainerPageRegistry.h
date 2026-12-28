/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/layout/WorkbenchContributionRegistry.h"
#include "workbench/viewcontainer/IViewContainerPage.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::viewcontainer {

using ViewContainerPageFactory = std::function<std::unique_ptr<IViewContainerPage>()>;

class ViewContainerPageDescriptor final {
public:
	ViewContainerPageDescriptor(std::string id, layout::SupportedViewContainerLocations locations,
		ViewContainerPageFactory factory) noexcept
		: m_containerId(std::move(id)), m_supportedLocations(locations), m_factory(std::move(factory)) {}

	[[nodiscard]] const std::string& ContainerId() const noexcept { return m_containerId; }
	[[nodiscard]] bool Supports(layout::EViewContainerLocation location) const noexcept
	{
		return m_supportedLocations.Contains(location);
	}
	[[nodiscard]] bool IsValid() const noexcept
	{
		return layout::WorkbenchContributionRegistry::IsValidStableId(m_containerId)
			&& m_supportedLocations.IsValid() && m_factory;
	}
	//! A throwing provider and an unavailable provider both produce no page.
	//! The pool still checks registration identity before publishing a product.
	[[nodiscard]] std::unique_ptr<IViewContainerPage> Create() const noexcept;

private:
	std::string m_containerId;
	layout::SupportedViewContainerLocations m_supportedLocations;
	ViewContainerPageFactory m_factory;
};

//! Product-owned implementation of one declarative host View provider. The
//! provider id is package-visible; the factory remains process-local authority.
struct HostViewProviderDescriptor final {
	const std::string id;
	//! Singleton providers use factory. A provider that projects a real
	//! ViewContainer with multiple Views supplies factoryForContainer instead;
	//! it is called once for each matching container before registry publication.
	const ViewContainerPageFactory factory{};
	const std::function<ViewContainerPageFactory(std::string_view containerId)> factoryForContainer{};
};

enum class EHostViewPageProjectionStatus : std::uint8_t {
	Projected,
	NotApplicable,
	InvalidContribution,
	InvalidProvider,
	UnknownProvider,
	DuplicateContainerId,
	Failed,
};

class HostViewPageProjectionResult final {
private:
	std::vector<ViewContainerPageDescriptor> m_descriptors;

public:
	HostViewPageProjectionResult(EHostViewPageProjectionStatus status,
		std::vector<ViewContainerPageDescriptor> descriptors) noexcept;
	HostViewPageProjectionResult(const HostViewPageProjectionResult& other);
	HostViewPageProjectionResult(HostViewPageProjectionResult&& other) noexcept;
	HostViewPageProjectionResult& operator=(const HostViewPageProjectionResult&) = delete;
	HostViewPageProjectionResult& operator=(HostViewPageProjectionResult&&) = delete;

	const EHostViewPageProjectionStatus status{ EHostViewPageProjectionStatus::Failed };
	const std::vector<ViewContainerPageDescriptor>& descriptors;

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EHostViewPageProjectionStatus::Projected
			|| status == EHostViewPageProjectionStatus::NotApplicable;
	}
};

//! Resolves declarative View provider ids to native page factories without
//! granting the package HWND or process authority. One native page represents
//! one ViewContainer. Multiple Views require one matching container factory;
//! singleton factories continue to reject duplicate container projection.
[[nodiscard]] HostViewPageProjectionResult ProjectHostViewPages(
	const layout::WorkbenchContributionSnapshot& snapshot,
	std::span<const HostViewProviderDescriptor> providers) noexcept;

enum class EViewContainerPageRegistrationStatus : std::uint8_t {
	Registered,
	NotApplicable,
	InvalidDescriptor,
	DuplicateContainerId,
	Failed,
};

struct ViewContainerPageRegistrationResult final {
	const EViewContainerPageRegistrationStatus status{ EViewContainerPageRegistrationStatus::Failed };
	const std::size_t registeredCount{};

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EViewContainerPageRegistrationStatus::Registered
			|| status == EViewContainerPageRegistrationStatus::NotApplicable;
	}
};

//! Native page factories are kept beside the native page contract, not in the
//! HWND-independent WorkbenchContributionRegistry.
class ViewContainerPageRegistry final {
	// A retained descriptor can finish an in-flight factory call after removal.
	// Only the current registration can publish its product into the pool.
	using Registration = std::shared_ptr<const ViewContainerPageDescriptor>;
	using DescriptorMap = std::map<std::string, Registration, std::less<>>;

public:
	class PreparedBatch final {
	public:
		PreparedBatch(PreparedBatch&& other) noexcept;
		PreparedBatch& operator=(PreparedBatch&& other) noexcept;
		PreparedBatch(const PreparedBatch&) = delete;
		PreparedBatch& operator=(const PreparedBatch&) = delete;

		[[nodiscard]] EViewContainerPageRegistrationStatus Status() const noexcept
		{
			return m_status;
		}
		[[nodiscard]] std::size_t PreparedCount() const noexcept { return m_preparedCount; }
		[[nodiscard]] bool Succeeded() const noexcept
		{
			return m_status == EViewContainerPageRegistrationStatus::Registered
				|| m_status == EViewContainerPageRegistrationStatus::NotApplicable;
		}

	private:
		friend class ViewContainerPageRegistry;
		PreparedBatch(ViewContainerPageRegistry* registry, std::uint64_t baseRevision,
			EViewContainerPageRegistrationStatus status, std::size_t preparedCount,
			DescriptorMap descriptors) noexcept;

		ViewContainerPageRegistry* m_registry{};
		std::uint64_t m_baseRevision{};
		EViewContainerPageRegistrationStatus m_status{
			EViewContainerPageRegistrationStatus::Failed };
		std::size_t m_preparedCount{};
		DescriptorMap m_descriptors;
		bool m_consumed{};
	};

	//! Builds the complete candidate without publishing it. A prepared batch is
	//! revision-fenced and can be committed exactly once.
	[[nodiscard]] PreparedBatch PrepareBatch(
		std::vector<ViewContainerPageDescriptor> descriptors) noexcept;
	[[nodiscard]] bool CanCommit(const PreparedBatch& prepared) const noexcept;
	//! The caller retains the candidate. A failed CanCommit leaves it intact.
	//! An accepted commit marks it consumed in place, including an empty batch.
	[[nodiscard]] ViewContainerPageRegistrationResult Commit(PreparedBatch& prepared) noexcept;
	//! Validates and copies the complete candidate registry before publishing it.
	[[nodiscard]] ViewContainerPageRegistrationResult RegisterBatch(
		std::vector<ViewContainerPageDescriptor> descriptors) noexcept;
	[[nodiscard]] const ViewContainerPageDescriptor* Find(
		std::string_view containerId) const noexcept;
	//! Revokes a factory and invalidates prepared additions. Does not own pages.
	[[nodiscard]] bool Remove(std::string_view containerId) noexcept;
	[[nodiscard]] std::size_t Size() const noexcept { return m_descriptors.size(); }

private:
	friend class ViewContainerPagePool;
	[[nodiscard]] Registration RetainFactory(std::string_view containerId) const noexcept;
	[[nodiscard]] bool StillRegistered(const Registration& factory, std::uint64_t revision) const noexcept;

	DescriptorMap m_descriptors;
	std::uint64_t m_revision{};
};

} // namespace workbench::viewcontainer
