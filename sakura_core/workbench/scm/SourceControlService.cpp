/*! @file
 * @brief Thread-safe SourceControl/SourceControlResourceGroup authority.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "workbench/scm/SourceControlService.h"
#include "platform/foundation/ListenerRegistry.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <numeric>
#include <limits>
#include <utility>

namespace workbench::scm {
namespace {

using platform::foundation::CallbackBoundary;
using ScmListenerRegistry = platform::foundation::ListenerRegistry<
	std::uint64_t, ScmServiceListener, IScmServiceSubscription>;

constexpr std::size_t kMaximumStableIdBytes = 160;
constexpr std::size_t kMaximumLabelBytes = 512;
constexpr std::size_t kMaximumInputValueBytes = 1U << 20;
constexpr std::size_t kMaximumCommandArgumentsBytes = 256U << 10;
constexpr std::size_t kMaximumTooltipBytes = 4096;
constexpr std::size_t kMaximumContextValueBytes = 512;
constexpr std::size_t kMaximumIconPathBytes = 4096;

bool IsValidUtf8(const std::string_view value, const bool permitControls) noexcept
{
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		if (first < 0x80) {
			if ((!permitControls && (first < 0x20 || first == 0x7f)) || first == 0) return false;
			++index;
			continue;
		}
		std::size_t continuationCount{};
		std::uint32_t codePoint{};
		if (first >= 0xc2 && first <= 0xdf) {
			continuationCount = 1;
			codePoint = first & 0x1f;
		} else if (first >= 0xe0 && first <= 0xef) {
			continuationCount = 2;
			codePoint = first & 0x0f;
		} else if (first >= 0xf0 && first <= 0xf4) {
			continuationCount = 3;
			codePoint = first & 0x07;
		} else {
			return false;
		}
		if (index + continuationCount >= value.size()) return false;
		for (std::size_t continuation = 1; continuation <= continuationCount; ++continuation) {
			const auto next = static_cast<unsigned char>(value[index + continuation]);
			if ((next & 0xc0) != 0x80) return false;
			codePoint = (codePoint << 6) | (next & 0x3f);
		}
		const auto minimum = continuationCount == 1 ? 0x80U : continuationCount == 2 ? 0x800U : 0x10000U;
		if (codePoint < minimum || codePoint > 0x10ffff || (codePoint >= 0xd800 && codePoint <= 0xdfff)) return false;
		if (!permitControls && (codePoint >= 0x80 && codePoint <= 0x9f)) return false;
		index += continuationCount + 1;
	}
	return true;
}

bool IsValidText(const std::string_view value, const std::size_t maximumBytes, const bool allowEmpty = true) noexcept
{
	return (allowEmpty || !value.empty()) && value.size() <= maximumBytes && IsValidUtf8(value, false);
}

bool IsValidStableIdValue(const std::string_view value) noexcept
{
	if (value.empty() || value.size() > kMaximumStableIdBytes || !IsValidUtf8(value, false)) return false;
	return std::none_of(value.begin(), value.end(), [](const unsigned char character) {
		return character <= 0x20 || character == 0x7f;
	});
}

bool IsValidInputBox(const ScmInputBoxState& input) noexcept
{
	return IsValidText(input.Value(), kMaximumInputValueBytes) &&
		IsValidText(input.Placeholder(), kMaximumLabelBytes);
}

bool IsValidCommand(const ScmCommand& command) noexcept
{
	return IsValidStableIdValue(command.Id()) &&
		IsValidText(command.Title(), kMaximumLabelBytes, false) &&
		IsValidText(command.Tooltip(), kMaximumTooltipBytes) &&
		IsValidText(command.ArgumentsJson(), kMaximumCommandArgumentsBytes, false);
}

bool IsValidResource(const ScmResourceState& resource) noexcept
{
	if (resource.Tooltip() && !IsValidText(*resource.Tooltip(), kMaximumTooltipBytes)) return false;
	if (resource.LightIconPath() && !IsValidText(*resource.LightIconPath(), kMaximumIconPathBytes)) return false;
	if (resource.DarkIconPath() && !IsValidText(*resource.DarkIconPath(), kMaximumIconPathBytes)) return false;
	if (!IsValidText(resource.ContextValue(), kMaximumContextValueBytes)) return false;
	return !resource.Command() || IsValidCommand(*resource.Command());
}

bool IsValidGroupMetadata(const ScmResourceGroupState& group) noexcept
{
	return IsValidStableIdValue(group.ProviderHandle()) && IsValidStableIdValue(group.Id()) &&
		IsValidText(group.Label(), kMaximumLabelBytes, false) &&
		IsValidText(group.ContextValue(), kMaximumContextValueBytes);
}

bool IsValidProviderMetadata(const ScmProviderState& provider) noexcept
{
	if (!provider.Owner().IsValid() || !IsValidStableIdValue(provider.Handle()) ||
		!IsValidStableIdValue(provider.Id()) || !IsValidText(provider.Label(), kMaximumLabelBytes, false) ||
		!IsValidInputBox(provider.InputBox())) {
		return false;
	}
	// `name` is optional exactly as upstream's `_name` is. When it is present it
	// is rendered as the repository row's label, so it obeys the label bounds.
	if (!IsValidText(provider.RepositoryName(), kMaximumLabelBytes)) return false;
	if (provider.CommitTemplate() && !IsValidText(*provider.CommitTemplate(), kMaximumInputValueBytes)) return false;
	if (provider.AcceptInputCommand() && !IsValidCommand(*provider.AcceptInputCommand())) return false;
	if (!std::all_of(provider.StatusBarCommands().begin(), provider.StatusBarCommands().end(), IsValidCommand)) return false;
	return true;
}

std::size_t SaturatingAdd(const std::size_t left, const std::size_t right) noexcept
{
	return right > (std::numeric_limits<std::size_t>::max)() - left
		? (std::numeric_limits<std::size_t>::max)() : left + right;
}

std::size_t PayloadBytes(const ScmCommand& command) noexcept
{
	std::size_t total = SaturatingAdd(command.Id().size(), command.Title().size());
	total = SaturatingAdd(total, command.Tooltip().size());
	return SaturatingAdd(total, command.ArgumentsJson().size());
}

std::size_t PayloadBytes(const ScmResourceState& resource)
{
	std::size_t total = resource.ResourceUri().ToString().size() * sizeof(wchar_t);
	if (resource.Command()) total = SaturatingAdd(total, PayloadBytes(*resource.Command()));
	if (resource.Tooltip()) total = SaturatingAdd(total, resource.Tooltip()->size());
	if (resource.LightIconPath()) total = SaturatingAdd(total, resource.LightIconPath()->size());
	if (resource.DarkIconPath()) total = SaturatingAdd(total, resource.DarkIconPath()->size());
	return SaturatingAdd(total, resource.ContextValue().size());
}

template<class Range>
std::size_t AddPayloads(std::size_t initial, const Range& items)
{
	return std::accumulate(items.begin(), items.end(), initial, [](std::size_t total, const auto& item) {
		return SaturatingAdd(total, PayloadBytes(item));
	});
}

std::size_t PayloadBytes(const ScmResourceGroupState& group)
{
	std::size_t total = group.ProviderHandle().size();
	total = SaturatingAdd(total, group.Id().size());
	total = SaturatingAdd(total, group.Label().size());
	total = SaturatingAdd(total, group.ContextValue().size());
	return AddPayloads(total, group.Resources());
}

std::size_t PayloadBytes(const ScmProviderState& provider)
{
	std::size_t total = provider.Handle().size();
	total = SaturatingAdd(total, provider.Id().size());
	total = SaturatingAdd(total, provider.Label().size());
	total = SaturatingAdd(total, provider.RepositoryName().size());
	total = SaturatingAdd(total, provider.InputBox().Value().size());
	total = SaturatingAdd(total, provider.InputBox().Placeholder().size());
	if (provider.RootUri()) total = SaturatingAdd(total, provider.RootUri()->ToString().size() * sizeof(wchar_t));
	if (provider.CommitTemplate()) total = SaturatingAdd(total, provider.CommitTemplate()->size());
	if (provider.AcceptInputCommand()) total = SaturatingAdd(total, PayloadBytes(*provider.AcceptInputCommand()));
	total = AddPayloads(total, provider.StatusBarCommands());
	return std::accumulate(provider.Groups().begin(), provider.Groups().end(), total,
		[](std::size_t sum, const auto& group) { return SaturatingAdd(sum, PayloadBytes(group)); });
}

bool SameOwner(const ScmOwner& left, const ScmOwner& right) noexcept
{
	return left == right;
}

} // namespace

struct SourceControlService::Impl final {
private:
	friend class SourceControlService;

	class Provider final {
	public:
		explicit Provider(ScmProviderState registration)
			: state(std::move(registration)) {}

		//! One copy of each group belongs to the index. Duplicates reject
		//! the prepared registration without changing the live provider.
		[[nodiscard]] bool IndexGroups()
		{
			for (auto& group : std::exchange(state.m_groups, {})) {
				const auto id = group.Id();
				if (!groups.emplace(id, std::move(group)).second) return false;
			}
			return true;
		}

		[[nodiscard]] ScmProviderState Snapshot() const
		{
			auto snapshot = state;
			snapshot.m_groups.reserve(groups.size());
			for (const auto& group : groups) snapshot.m_groups.push_back(group.second);
			return snapshot;
		}

		[[nodiscard]] bool MatchesOwner(const ScmOwner& owner) const noexcept
		{
			return SameOwner(state.Owner(), owner);
		}

		[[nodiscard]] bool HasOwnerId(std::string_view id) const noexcept { return state.Owner().Id() == id; }

	private:
		friend class SourceControlService;
		ScmProviderState state;
		std::map<std::string, ScmResourceGroupState, std::less<>> groups;
	};

	std::mutex mutex;
	SourceControlServiceLimits limits;
	std::map<std::string, Provider, std::less<>> providers;
	//! Retained after disposal so a late callback from an older generation cannot resurrect state.
	std::map<std::string, std::uint64_t, std::less<>> ownerGenerations;
	std::optional<ScmGlobalInputState> globalInput;
	const std::shared_ptr<ScmListenerRegistry> subscriptions = std::make_shared<ScmListenerRegistry>();
	std::uint64_t nextSubscriptionId{ 1 };
	std::uint64_t revision{ 1 };
	bool stopped{};

public:
	explicit Impl(SourceControlServiceLimits initialLimits)
		: limits(std::move(initialLimits))
	{
		if (limits.maximumOwners == 0) limits.maximumOwners = 1;
		if (limits.maximumProviders == 0) limits.maximumProviders = 1;
		if (limits.maximumGroupsPerProvider == 0) limits.maximumGroupsPerProvider = 1;
		if (limits.maximumResourcesPerGroup == 0) limits.maximumResourcesPerGroup = 1;
		if (limits.maximumPayloadBytes == 0) limits.maximumPayloadBytes = 1;
		if (limits.maximumSubscriptions == 0) limits.maximumSubscriptions = 1;
	}

private:
	[[nodiscard]] ScmOperationResult Current(const EScmOperationStatus status) const noexcept
	{
		return { .status = status, .revision = revision };
	}

	//! Stage notification strings before publication. Inserts can fail without
	//! changing the map, replacements consume prepared state with no allocations.
	template<class Publish>
	[[nodiscard]] ScmOperationResult CommitLocked(ScmServiceChange& change, ScmServiceChange next,
		Publish publish, EScmOperationStatus status = EScmOperationStatus::Succeeded)
	{
		if (revision == (std::numeric_limits<std::uint64_t>::max)()) {
			return Current(EScmOperationStatus::RevisionExhausted);
		}
		publish();
		next.m_revision = ++revision;
		change = std::move(next);
		return Current(status);
	}

	[[nodiscard]] bool OwnerHasLiveStateLocked(const std::string_view ownerId) const noexcept
	{
		if (globalInput && globalInput->Owner().Id() == ownerId) return true;
		return std::any_of(providers.begin(), providers.end(), [ownerId](const auto& entry) {
			return entry.second.HasOwnerId(ownerId);
		});
	}

	[[nodiscard]] EScmOperationStatus PrepareOwnerLocked(const ScmOwner& owner) noexcept
	{
		if (!owner.IsValid()) return EScmOperationStatus::InvalidOwner;
		const auto found = ownerGenerations.find(owner.Id());
		if (found == ownerGenerations.end()) {
			if (ownerGenerations.size() >= limits.maximumOwners) return EScmOperationStatus::OwnerLimitExceeded;
			// The generation fence has its own admission limit and survives
			// failed provider registrations as well as provider disposal.
			return CallbackBoundary::Invoke([&] {
				ownerGenerations.emplace(owner.Id(), owner.Generation());
				return EScmOperationStatus::Succeeded;
			}, []() noexcept { return EScmOperationStatus::OwnerLimitExceeded; });
		}
		if (found->second == owner.Generation()) return EScmOperationStatus::Succeeded;
		if (owner.Generation() < found->second || OwnerHasLiveStateLocked(owner.Id())) {
			return EScmOperationStatus::OwnerGenerationConflict;
		}
		found->second = owner.Generation();
		return EScmOperationStatus::Succeeded;
	}

	[[nodiscard]] EScmOperationStatus ValidateOwnerLocked(const ScmOwner& owner) const noexcept
	{
		if (!owner.IsValid()) return EScmOperationStatus::InvalidOwner;
		const auto found = ownerGenerations.find(owner.Id());
		if (found == ownerGenerations.end()) return EScmOperationStatus::InvalidOwner;
		return found->second == owner.Generation()
			? EScmOperationStatus::Succeeded : EScmOperationStatus::OwnerGenerationConflict;
	}

	[[nodiscard]] ScmServiceSnapshot SnapshotLocked() const
	{
		ScmServiceSnapshot snapshot;
		snapshot.m_revision = revision;
		snapshot.m_stopped = stopped;
		// Preserve the advisory prefix on allocation failure. A provider joins
		// the snapshot only once its complete group set has been copied.
		(void)CallbackBoundary::Try([&] {
			snapshot.m_globalInput = globalInput;
			snapshot.m_providers.reserve(providers.size());
			for (const auto& entry : providers) {
				snapshot.m_providers.push_back(entry.second.Snapshot());
			}
		});
		return snapshot;
	}

	template<EScmOperationStatus failure = EScmOperationStatus::PayloadLimitExceeded, class Mutation>
	[[nodiscard]] ScmOperationResult ApplyMutation(Mutation mutation)
	{
		std::vector<std::shared_ptr<const ScmServiceListener>> targets;
		ScmServiceChange change;
		ScmOperationResult result;
		{
			std::lock_guard lock(mutex);
			if (stopped) return Current(EScmOperationStatus::Stopped);
			result = CallbackBoundary::Invoke([&] { return mutation(change); },
				[&]() noexcept { return Current(failure); });
			if (!result.Succeeded() || change.Revision() == 0) return result;
			if (!CallbackBoundary::Try([&] { targets = subscriptions->Snapshot(); })) return result;
		}

		// Each mutation owns a private delivery batch. Both copying and
		// invoking arbitrary listener code can reenter this service. Isolate
		// each failed copy just like a failed notification.
		std::vector<ScmServiceListener> listeners;
		if (!CallbackBoundary::Try([&] { listeners.reserve(targets.size()); })) return result;
		for (const auto& target : targets) {
			(void)CallbackBoundary::Try([&] { listeners.push_back(*target); });
		}
		for (const auto& listener : listeners) {
			(void)CallbackBoundary::Try([&] { listener(change); });
		}
		return result;
	}
};

bool ScmOwner::IsValid() const noexcept
{
	return m_generation != 0 && SourceControlService::IsValidStableId(m_id);
}

SourceControlService::SourceControlService(SourceControlServiceLimits limits)
	: m_impl(std::make_unique<Impl>(std::move(limits)))
{
}

SourceControlService::~SourceControlService()
{
	(void)Stop();
}

bool SourceControlService::IsValidStableId(const std::string_view value) noexcept
{
	return IsValidStableIdValue(value);
}

ScmOperationResult SourceControlService::CreateProvider(const ScmCreateProviderRequest& request)
{
	return m_impl->ApplyMutation<EScmOperationStatus::ProviderLimitExceeded>([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->PrepareOwnerLocked(request.provider.Owner());
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		const auto& provider = request.provider;
		if (!IsValidProviderMetadata(provider)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		if (provider.Groups().size() > m_impl->limits.maximumGroupsPerProvider ||
			PayloadBytes(provider) > m_impl->limits.maximumPayloadBytes) {
			return m_impl->Current(provider.Groups().size() > m_impl->limits.maximumGroupsPerProvider
				? EScmOperationStatus::GroupLimitExceeded : EScmOperationStatus::PayloadLimitExceeded);
		}
		for (const auto& group : provider.Groups()) {
			if (!SameOwner(group.Owner(), provider.Owner()) || group.ProviderHandle() != provider.Handle() ||
				!IsValidGroupMetadata(group) || group.Resources().size() > m_impl->limits.maximumResourcesPerGroup) {
				return m_impl->Current(EScmOperationStatus::InvalidPayload);
			}
			// PayloadBytes(provider) has already included each group's entire
			// payload under the same bound.
			if (!std::all_of(group.Resources().begin(), group.Resources().end(), IsValidResource)) {
				return m_impl->Current(EScmOperationStatus::InvalidResource);
			}
		}
		Impl::Provider stored(provider);
		if (!stored.IndexGroups()) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		const auto found = m_impl->providers.find(provider.Handle());
		const bool replacing = found != m_impl->providers.end();
		if (replacing && !found->second.MatchesOwner(provider.Owner())) {
			return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
		}
		if (!replacing && m_impl->providers.size() >= m_impl->limits.maximumProviders) {
			return m_impl->Current(EScmOperationStatus::ProviderLimitExceeded);
		}
		return m_impl->CommitLocked(change, { replacing ? EScmChangeKind::ProviderUpdated : EScmChangeKind::ProviderCreated,
			provider.Handle(), std::nullopt }, [&] {
			m_impl->providers.insert_or_assign(provider.Handle(), std::move(stored));
		}, replacing ? EScmOperationStatus::Replayed : EScmOperationStatus::Succeeded);
	});
}

ScmOperationResult SourceControlService::UpdateProvider(const ScmUpdateProviderRequest& request)
{
	return m_impl->ApplyMutation([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->ValidateOwnerLocked(request.owner);
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		if (!IsValidStableIdValue(request.handle)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		const auto found = m_impl->providers.find(request.handle);
		if (found == m_impl->providers.end()) return m_impl->Current(EScmOperationStatus::InvalidProvider);
		if (!found->second.MatchesOwner(request.owner)) return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
		if (request.label && !IsValidText(*request.label, kMaximumLabelBytes, false)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		if (request.inputBox && !IsValidInputBox(*request.inputBox)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		if (request.commitTemplate && !IsValidText(*request.commitTemplate, kMaximumInputValueBytes)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		if (request.acceptInputCommand && !IsValidCommand(*request.acceptInputCommand)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		if (request.statusBarCommands && !std::all_of(request.statusBarCommands->begin(), request.statusBarCommands->end(), IsValidCommand)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		std::size_t payload{};
		if (request.label) payload = SaturatingAdd(payload, request.label->size());
		if (request.inputBox) payload = SaturatingAdd(payload, request.inputBox->Value().size() + request.inputBox->Placeholder().size());
		if (request.commitTemplate) payload = SaturatingAdd(payload, request.commitTemplate->size());
		if (request.acceptInputCommand) payload = SaturatingAdd(payload, PayloadBytes(*request.acceptInputCommand));
		if (request.statusBarCommands) payload = AddPayloads(payload, *request.statusBarCommands);
		if (payload > m_impl->limits.maximumPayloadBytes) return m_impl->Current(EScmOperationStatus::PayloadLimitExceeded);
		auto label = request.label;
		auto inputBox = request.inputBox;
		auto commitTemplate = request.commitTemplate;
		auto acceptInputCommand = request.acceptInputCommand;
		auto statusBarCommands = request.statusBarCommands;
		return m_impl->CommitLocked(change, { EScmChangeKind::ProviderUpdated,
			request.handle, std::nullopt }, [&] {
			auto& state = found->second.state;
			if (label) state.m_label = std::move(*label);
			if (inputBox) state.m_inputBox = std::move(*inputBox);
			if (request.clearCount) state.m_count.reset();
			else if (request.count) state.m_count = *request.count;
			if (request.clearCommitTemplate) state.m_commitTemplate.reset();
			else if (commitTemplate) state.m_commitTemplate = std::move(commitTemplate);
			if (request.clearAcceptInputCommand) state.m_acceptInputCommand.reset();
			else if (acceptInputCommand) state.m_acceptInputCommand = std::move(acceptInputCommand);
			if (request.clearStatusBarCommands) state.m_statusBarCommands.clear();
			else if (statusBarCommands) state.m_statusBarCommands = std::move(*statusBarCommands);
		});
	});
}

ScmOperationResult SourceControlService::CreateGroup(const ScmCreateGroupRequest& request)
{
	return m_impl->ApplyMutation<EScmOperationStatus::GroupLimitExceeded>([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->PrepareOwnerLocked(request.group.Owner());
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		const auto& group = request.group;
		if (!IsValidGroupMetadata(group) || group.Resources().size() > m_impl->limits.maximumResourcesPerGroup ||
			PayloadBytes(group) > m_impl->limits.maximumPayloadBytes) {
			return m_impl->Current(group.Resources().size() > m_impl->limits.maximumResourcesPerGroup
				? EScmOperationStatus::ResourceLimitExceeded : EScmOperationStatus::PayloadLimitExceeded);
		}
		const auto provider = m_impl->providers.find(group.ProviderHandle());
		if (provider == m_impl->providers.end()) return m_impl->Current(EScmOperationStatus::InvalidProvider);
		if (!provider->second.MatchesOwner(group.Owner())) return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
		if (!std::all_of(group.Resources().begin(), group.Resources().end(), IsValidResource)) return m_impl->Current(EScmOperationStatus::InvalidResource);
		auto& groups = provider->second.groups;
		const bool replacing = groups.contains(group.Id());
		if (!replacing && groups.size() >= m_impl->limits.maximumGroupsPerProvider) {
			return m_impl->Current(EScmOperationStatus::GroupLimitExceeded);
		}
		return m_impl->CommitLocked(change, { replacing ? EScmChangeKind::GroupUpdated : EScmChangeKind::GroupCreated,
			group.ProviderHandle(), group.Id() }, [&] {
			groups.insert_or_assign(group.Id(), ScmResourceGroupState(group));
		}, replacing ? EScmOperationStatus::Replayed : EScmOperationStatus::Succeeded);
	});
}

ScmOperationResult SourceControlService::UpdateGroup(const ScmUpdateGroupRequest& request)
{
	return m_impl->ApplyMutation([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->ValidateOwnerLocked(request.owner);
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		if (!IsValidStableIdValue(request.providerHandle) || !IsValidStableIdValue(request.groupId)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		const auto provider = m_impl->providers.find(request.providerHandle);
		if (provider == m_impl->providers.end()) return m_impl->Current(EScmOperationStatus::InvalidProvider);
		if (!provider->second.MatchesOwner(request.owner)) return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
		const auto found = provider->second.groups.find(request.groupId);
		if (found == provider->second.groups.end()) return m_impl->Current(EScmOperationStatus::InvalidGroup);
		if (request.label && !IsValidText(*request.label, kMaximumLabelBytes, false)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		if (request.contextValue && !IsValidText(*request.contextValue, kMaximumContextValueBytes)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		auto label = request.label;
		auto contextValue = request.contextValue;
		return m_impl->CommitLocked(change, { EScmChangeKind::GroupUpdated,
			request.providerHandle, request.groupId }, [&] {
			if (label) found->second.m_label = std::move(*label);
			if (request.hideWhenEmpty) found->second.m_hideWhenEmpty = *request.hideWhenEmpty;
			if (contextValue) found->second.m_contextValue = std::move(*contextValue);
		});
	});
}

ScmOperationResult SourceControlService::ReplaceResources(const ScmReplaceResourcesRequest& request)
{
	return m_impl->ApplyMutation([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->ValidateOwnerLocked(request.owner);
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		if (!IsValidStableIdValue(request.providerHandle) || !IsValidStableIdValue(request.groupId)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		if (request.resources.size() > m_impl->limits.maximumResourcesPerGroup) return m_impl->Current(EScmOperationStatus::ResourceLimitExceeded);
		std::size_t payload{};
		for (const auto& resource : request.resources) {
			if (!IsValidResource(resource)) return m_impl->Current(EScmOperationStatus::InvalidResource);
			payload = SaturatingAdd(payload, PayloadBytes(resource));
		}
		if (payload > m_impl->limits.maximumPayloadBytes) return m_impl->Current(EScmOperationStatus::PayloadLimitExceeded);
		const auto provider = m_impl->providers.find(request.providerHandle);
		if (provider == m_impl->providers.end()) return m_impl->Current(EScmOperationStatus::InvalidProvider);
		if (!provider->second.MatchesOwner(request.owner)) return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
		const auto group = provider->second.groups.find(request.groupId);
		if (group == provider->second.groups.end()) return m_impl->Current(EScmOperationStatus::InvalidGroup);
		auto resources = request.resources;
		return m_impl->CommitLocked(change, { EScmChangeKind::ResourcesReplaced,
			request.providerHandle, request.groupId },
			[&] { group->second.m_resources.swap(resources); });
	});
}

ScmOperationResult SourceControlService::UpdateInputBox(const ScmInputBoxUpdateRequest& request)
{
	return m_impl->ApplyMutation([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->ValidateOwnerLocked(request.owner);
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		if (!IsValidStableIdValue(request.handle) || !IsValidInputBox(request.inputBox)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		if (request.global) {
			if (m_impl->globalInput && !SameOwner(m_impl->globalInput->Owner(), request.owner)) return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
			ScmGlobalInputState input{ request.owner, request.handle, request.inputBox };
			return m_impl->CommitLocked(change, { EScmChangeKind::InputBoxChanged,
			std::nullopt, std::nullopt },
				[&] { m_impl->globalInput = std::move(input); });
		}
		const auto provider = m_impl->providers.find(request.handle);
		if (provider == m_impl->providers.end()) return m_impl->Current(EScmOperationStatus::InvalidProvider);
		if (!provider->second.MatchesOwner(request.owner)) return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
		auto input = request.inputBox;
		return m_impl->CommitLocked(change, { EScmChangeKind::InputBoxChanged,
			request.handle, std::nullopt }, [&] { provider->second.state.m_inputBox = std::move(input); });
	});
}

ScmOperationResult SourceControlService::DisposeProvider(const ScmDisposeProviderRequest& request)
{
	return m_impl->ApplyMutation([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->ValidateOwnerLocked(request.owner);
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		if (!IsValidStableIdValue(request.handle)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		const auto found = m_impl->providers.find(request.handle);
		if (found == m_impl->providers.end()) return m_impl->Current(EScmOperationStatus::NotApplicable);
		if (!found->second.MatchesOwner(request.owner)) return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
		return m_impl->CommitLocked(change, { EScmChangeKind::ProviderDisposed,
			request.handle, std::nullopt }, [&] { m_impl->providers.erase(found); });
	});
}

ScmOperationResult SourceControlService::DisposeGroup(const ScmDisposeGroupRequest& request)
{
	return m_impl->ApplyMutation([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->ValidateOwnerLocked(request.owner);
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		if (!IsValidStableIdValue(request.providerHandle) || !IsValidStableIdValue(request.groupId)) return m_impl->Current(EScmOperationStatus::InvalidPayload);
		const auto provider = m_impl->providers.find(request.providerHandle);
		if (provider == m_impl->providers.end()) return m_impl->Current(EScmOperationStatus::NotApplicable);
		if (!provider->second.MatchesOwner(request.owner)) return m_impl->Current(EScmOperationStatus::OwnerGenerationConflict);
		const auto group = provider->second.groups.find(request.groupId);
		if (group == provider->second.groups.end()) return m_impl->Current(EScmOperationStatus::NotApplicable);
		return m_impl->CommitLocked(change, { EScmChangeKind::GroupDisposed,
			request.providerHandle, request.groupId },
			[&] { provider->second.groups.erase(group); });
	});
}

ScmOperationResult SourceControlService::DisposeOwner(const ScmOwner& owner)
{
	return m_impl->ApplyMutation([&](ScmServiceChange& change) {
		const auto ownerStatus = m_impl->ValidateOwnerLocked(owner);
		if (ownerStatus != EScmOperationStatus::Succeeded) return m_impl->Current(ownerStatus);
		if (!m_impl->OwnerHasLiveStateLocked(owner.Id())) {
			return m_impl->Current(EScmOperationStatus::NotApplicable);
		}
		return m_impl->CommitLocked(change, { EScmChangeKind::OwnerDisposed,
			std::nullopt, std::nullopt }, [&] {
			std::erase_if(m_impl->providers, [&](const auto& entry) { return entry.second.MatchesOwner(owner); });
			if (m_impl->globalInput && SameOwner(m_impl->globalInput->Owner(), owner)) m_impl->globalInput.reset();
		});
	});
}

ScmOperationResult SourceControlService::DisposeAll()
{
	return m_impl->ApplyMutation([&](ScmServiceChange& change) {
		if (m_impl->providers.empty() && !m_impl->globalInput) return m_impl->Current(EScmOperationStatus::NotApplicable);
		return m_impl->CommitLocked(change, { EScmChangeKind::OwnerDisposed,
			std::nullopt, std::nullopt }, [&] {
			m_impl->providers.clear();
			m_impl->globalInput.reset();
		});
	});
}

ScmOperationResult SourceControlService::Stop() noexcept
{
	std::unique_lock lock(m_impl->mutex);
	if (m_impl->stopped) return m_impl->Current(EScmOperationStatus::Stopped);
	m_impl->stopped = true;
	m_impl->providers.clear();
	m_impl->globalInput.reset();
	if (m_impl->revision != (std::numeric_limits<std::uint64_t>::max)()) ++m_impl->revision;
	const auto result = m_impl->Current(EScmOperationStatus::Succeeded);
	lock.unlock();
	m_impl->subscriptions->Clear();
	return result;
}

ScmServiceSnapshot SourceControlService::Snapshot() const
{
	std::lock_guard lock(m_impl->mutex);
	return std::as_const(*m_impl).SnapshotLocked();
}

ScmServiceSubscription SourceControlService::Observe(ScmServiceListener listener)
{
	if (!listener) return {};
	return CallbackBoundary::Invoke([&]() -> ScmServiceSubscription {
		const auto target = std::make_shared<const ScmServiceListener>(std::move(listener));
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped || m_impl->nextSubscriptionId == 0) return {};
		auto connection = ScmListenerRegistry::AttachPrepared(
			m_impl->subscriptions, m_impl->nextSubscriptionId, target, m_impl->limits.maximumSubscriptions);
		if (connection) ++m_impl->nextSubscriptionId;
		return connection;
	}, []() noexcept { return ScmServiceSubscription{}; });
}

} // namespace workbench::scm
