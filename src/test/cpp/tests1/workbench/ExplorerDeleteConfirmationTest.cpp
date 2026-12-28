/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/explorer/ExplorerDeleteConfirmation.h"

#include <optional>
#include <string>
#include <vector>

//!
//! @brief Wording coverage for the Explorer delete confirmations.
//!
//! `BuildExplorerDeleteConfirmation` must reproduce upstream VS Code's
//! single-resource `deleteFiles` prompts (fileActions.ts): the trash prompt
//! with the Recycle Bin detail and no elevated severity, the permanent
//! prompt as a warning, the folder "and its contents" variant of each, and
//! the bin-failure fallback prompt.  The expected strings below are literal
//! transcriptions of upstream's wording on purpose - the test must not be
//! derived from the same builder it checks.
//!

using workbench::commands::EExplorerRemoval;
using workbench::explorer::BuildExplorerDeleteConfirmation;
using workbench::explorer::BuildExplorerTrashFailedConfirmation;

TEST(ExplorerDeleteConfirmation, TrashFilePromptMatchesUpstreamWording)
{
	const auto confirmation = BuildExplorerDeleteConfirmation(L"notes.txt", false, EExplorerRemoval::RecycleBin);
	EXPECT_EQ(L"Are you sure you want to delete 'notes.txt'?", confirmation.instruction);
	EXPECT_EQ(L"You can restore this file from the Recycle Bin.", confirmation.detail);
	EXPECT_EQ(L"&Move to Recycle Bin", confirmation.primaryButton);
	EXPECT_FALSE(confirmation.isWarning);
}

TEST(ExplorerDeleteConfirmation, TrashFolderPromptAsksAboutContents)
{
	const auto confirmation = BuildExplorerDeleteConfirmation(L"src", true, EExplorerRemoval::RecycleBin);
	EXPECT_EQ(L"Are you sure you want to delete 'src' and its contents?", confirmation.instruction);
	EXPECT_EQ(L"You can restore this file from the Recycle Bin.", confirmation.detail);
	EXPECT_EQ(L"&Move to Recycle Bin", confirmation.primaryButton);
	EXPECT_FALSE(confirmation.isWarning);
}

TEST(ExplorerDeleteConfirmation, PermanentFilePromptIsAnIrreversibleWarning)
{
	const auto confirmation = BuildExplorerDeleteConfirmation(L"notes.txt", false, EExplorerRemoval::Permanent);
	EXPECT_EQ(L"Are you sure you want to permanently delete 'notes.txt'?", confirmation.instruction);
	// Recorded divergence: upstream's file-only "You can restore this file
	// using the Undo command." presumes an undo capability this product does
	// not have, so the irreversible detail covers files too.
	EXPECT_EQ(L"This action is irreversible!", confirmation.detail);
	EXPECT_EQ(L"&Delete", confirmation.primaryButton);
	EXPECT_TRUE(confirmation.isWarning);
}

TEST(ExplorerDeleteConfirmation, PermanentFolderPromptAsksAboutContents)
{
	const auto confirmation = BuildExplorerDeleteConfirmation(L"src", true, EExplorerRemoval::Permanent);
	EXPECT_EQ(L"Are you sure you want to permanently delete 'src' and its contents?",
		confirmation.instruction);
	EXPECT_EQ(L"This action is irreversible!", confirmation.detail);
	EXPECT_EQ(L"&Delete", confirmation.primaryButton);
	EXPECT_TRUE(confirmation.isWarning);
}

TEST(ExplorerDeleteConfirmation, TrashFailureFallsBackToThePermanentPrompt)
{
	const auto confirmation = BuildExplorerTrashFailedConfirmation();
	EXPECT_EQ(L"Failed to delete using the Recycle Bin. Do you want to permanently delete instead?",
		confirmation.instruction);
	EXPECT_EQ(L"This action is irreversible!", confirmation.detail);
	EXPECT_EQ(L"&Delete", confirmation.primaryButton);
	EXPECT_TRUE(confirmation.isWarning);
}

