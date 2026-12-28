/*! @file @brief Versioned editor-to-control user-data profile RPC. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <sakura/controlipc/ControlIpcProtocol.h>
#include "platform/controlipc/ControlStorageRpc.h"
#include "platform/profiles/ControlUserDataProfileRegistry.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace platform::controlipc {

//! The one-byte operation discriminator is part of the versioned ProfileRequest payload.
enum class EControlProfileRpcOperation : std::uint8_t {
	Snapshot = 1,
	List = 2,
	Current = 3,
	Resolve = 4,
	CreateNamed = 5,
	CreateTransient = 6,
	Rename = 7,
	Delete = 8,
	AssociateWorkspace = 9,
	AssociateEmptyWindow = 10,
	Import = 11,
	Export = 12,
};

//! Editor command model. Profile and empty-window IDs are opaque values; a workspace is a URI, never a path.
class ControlProfileRpcRequest final {
public:
	ControlProfileRpcRequest() : ControlProfileRpcRequest(EControlProfileRpcOperation::Snapshot) {}
	explicit ControlProfileRpcRequest(EControlProfileRpcOperation operation)
		: ControlProfileRpcRequest(operation, {}) {}
	ControlProfileRpcRequest(EControlProfileRpcOperation operation,
		profiles::ControlUserDataProfileRegistryMutation mutation,
		profiles::UserDataProfileCreateRequest create = {}, profiles::UserDataProfileId profileId = {},
		std::wstring displayName = {}, std::optional<profiles::WorkspaceUri> workspaceUri = {},
		std::optional<profiles::EmptyWindowId> emptyWindowId = {}, std::string document = {})
		: m_operation(operation), m_mutation(std::move(mutation)), m_create(std::move(create)),
		  m_profileId(std::move(profileId)), m_displayName(std::move(displayName)),
		  m_workspaceUri(std::move(workspaceUri)), m_emptyWindowId(std::move(emptyWindowId)),
		  m_document(std::move(document)) {}

	[[nodiscard]] EControlProfileRpcOperation Operation() const noexcept { return m_operation; }
	[[nodiscard]] const profiles::ControlUserDataProfileRegistryMutation& Mutation() const noexcept { return m_mutation; }
	[[nodiscard]] const profiles::UserDataProfileCreateRequest& Create() const noexcept { return m_create; }
	[[nodiscard]] const profiles::UserDataProfileId& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] const std::wstring& DisplayName() const noexcept { return m_displayName; }
	[[nodiscard]] const std::optional<profiles::WorkspaceUri>& Workspace() const noexcept { return m_workspaceUri; }
	[[nodiscard]] const std::optional<profiles::EmptyWindowId>& EmptyWindow() const noexcept { return m_emptyWindowId; }
	[[nodiscard]] const std::string& Document() const noexcept { return m_document; }

	[[nodiscard]] profiles::UserDataProfileResolveRequest Selection() const
	{
		return { m_profileId.empty() ? std::nullopt : std::optional{ m_profileId }, m_workspaceUri, m_emptyWindowId };
	}

private:
	EControlProfileRpcOperation m_operation;
	profiles::ControlUserDataProfileRegistryMutation m_mutation;
	profiles::UserDataProfileCreateRequest m_create;
	profiles::UserDataProfileId m_profileId;
	std::wstring m_displayName;
	std::optional<profiles::WorkspaceUri> m_workspaceUri;
	std::optional<profiles::EmptyWindowId> m_emptyWindowId;
	std::string m_document;
};

//! Terminal command response. snapshotDocument uses the bounded durable profile codec.
class ControlProfileRpcResponse final {
public:
	ControlProfileRpcResponse() : ControlProfileRpcResponse(EControlIpcTerminalStatus::InternalError) {}
	explicit ControlProfileRpcResponse(EControlIpcTerminalStatus terminalStatus)
		: ControlProfileRpcResponse(terminalStatus, {}) {}
	ControlProfileRpcResponse(EControlIpcTerminalStatus terminalStatus,
		profiles::ControlUserDataProfileRegistryResult result, std::string snapshotDocument = {})
		: m_terminalStatus(terminalStatus), m_result(std::move(result)),
		  m_snapshotDocument(std::move(snapshotDocument)) {}

	[[nodiscard]] EControlIpcTerminalStatus TerminalStatus() const noexcept { return m_terminalStatus; }
	[[nodiscard]] const profiles::ControlUserDataProfileRegistryResult& Result() const noexcept { return m_result; }
	[[nodiscard]] const std::string& SnapshotDocument() const noexcept { return m_snapshotDocument; }

private:
	EControlIpcTerminalStatus m_terminalStatus;
	profiles::ControlUserDataProfileRegistryResult m_result;
	std::string m_snapshotDocument;
};

[[nodiscard]] std::optional<std::vector<std::uint8_t>> EncodeControlProfileRpcRequest(const ControlProfileRpcRequest& request);
[[nodiscard]] std::optional<ControlProfileRpcRequest> DecodeControlProfileRpcRequest(std::span<const std::uint8_t> payload);
[[nodiscard]] std::optional<std::vector<std::uint8_t>> EncodeControlProfileRpcResponse(const ControlProfileRpcResponse& response);
[[nodiscard]] std::optional<ControlProfileRpcResponse> DecodeControlProfileRpcResponse(std::span<const std::uint8_t> payload);

//! Synchronous per-connection server state. Every input gets one terminal frame; it owns no pending work.
class CControlProfileRpcSession final {
public:
	CControlProfileRpcSession(ControlStorageRpcSessionIdentity identity,
		std::shared_ptr<profiles::ControlUserDataProfileRegistry> registry) noexcept;
	[[nodiscard]] ControlIpcFrame Process(const ControlIpcFrame& request) noexcept;

private:
	[[nodiscard]] ControlIpcFrame ErrorFor(const ControlIpcFrame& request, EControlIpcTerminalStatus status) const noexcept;
	ControlStorageRpcSessionIdentity m_identity;
	std::shared_ptr<profiles::ControlUserDataProfileRegistry> m_registry;
};

} // namespace platform::controlipc
