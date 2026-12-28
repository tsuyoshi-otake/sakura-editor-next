/*! @file
 * @brief VS Code-compatible source-control provider model.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <sakura/uri/UriIdentity.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace workbench::scm {

//! A source-control provider is fenced to the extension generation that created it.
class ScmOwner final {
public:
	ScmOwner() = default;
	ScmOwner(std::string id, std::uint64_t generation)
		: m_id(std::move(id)), m_generation(generation) {}

	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] bool operator==(const ScmOwner& other) const noexcept
	{
		return m_generation == other.m_generation && m_id == other.m_id;
	}

private:
	std::string m_id;
	std::uint64_t m_generation{};
};

//! The input box owns a draft and the presentation inherited from its provider.
//! Editing the draft alone must preserve visibility and the branch placeholder.
class ScmInputBoxState final {
public:
	ScmInputBoxState() = default;
	ScmInputBoxState(std::string text, std::string placeholder, bool enabled, bool visible)
		: m_value(std::move(text)), m_placeholder(std::move(placeholder)), m_enabled(enabled), m_visible(visible) {}

	[[nodiscard]] const std::string& Value() const noexcept { return m_value; }
	[[nodiscard]] const std::string& Placeholder() const noexcept { return m_placeholder; }
	[[nodiscard]] bool Enabled() const noexcept { return m_enabled; }
	[[nodiscard]] bool Visible() const noexcept { return m_visible; }
	void ReplaceDraft(std::string text) noexcept { m_value = std::move(text); }

	[[nodiscard]] bool operator==(const ScmInputBoxState& other) const noexcept
	{
		return m_value == other.m_value && m_placeholder == other.m_placeholder
			&& m_enabled == other.m_enabled && m_visible == other.m_visible;
	}

private:
	std::string m_value;
	std::string m_placeholder;
	bool m_enabled{ true };
	bool m_visible{ true };
};

//! A serialized VS Code command. Both display text and the invocation
//! (including its arguments) belong to the same published action.
class ScmCommand final {
public:
	ScmCommand(std::string command, std::string title, std::string tooltip, std::string arguments = "[]")
		: m_command(std::move(command)), m_title(std::move(title)),
		m_tooltip(std::move(tooltip)), m_arguments(std::move(arguments)) {}

	[[nodiscard]] const std::string& Id() const noexcept { return m_command; }
	[[nodiscard]] const std::string& Title() const noexcept { return m_title; }
	//! Upstream renders remote names and commit counts in this hover text.
	[[nodiscard]] const std::string& Tooltip() const noexcept { return m_tooltip; }
	[[nodiscard]] const std::string& ArgumentsJson() const noexcept { return m_arguments; }

	[[nodiscard]] bool operator==(const ScmCommand& other) const noexcept
	{
		return m_command == other.m_command && m_arguments == other.m_arguments
			&& m_title == other.m_title && m_tooltip == other.m_tooltip;
	}

private:
	std::string m_command;
	std::string m_title;
	std::string m_tooltip;
	std::string m_arguments;
};

//! The stable public SourceControlResourceState projection.
class ScmResourceState final {
public:
	ScmResourceState(platform::uri::Uri uri, std::optional<ScmCommand> command,
		std::optional<std::string> tooltip, bool strikeThrough, bool faded,
		std::optional<std::string> lightIcon, std::optional<std::string> darkIcon, std::string context)
		: m_uri(std::move(uri)), m_command(std::move(command)), m_tooltip(std::move(tooltip)),
		m_strikeThrough(strikeThrough), m_faded(faded), m_lightIcon(std::move(lightIcon)),
		m_darkIcon(std::move(darkIcon)), m_context(std::move(context)) {}

	[[nodiscard]] const platform::uri::Uri& ResourceUri() const noexcept { return m_uri; }
	[[nodiscard]] const std::optional<ScmCommand>& Command() const noexcept { return m_command; }
	[[nodiscard]] const std::optional<std::string>& Tooltip() const noexcept { return m_tooltip; }
	[[nodiscard]] const std::optional<std::string>& LightIconPath() const noexcept { return m_lightIcon; }
	[[nodiscard]] const std::optional<std::string>& DarkIconPath() const noexcept { return m_darkIcon; }
	[[nodiscard]] bool StrikeThrough() const noexcept { return m_strikeThrough; }
	[[nodiscard]] bool Faded() const noexcept { return m_faded; }
	[[nodiscard]] const std::string& ContextValue() const noexcept { return m_context; }

private:
	platform::uri::Uri m_uri;
	std::optional<ScmCommand> m_command;
	std::optional<std::string> m_tooltip;
	bool m_strikeThrough;
	bool m_faded;
	std::optional<std::string> m_lightIcon;
	std::optional<std::string> m_darkIcon;
	std::string m_context;
};

class ScmResourceGroupState final {
public:
	ScmResourceGroupState(ScmOwner owner, std::string providerHandle, std::string id, std::string label,
		bool hideWhenEmpty, std::string context, std::vector<ScmResourceState> resources)
		: m_owner(std::move(owner)), m_providerHandle(std::move(providerHandle)), m_id(std::move(id)),
		m_label(std::move(label)), m_hideWhenEmpty(hideWhenEmpty), m_contextValue(std::move(context)),
		m_resources(std::move(resources)) {}

	[[nodiscard]] const ScmOwner& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const std::string& ProviderHandle() const noexcept { return m_providerHandle; }
	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] const std::string& Label() const noexcept { return m_label; }
	[[nodiscard]] bool HideWhenEmpty() const noexcept { return m_hideWhenEmpty; }
	[[nodiscard]] const std::string& ContextValue() const noexcept { return m_contextValue; }
	[[nodiscard]] const std::vector<ScmResourceState>& Resources() const noexcept { return m_resources; }

private:
	friend class SourceControlService;
	ScmOwner m_owner;
	std::string m_providerHandle;
	std::string m_id;
	std::string m_label;
	bool m_hideWhenEmpty;
	std::string m_contextValue;
	std::vector<ScmResourceState> m_resources;
};

//! Stable provider identity. The registration owns its initial command set and
//! groups. Later service updates preserve that identity and generation.
class ScmProviderState final {
public:
	ScmProviderState() = default;
	ScmProviderState(ScmOwner owner, std::string handle, std::string id, std::string label,
		std::string name, std::optional<platform::uri::Uri> root)
		: m_owner(std::move(owner)), m_handle(std::move(handle)), m_id(std::move(id)),
		m_label(std::move(label)), m_name(std::move(name)), m_rootUri(std::move(root)) {}

	[[nodiscard]] const ScmOwner& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const std::string& Handle() const noexcept { return m_handle; }
	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	//! ISCMProvider.label identifies the provider, e.g. "Git". The native
	//! repository row uses Name(), reserving Label() for the row title.
	//! MainThreadSCMProvider derives ISCMProvider.name from the workspace
	//! folder matching rootUri or from basename(rootUri), falling back to
	//! label when absent. Only validation needs the raw repository name.
	[[nodiscard]] const std::string& Label() const noexcept { return m_label; }
	[[nodiscard]] const std::string& RepositoryName() const noexcept { return m_name; }
	[[nodiscard]] const std::string& Name() const noexcept { return m_name.empty() ? m_label : m_name; }
	[[nodiscard]] const std::optional<platform::uri::Uri>& RootUri() const noexcept { return m_rootUri; }
	[[nodiscard]] const ScmInputBoxState& InputBox() const noexcept { return m_inputBox; }
	[[nodiscard]] const std::optional<std::int32_t>& Count() const noexcept { return m_count; }
	[[nodiscard]] const std::optional<std::string>& CommitTemplate() const noexcept { return m_commitTemplate; }
	[[nodiscard]] const std::optional<ScmCommand>& AcceptInputCommand() const noexcept { return m_acceptInputCommand; }
	[[nodiscard]] const std::vector<ScmCommand>& StatusBarCommands() const noexcept { return m_statusBarCommands; }
	[[nodiscard]] const std::vector<ScmResourceGroupState>& Groups() const noexcept { return m_groups; }

	void ConfigureInput(ScmInputBoxState input, std::optional<std::string> commitTemplate,
		std::optional<ScmCommand> accept, std::vector<ScmCommand> commands) noexcept
	{
		m_inputBox = std::move(input);
		m_commitTemplate = std::move(commitTemplate);
		m_acceptInputCommand = std::move(accept);
		m_statusBarCommands = std::move(commands);
	}

	void RestoreDraft(std::string text) noexcept { m_inputBox.ReplaceDraft(std::move(text)); }

	void ReplaceGroups(std::vector<ScmResourceGroupState> groups, std::optional<std::int32_t> count) noexcept
	{
		m_groups = std::move(groups);
		m_count = count;
	}

private:
	friend class SourceControlService;
	ScmOwner m_owner;
	std::string m_handle;
	std::string m_id;
	std::string m_label;
	std::string m_name;
	std::optional<platform::uri::Uri> m_rootUri;
	ScmInputBoxState m_inputBox;
	std::optional<std::int32_t> m_count;
	std::optional<std::string> m_commitTemplate;
	std::optional<ScmCommand> m_acceptInputCommand;
	std::vector<ScmCommand> m_statusBarCommands;
	std::vector<ScmResourceGroupState> m_groups;
};

class ScmGlobalInputState final {
public:
	ScmGlobalInputState(ScmOwner owner, std::string handle, ScmInputBoxState input)
		: m_owner(std::move(owner)), m_handle(std::move(handle)), m_inputBox(std::move(input)) {}
	[[nodiscard]] const ScmOwner& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const std::string& Handle() const noexcept { return m_handle; }
	[[nodiscard]] const ScmInputBoxState& InputBox() const noexcept { return m_inputBox; }

private:
	ScmOwner m_owner;
	std::string m_handle;
	ScmInputBoxState m_inputBox;
};

class ScmServiceSnapshot final {
public:
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool Stopped() const noexcept { return m_stopped; }
	[[nodiscard]] const std::optional<ScmGlobalInputState>& GlobalInput() const noexcept { return m_globalInput; }
	[[nodiscard]] const std::vector<ScmProviderState>& Providers() const & noexcept { return m_providers; }
	[[nodiscard]] std::vector<ScmProviderState> Providers() && noexcept { return std::move(m_providers); }

private:
	friend class SourceControlService;
	std::uint64_t m_revision{};
	bool m_stopped{};
	std::optional<ScmGlobalInputState> m_globalInput;
	std::vector<ScmProviderState> m_providers;
};

struct ScmCreateProviderRequest final {
	const ScmProviderState provider;
};

struct ScmUpdateProviderRequest final {
	const ScmOwner owner;
	const std::string handle;
	const std::optional<std::string> label;
	const std::optional<ScmInputBoxState> inputBox;
	const std::optional<std::int32_t> count;
	const bool clearCount{};
	const std::optional<std::string> commitTemplate;
	const bool clearCommitTemplate{};
	const std::optional<ScmCommand> acceptInputCommand;
	const bool clearAcceptInputCommand{};
	const std::optional<std::vector<ScmCommand>> statusBarCommands;
	const bool clearStatusBarCommands{};
};

struct ScmCreateGroupRequest final {
	const ScmResourceGroupState group;
};

struct ScmUpdateGroupRequest final {
	const ScmOwner owner;
	const std::string providerHandle;
	const std::string groupId;
	const std::optional<std::string> label;
	const std::optional<bool> hideWhenEmpty;
	const std::optional<std::string> contextValue;
};

struct ScmReplaceResourcesRequest final {
	const ScmOwner owner;
	const std::string providerHandle;
	const std::string groupId;
	const std::vector<ScmResourceState> resources;
};

struct ScmInputBoxUpdateRequest final {
	const ScmOwner owner;
	const std::string handle;
	const ScmInputBoxState inputBox;
	const bool global{};
};

struct ScmDisposeProviderRequest final {
	const ScmOwner owner;
	const std::string handle;
};

struct ScmDisposeGroupRequest final {
	const ScmOwner owner;
	const std::string providerHandle;
	const std::string groupId;
};

enum class EScmOperationStatus : std::uint8_t {
	Succeeded,
	Replayed,
	NotApplicable,
	Stopped,
	InvalidOwner,
	InvalidProvider,
	InvalidGroup,
	InvalidResource,
	InvalidPayload,
	OwnerLimitExceeded,
	ProviderLimitExceeded,
	GroupLimitExceeded,
	ResourceLimitExceeded,
	PayloadLimitExceeded,
	OwnerGenerationConflict,
	RevisionExhausted,
};

struct ScmOperationResult final {
	EScmOperationStatus status{ EScmOperationStatus::InvalidPayload };
	std::uint64_t revision{};

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EScmOperationStatus::Succeeded || status == EScmOperationStatus::Replayed;
	}
};

enum class EScmChangeKind : std::uint8_t {
	ProviderCreated,
	ProviderUpdated,
	ProviderDisposed,
	GroupCreated,
	GroupUpdated,
	GroupDisposed,
	ResourcesReplaced,
	InputBoxChanged,
	OwnerDisposed,
};

//! The service prepares all payload strings before mutating state. Stamping a
//! successful revision and transferring the prepared change cannot allocate.
class ScmServiceChange final {
public:
	ScmServiceChange() = default;
	ScmServiceChange(EScmChangeKind kind, std::optional<std::string> provider, std::optional<std::string> group)
		: m_kind(kind), m_providerHandle(std::move(provider)), m_groupId(std::move(group)) {}

	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] EScmChangeKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] const std::optional<std::string>& ProviderHandle() const noexcept { return m_providerHandle; }
	[[nodiscard]] const std::optional<std::string>& GroupId() const noexcept { return m_groupId; }

private:
	friend class SourceControlService;
	std::uint64_t m_revision{};
	EScmChangeKind m_kind{ EScmChangeKind::ProviderCreated };
	std::optional<std::string> m_providerHandle;
	std::optional<std::string> m_groupId;
};
static_assert(std::is_nothrow_move_assignable_v<ScmServiceChange>);

//! The handle may outlive the service. Disconnecting does not wait for delivery.
//! A mutation that has already acquired its listener batch may still notify.
class IScmServiceSubscription {
public:
	virtual ~IScmServiceSubscription() = default;
};
using ScmServiceSubscription = std::unique_ptr<IScmServiceSubscription>;
using ScmServiceListener = std::function<void(const ScmServiceChange&)>;

struct SourceControlServiceLimits final {
	std::size_t maximumOwners{ 128 };
	std::size_t maximumProviders{ 128 };
	std::size_t maximumGroupsPerProvider{ 128 };
	std::size_t maximumResourcesPerGroup{ 4096 };
	std::size_t maximumPayloadBytes{ 1U << 20 };
	std::size_t maximumSubscriptions{ 256 };
};

//!
//! @brief Thread-safe SourceControl/SourceControlResourceGroup authority.
//!
//! This model deliberately owns no HWND, extension object, pipe, or filesystem handle.
//! Providers send stable snapshots into it; native projections consume immutable
//! snapshots. Owner generations remain fenced for the lifetime of the service so a late
//! callback from a disposed provider cannot resurrect it.
//!
class SourceControlService final {
public:
	explicit SourceControlService(SourceControlServiceLimits limits = {});
	~SourceControlService();

	SourceControlService(const SourceControlService&) = delete;
	SourceControlService& operator=(const SourceControlService&) = delete;

	[[nodiscard]] ScmOperationResult CreateProvider(const ScmCreateProviderRequest& request);
	[[nodiscard]] ScmOperationResult UpdateProvider(const ScmUpdateProviderRequest& request);
	[[nodiscard]] ScmOperationResult CreateGroup(const ScmCreateGroupRequest& request);
	[[nodiscard]] ScmOperationResult UpdateGroup(const ScmUpdateGroupRequest& request);
	[[nodiscard]] ScmOperationResult ReplaceResources(const ScmReplaceResourcesRequest& request);
	[[nodiscard]] ScmOperationResult UpdateInputBox(const ScmInputBoxUpdateRequest& request);
	[[nodiscard]] ScmOperationResult DisposeProvider(const ScmDisposeProviderRequest& request);
	[[nodiscard]] ScmOperationResult DisposeGroup(const ScmDisposeGroupRequest& request);
	[[nodiscard]] ScmOperationResult DisposeOwner(const ScmOwner& owner);
	[[nodiscard]] ScmOperationResult DisposeAll();
	[[nodiscard]] ScmOperationResult Stop() noexcept;

	[[nodiscard]] ScmServiceSnapshot Snapshot() const;
	//! Keep the returned connection while listening. A null handle indicates refusal.
	[[nodiscard]] ScmServiceSubscription Observe(ScmServiceListener listener);

	[[nodiscard]] static bool IsValidStableId(std::string_view value) noexcept;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::scm
