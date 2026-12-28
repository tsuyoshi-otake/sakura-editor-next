/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <sakura/uri/UriIdentity.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace config {

//! The semantic shape of the editor window's current workspace context.
enum class EWorkspaceKind : std::uint8_t {
	Empty,
	Folder,
	Workspace,
};

//! Every context operation reaches one of these terminal outcomes.
enum class EWorkspaceContextOutcome : std::uint8_t {
	Succeeded,
	Failed,
	Conflict,
	NotApplicable,
};

//! A display identifier is caller-provided metadata; URI identity is derived
//! only from uri through UriIdentityService.
struct WorkspaceFolderDescriptor final {
	const platform::uri::Uri uri;
	const std::wstring displayName;
};

//! A generation, revision and immutable workspace identity. Replay entries,
//! events and readers share the same validated folder ordering and display
//! names even when a listener reenters and publishes a new revision.
class WorkspaceContextSnapshot final {
public:
	WorkspaceContextSnapshot() noexcept = default;
	WorkspaceContextSnapshot(std::uint64_t generation, std::uint64_t revision, EWorkspaceKind kind,
		std::optional<platform::uri::Uri> configUri, std::vector<WorkspaceFolderDescriptor> folders,
		std::wstring identity)
		: m_generation(generation), m_revision(revision), m_kind(kind),
		m_content(std::make_shared<const Content>(std::move(configUri), std::move(folders), std::move(identity))) {}

	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] EWorkspaceKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] const std::optional<platform::uri::Uri>& WorkspaceConfigUri() const noexcept { return Data().configUri; }
	[[nodiscard]] const std::vector<WorkspaceFolderDescriptor>& Folders() const noexcept { return Data().folders; }
	//! A canonical structured key, never a display path or a filesystem lookup.
	[[nodiscard]] const std::wstring& IdentityKey() const noexcept { return Data().identity; }

	//! Stamp a prepared context at commit without rebuilding its URI set under the lock.
	[[nodiscard]] WorkspaceContextSnapshot AtRevision(std::uint64_t revision) const noexcept
	{
		auto committed = *this;
		committed.m_revision = revision;
		return committed;
	}

private:
	struct Content final {
		const std::optional<platform::uri::Uri> configUri;
		const std::vector<WorkspaceFolderDescriptor> folders;
		const std::wstring identity;
	};

	[[nodiscard]] const Content& Data() const noexcept
	{
		static const Content empty{};
		return m_content ? *m_content : empty;
	}

	std::uint64_t m_generation{};
	std::uint64_t m_revision{};
	EWorkspaceKind m_kind = EWorkspaceKind::Empty;
	std::shared_ptr<const Content> m_content;
};

//! Common idempotency/CAS fields for a mutation request.
struct WorkspaceContextOperation final {
	const std::string operationId;
	const std::optional<std::uint64_t> expectedRevision;
};

struct SetFolderRequest final {
	const WorkspaceContextOperation operation;
	const platform::uri::Uri folderUri;
	const std::wstring displayName;
};

struct SetWorkspaceRequest final {
	const WorkspaceContextOperation operation;
	const std::optional<platform::uri::Uri> workspaceConfigUri;
	const std::vector<WorkspaceFolderDescriptor> folders;
};

//! One successful state transition, delivered after the service lock is released.
struct WorkspaceContextChange final {
	const std::uint64_t revision = 0;
	const WorkspaceContextSnapshot previous;
	const WorkspaceContextSnapshot current;
};

struct WorkspaceContextResult final {
	const EWorkspaceContextOutcome outcome = EWorkspaceContextOutcome::Failed;
	const std::uint64_t revision = 0;
	const std::string reason;
	const bool replayed = false;
	const WorkspaceContextSnapshot snapshot;
	const std::optional<WorkspaceContextChange> change;
};

using WorkspaceContextListener = std::function<void(const WorkspaceContextChange&)>;

//! Move-only RAII subscription. Listener faults during destruction are contained.
class WorkspaceContextSubscription final {
public:
	WorkspaceContextSubscription() = default;
	explicit WorkspaceContextSubscription(std::function<void()> unsubscribe) : m_unsubscribe(std::move(unsubscribe)) {}
	~WorkspaceContextSubscription() { Reset(); }
	WorkspaceContextSubscription(const WorkspaceContextSubscription&) = delete;
	WorkspaceContextSubscription& operator=(const WorkspaceContextSubscription&) = delete;
	WorkspaceContextSubscription(WorkspaceContextSubscription&& other) noexcept;
	WorkspaceContextSubscription& operator=(WorkspaceContextSubscription&& other) noexcept;

	void Reset() noexcept;
	bool IsActive() const noexcept { return static_cast<bool>(m_unsubscribe); }

private:
	std::function<void()> m_unsubscribe;
};

} // namespace config
