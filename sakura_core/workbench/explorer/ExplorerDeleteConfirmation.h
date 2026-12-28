/*! @file
 * @brief HWND-free wording model for the Explorer delete confirmations,
 * in VS Code's wording.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "workbench/commands/ExplorerCommandIds.h"

#include <optional>
#include <string>
#include <string_view>

namespace workbench::explorer {

//! Localizable words for delete prompts. The model stays independent of native
//! resources; production callers inject the active language's text.
struct ExplorerDeleteConfirmationText final {
	struct Prompt final {
		const std::wstring fileTemplate;
		const std::wstring folderTemplate;
		const std::wstring detail;
		const std::wstring primaryButton;
	};

	const Prompt recycleBin{
		L"Are you sure you want to delete '{0}'?",
		L"Are you sure you want to delete '{0}' and its contents?",
		L"You can restore this file from the Recycle Bin.",
		L"&Move to Recycle Bin",
	};
	const Prompt permanent{
		L"Are you sure you want to permanently delete '{0}'?",
		L"Are you sure you want to permanently delete '{0}' and its contents?",
		L"This action is irreversible!",
		L"&Delete",
	};
	const std::wstring trashFailedInstruction{
		L"Failed to delete using the Recycle Bin. Do you want to permanently delete instead?" };
};

[[nodiscard]] inline std::wstring FormatExplorerDeleteInstruction(
	std::wstring_view format, std::wstring_view resourceName)
{
	std::wstring result(format);
	constexpr std::wstring_view placeholder = L"{0}";
	const auto position = result.find(placeholder);
	if (position != std::wstring::npos) {
		result.replace(position, placeholder.size(), resourceName.data(), resourceName.size());
	}
	return result;
}

//! One modal delete-confirmation prompt.  The projection renders it with
//! `TaskDialogIndirect` as one custom primary button plus Cancel; the model
//! owns only the words and the severity so the dialog code never becomes a
//! second wording authority.
struct ExplorerDeleteConfirmation final {
	const std::wstring instruction;
	const std::wstring detail;
	//! Win32 mnemonic form: upstream's `&&` prefix collapses to one `&`.
	const std::wstring primaryButton;
	//! True renders the warning icon, matching upstream's severity for the
	//! irreversible prompts; the trash prompt has no elevated severity.
	const bool isWarning = false;

	friend bool operator==(const ExplorerDeleteConfirmation&, const ExplorerDeleteConfirmation&) = default;
};

//!
//! @brief Builds the confirmation upstream VS Code shows before deleting one
//! Explorer resource (fileActions.ts `deleteFiles`, single-resource case).
//!
//! - Trash: "Are you sure you want to delete '{name}'?" - a folder appends
//!   " and its contents?" - with the Windows detail "You can restore this
//!   file from the Recycle Bin." and primary button "Move to Recycle Bin".
//! - Permanent: "Are you sure you want to permanently delete '{name}'?" -
//!   same folder variant - as a warning with primary button "Delete".  The
//!   detail is "This action is irreversible!" for files as well as folders:
//!   upstream's file-only "You can restore this file using the Undo
//!   command." presumes an undo capability this product does not have, and
//!   promising it would fake the capability.  Recorded divergence in this
//!   directory's `CLAUDE.md`, together with the omitted
//!   "Do not ask me again" checkbox.
//!
[[nodiscard]] inline ExplorerDeleteConfirmation BuildExplorerDeleteConfirmation(
	std::wstring_view resourceName, bool isDirectory, commands::EExplorerRemoval operation,
	const ExplorerDeleteConfirmationText& text = {})
{
	const bool permanent = operation == commands::EExplorerRemoval::Permanent;
	const auto& prompt = permanent ? text.permanent : text.recycleBin;
	return {
		FormatExplorerDeleteInstruction(isDirectory ? prompt.folderTemplate : prompt.fileTemplate, resourceName),
		prompt.detail,
		prompt.primaryButton,
		permanent,
	};
}

//!
//! @brief Builds the follow-up prompt upstream shows when the Recycle Bin
//! delete itself failed (fileActions.ts `onBinError`): the user may retry as
//! a permanent delete or cancel.
//!
[[nodiscard]] inline ExplorerDeleteConfirmation BuildExplorerTrashFailedConfirmation(
	const ExplorerDeleteConfirmationText& text = {})
{
	return { text.trashFailedInstruction, text.permanent.detail, text.permanent.primaryButton, true };
}

//! A cancelled or failed dialog grants no permission. Only a failed Recycle
//! Bin operation can offer another attempt, always with its own irreversible
//! warning. Preserve the last file-service result and diagnostic for the UI.
template<class ReadText, class Confirm, class Remove>
[[nodiscard]] auto ConfirmAndRemoveExplorerResource(
	std::wstring_view name, bool isDirectory, commands::EExplorerRemoval operation,
	ReadText readText, Confirm confirm, Remove remove) -> std::optional<decltype(remove(operation))>
{
	if (operation != commands::EExplorerRemoval::RecycleBin && operation != commands::EExplorerRemoval::Permanent) {
		return std::nullopt;
	}
	if (!confirm(BuildExplorerDeleteConfirmation(name, isDirectory, operation, readText()))) {
		return std::nullopt;
	}
	auto result = remove(operation);
	if (result.Succeeded() || operation != commands::EExplorerRemoval::RecycleBin) return result;
	if (!confirm(BuildExplorerTrashFailedConfirmation(readText()))) return std::nullopt;
	return remove(commands::EExplorerRemoval::Permanent);
}

} // namespace workbench::explorer
