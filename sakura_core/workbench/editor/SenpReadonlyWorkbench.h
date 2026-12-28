/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include "workbench/editor/EditorCoreService.h"

#include <memory>
#include <utility>

namespace workbench::editor {

//! Composition supplies this exact authorized scope; labels never authorize an owner.
class SenpReadonlyScope final {
public:
	SenpReadonlyScope() = default;
	SenpReadonlyScope(std::string extensionId, std::int64_t generation, std::int64_t workspace, std::int64_t account)
		: m_extensionId(std::move(extensionId)), m_generation(generation), m_workspace(workspace), m_account(account) {}
	[[nodiscard]] const std::string& ExtensionId() const noexcept { return m_extensionId; }
	[[nodiscard]] std::int64_t OwnerGeneration() const noexcept { return m_generation; }
	[[nodiscard]] std::int64_t WorkspaceRevision() const noexcept { return m_workspace; }
	[[nodiscard]] std::int64_t AccountGeneration() const noexcept { return m_account; }
private:
	friend bool operator==(const SenpReadonlyScope&, const SenpReadonlyScope&) = default;
	std::string m_extensionId;
	std::int64_t m_generation{}, m_workspace{}, m_account{};
};
enum class ReadonlyInputSource : std::uint8_t { Senp, Git };
//! A registration is built only after the core input ID has been allocated.
struct SenpReadonlyInput final {
	SenpReadonlyInput(std::string id, SenpReadonlyScope grant, std::wstring resource,
		std::wstring label, ReadonlyInputSource kind = ReadonlyInputSource::Senp)
		: inputId(std::move(id)), scope(std::move(grant)), resourceId(std::move(resource)),
		title(std::move(label)), source(kind) {}
	const std::string inputId;
	const SenpReadonlyScope scope;
	const std::wstring resourceId;
	const std::wstring title;
	//! Git snapshots use their actual git: URI. They have no extension authority.
	const ReadonlyInputSource source;
	[[nodiscard]] bool IsGit() const noexcept { return source == ReadonlyInputSource::Git; }
};
enum class SenpReadonlyStatus : std::uint8_t {
	Succeeded, Reused, NotFound, Invalid, LimitReached, Conflict, Closed, Failed
};
struct SenpReadonlyOpenResult final {
	SenpReadonlyOpenResult(SenpReadonlyStatus value, std::string id = {}) noexcept
		: status(value), m_inputId(std::move(id)) {}
	const SenpReadonlyStatus status;
	[[nodiscard]] const std::string& InputId() const noexcept { return m_inputId; }
	//! A failed bind whose rollback failed still owns the published input.
	[[nodiscard]] SenpReadonlyOpenResult FailedBinding() && noexcept {
		return { SenpReadonlyStatus::Failed, std::move(m_inputId) };
	}
private:
	std::string m_inputId;
};
enum class SenpEditorCommandRoute : std::uint8_t {
	Legacy, Workbench, ReadonlySurface, CloseReadonly, NotApplicable, NoActiveInput
};

//! One UI-thread owner of readonly registrations within the existing EditorCoreService.
//! This is not a second group or active-input model. It never touches a working-copy
//! backend. Opens are inactive until a prepared native surface is bound and selected.
//! Input contents and view state belong to their separately retained native surfaces.
class SenpReadonlyWorkbench final {
public:
	static constexpr std::size_t kMaximumInputs = 16;
	explicit SenpReadonlyWorkbench(EditorCoreService& core);
	~SenpReadonlyWorkbench();
	SenpReadonlyWorkbench(const SenpReadonlyWorkbench&) = delete;
	SenpReadonlyWorkbench& operator=(const SenpReadonlyWorkbench&) = delete;
	[[nodiscard]] SenpReadonlyOpenResult Open(SenpReadonlyScope scope,
		std::wstring resourceId, std::wstring title);
	//! Only composition can supply the already resolved, canonical URI of a Git blob.
	[[nodiscard]] SenpReadonlyOpenResult OpenGit(std::wstring resourceUri, std::wstring title);
	[[nodiscard]] SenpReadonlyStatus Show(std::string_view inputId);
	[[nodiscard]] SenpReadonlyStatus Close(std::string_view inputId);
	//! Revoke only the exact cohort. A failed close retains ownership for an explicit retry.
	[[nodiscard]] SenpReadonlyStatus Revoke(const SenpReadonlyScope& scope);
	[[nodiscard]] SenpReadonlyStatus Shutdown();
	[[nodiscard]] const SenpReadonlyInput* Find(std::string_view inputId) const noexcept;
	[[nodiscard]] std::vector<SenpReadonlyInput> Inputs() const;
	[[nodiscard]] EditorCoreSnapshot Snapshot() const;
	[[nodiscard]] bool IsGitActive() const;
	//! Unknown editor commands fail closed while a readonly input is active.
	[[nodiscard]] SenpEditorCommandRoute Route(std::string_view commandId) const;
private:
	[[nodiscard]] SenpReadonlyOpenResult Register(SenpReadonlyScope scope, std::wstring resourceId,
		std::wstring title, ReadonlyInputSource source, EditorDocumentIdentity identity);
	class Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::editor