TEST(ExplorerDeleteConfirmation, InjectedLanguageTextIsUsedWithoutChangingTheModelBoundary)
{
	const workbench::explorer::ExplorerDeleteConfirmationText text{
		.recycleBin = { L"Localized file: {0}", L"Localized folder: {0}", L"Localized detail", L"Localized button" },
		.permanent = { L"{0}: localized permanent file", L"{0}: localized permanent folder",
			L"Localized warning", L"Localized delete" },
		.trashFailedInstruction = L"Localized trash failure",
	};
	const auto confirmation = BuildExplorerDeleteConfirmation(L"memo.txt", false, EExplorerRemoval::RecycleBin, text);
	EXPECT_EQ(L"Localized file: memo.txt", confirmation.instruction);
	EXPECT_EQ(L"Localized detail", confirmation.detail);
	EXPECT_EQ(L"Localized button", confirmation.primaryButton);
	EXPECT_FALSE(confirmation.isWarning);
	// User filenames can themselves contain template or printf characters.
	EXPECT_EQ(L"Localized folder: a{0}%s",
		BuildExplorerDeleteConfirmation(L"a{0}%s", true, EExplorerRemoval::RecycleBin, text).instruction);
	EXPECT_EQ(L"memo.txt: localized permanent file",
		BuildExplorerDeleteConfirmation(L"memo.txt", false, EExplorerRemoval::Permanent, text).instruction);
	const auto folder = BuildExplorerDeleteConfirmation(L"folder", true, EExplorerRemoval::Permanent, text);
	EXPECT_EQ(L"folder: localized permanent folder", folder.instruction);
	EXPECT_EQ(L"Localized warning", folder.detail);
	EXPECT_EQ(L"Localized delete", folder.primaryButton);
	EXPECT_TRUE(folder.isWarning);
	const auto failure = BuildExplorerTrashFailedConfirmation(text);
	EXPECT_EQ(L"Localized trash failure", failure.instruction);
	EXPECT_EQ(L"Localized warning", failure.detail);
	EXPECT_EQ(L"Localized delete", failure.primaryButton);
	EXPECT_TRUE(failure.isWarning);
}

TEST(ExplorerDeleteConfirmation, RemovalRequiresSeparateApprovalForEachAttempt)
{
	struct Result final {
		Result(EExplorerRemoval attempted, bool success) noexcept
			: operation(attempted), succeeded(success) {}
		const EExplorerRemoval operation;
		const bool succeeded;
		[[nodiscard]] bool Succeeded() const noexcept { return succeeded; }
	};
	using workbench::explorer::ExplorerDeleteConfirmation;
	std::vector<ExplorerDeleteConfirmation> prompts;
	std::vector<EExplorerRemoval> attempts;
	const auto run = [&](EExplorerRemoval requested, std::size_t approvals, std::optional<EExplorerRemoval> successful) {
		prompts.clear();
		attempts.clear();
		return workbench::explorer::ConfirmAndRemoveExplorerResource(
			L"notes.txt", false, requested,
			[] { return workbench::explorer::ExplorerDeleteConfirmationText{}; },
			[&](const ExplorerDeleteConfirmation& prompt) {
				prompts.push_back(prompt);
				return prompts.size() <= approvals;
			},
			[&](EExplorerRemoval operation) {
				attempts.push_back(operation);
				return Result{ operation, successful == operation };
			});
	};

	using enum EExplorerRemoval;
	EXPECT_FALSE(run(static_cast<EExplorerRemoval>(255), 2, std::nullopt));
	EXPECT_TRUE(prompts.empty());
	EXPECT_TRUE(attempts.empty());

	EXPECT_FALSE(run(Permanent, 0, std::nullopt));
	ASSERT_EQ(1u, prompts.size());
	EXPECT_TRUE(prompts.front().isWarning);
	EXPECT_TRUE(attempts.empty());

	EXPECT_FALSE(run(RecycleBin, 0, std::nullopt));
	ASSERT_EQ(1u, prompts.size());
	EXPECT_FALSE(prompts.front().isWarning);
	EXPECT_TRUE(attempts.empty());

	EXPECT_FALSE(run(RecycleBin, 1, std::nullopt));
	ASSERT_EQ(2u, prompts.size());
	EXPECT_EQ(BuildExplorerTrashFailedConfirmation(), prompts.back());
	ASSERT_EQ(1u, attempts.size());
	EXPECT_EQ(RecycleBin, attempts.front());

	const auto retry = run(RecycleBin, 2, Permanent);
	ASSERT_TRUE(retry);
	EXPECT_TRUE(retry->Succeeded());
	EXPECT_EQ(Permanent, retry->operation);
	ASSERT_EQ(2u, attempts.size());
	EXPECT_EQ(RecycleBin, attempts.front());
	EXPECT_EQ(Permanent, attempts.back());

	const auto retryFailed = run(RecycleBin, 2, std::nullopt);
	ASSERT_TRUE(retryFailed);
	EXPECT_FALSE(retryFailed->Succeeded());
	EXPECT_EQ(Permanent, retryFailed->operation);
	EXPECT_EQ(2u, prompts.size());
	EXPECT_EQ(2u, attempts.size());

	const auto recycled = run(RecycleBin, 2, RecycleBin);
	ASSERT_TRUE(recycled);
	EXPECT_TRUE(recycled->Succeeded());
	EXPECT_EQ(1u, prompts.size());
	EXPECT_EQ(1u, attempts.size());

	const auto failed = run(Permanent, 2, std::nullopt);
	ASSERT_TRUE(failed);
	EXPECT_FALSE(failed->Succeeded());
	EXPECT_EQ(Permanent, failed->operation);
	ASSERT_EQ(1u, prompts.size());
	EXPECT_TRUE(prompts.front().isWarning);
	EXPECT_EQ(1u, attempts.size());
}
