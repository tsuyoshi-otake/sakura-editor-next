/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include "senp/SenpManagementService.h"

namespace senp::test {

//! A fixture may deliberately present a malformed revision. Replacing a
//! complete descriptor leaves any previously published cohort unchanged.
struct ExtensionRevision final {
	const std::optional<std::wstring> id;
	const std::optional<std::wstring> moduleSha256;
	const std::optional<std::wstring> archiveSha256;
	const std::optional<bool> installed;
	const std::optional<bool> builtIn;
	const std::optional<bool> enabled;
	const std::optional<std::wstring> trust;
	const std::optional<std::wstring> invalidCode;
	const std::optional<std::wstring> invalidMessage;
	const std::optional<std::vector<ViewContainerContribution>> containers;
	const std::optional<std::vector<ViewContribution>> views;
	const std::optional<RuntimeContribution> runtime;
};

inline void Revise(ExtensionDescriptor& value, const ExtensionRevision& revision)
{
	value = ExtensionDescriptor({
		.id = revision.id.value_or(value.Id()),
		.displayName = value.DisplayName(),
		.version = value.Version(),
		.publisher = value.Publisher(),
		.description = value.Description(),
		.extensionPath = value.ExtensionPath(),
		.modulePath = value.ModulePath(),
		.moduleSha256 = revision.moduleSha256.value_or(value.ModuleSha256()),
		.archiveSha256 = revision.archiveSha256.value_or(value.ArchiveSha256()),
		.installed = revision.installed.value_or(value.Installed()),
		.builtIn = revision.builtIn.value_or(value.BuiltIn()),
		.enabled = revision.enabled.value_or(value.Enabled()),
		.signedPackage = value.SignedPackage(),
		.contributesIndentDecorations = value.ContributesIndentDecorations(),
		.trust = revision.trust.value_or(value.Trust()),
		.invalidCode = revision.invalidCode.value_or(value.InvalidCode()),
		.invalidMessage = revision.invalidMessage.value_or(value.InvalidMessage()),
		.stateName = value.StateName(),
	}, value.Languages(), value.Grammars(), revision.containers.value_or(value.ViewContainers()),
		revision.views.value_or(value.Views()), revision.runtime.value_or(value.Runtime()));
}

//! A mutable fixture owns its proposed revisions. Components receive a
//! snapshot so a later test edit cannot change the generation being applied.
class PackageCatalog final {
public:
	explicit PackageCatalog(ExtensionDescriptor first) { Add(std::move(first)); }
	void Add(ExtensionDescriptor extension) { m_extensions.push_back(std::move(extension)); }
	[[nodiscard]] ExtensionDescriptor& First() { return m_extensions.at(0); }
	void NextRevision() noexcept { ++m_revision; }
	void ResetRevision() noexcept { m_revision = 0; }
	void Fail() noexcept { m_state = EManagementState::Failed; }
	operator ManagementSnapshot() const { return { m_state, m_revision, m_extensions }; }
private:
	EManagementState m_state{ EManagementState::Ready };
	std::uint64_t m_revision{ 1 };
	std::vector<ExtensionDescriptor> m_extensions;
};

} // namespace senp::test
