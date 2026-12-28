#include "pch.h"

#include "workbench/agent/AgentWorkspacesModel.h"

#include <map>

namespace workbench::agent {
namespace {

worktree::GitWorktreeRecord Record(std::wstring path, std::wstring identity,
	std::string branch = "refs/heads/main")
{
	return { { std::move(path), std::move(identity) }, "0123456789abcdef", std::move(branch) };
}

TEST(AgentWorkspacesModel, RejectsConflictingCurrentRowsWithoutPublishingASelection)
{
	const AgentWorkspacesProjectionResult projection(std::vector<AgentWorktreeRow>{
		{ .identity = L"first", .windowState = EAgentWorktreeWindowState::ThisWindow },
		{ .identity = L"second", .windowState = EAgentWorktreeWindowState::ThisWindow },
	}, L"first");
	EXPECT_EQ(EAgentWorkspacesProjectionStatus::AmbiguousCurrentWorktree, projection.Status());
	EXPECT_TRUE(projection.Rows().empty());
	EXPECT_FALSE(projection.CurrentIndex());
	EXPECT_FALSE(projection.SelectedIndex());
	EXPECT_EQ(nullptr, projection.CurrentRow());
}

TEST(AgentWorkspacesModel, SelectsTheLongestContainingWorktreeForAnOpenedSubdirectory)
{
	const std::vector records{
		Record(L"C:\\repo", L"c:\\repo"),
		Record(L"C:\\repo\\feature", L"c:\\repo\\feature", "refs/heads/feature"),
	};
	const AgentDirectoryIdentityResolver resolver = [](std::wstring_view path) {
		EXPECT_EQ(L"C:\\repo\\feature\\src", path);
		return std::optional(std::wstring(L"c:\\repo\\feature\\src"));
	};

	const auto result = ProjectAgentWorkspaces(records, L"C:\\repo\\feature\\src", {}, resolver);

	ASSERT_TRUE(result.Succeeded());
	ASSERT_EQ(1U, result.CurrentIndex());
	ASSERT_EQ(1U, result.SelectedIndex());
	ASSERT_EQ(2U, result.Rows().size());
	EXPECT_EQ(EAgentWorktreeWindowState::OpenInNewWindow, result.Rows()[0].windowState);
	EXPECT_EQ(EAgentWorktreeWindowState::ThisWindow, result.Rows()[1].windowState);
	EXPECT_EQ(L"feature", result.Rows()[1].name);
	EXPECT_EQ(L"feature", result.Rows()[1].branch);
	EXPECT_EQ(L"0123456", result.Rows()[1].head);
}

TEST(AgentWorkspacesModel, DoesNotTreatACommonTextPrefixAsAContainingWorktree)
{
	const std::vector records{
		Record(L"C:\\repo", L"c:\\repo"),
		Record(L"C:\\repo2", L"c:\\repo2"),
	};
	const AgentDirectoryIdentityResolver resolver = [](std::wstring_view path) {
		if (path == L"C:\\repo2\\src") return std::optional(std::wstring(L"c:\\repo2\\src"));
		return std::optional<std::wstring>{};
	};

	const auto result = ProjectAgentWorkspaces(records, L"C:\\repo2\\src", {}, resolver);

	ASSERT_TRUE(result.Succeeded());
	ASSERT_EQ(1U, result.CurrentIndex());
	EXPECT_EQ(EAgentWorktreeWindowState::OpenInNewWindow, result.Rows()[0].windowState);
	EXPECT_EQ(EAgentWorktreeWindowState::ThisWindow, result.Rows()[1].windowState);
}

TEST(AgentWorkspacesModel, ResolvesAPhysicalAliasWithABoundedFallback)
{
	const std::vector records{
		Record(L"C:\\registered", L"c:\\registered"),
		Record(L"C:\\other", L"c:\\other"),
	};
	std::size_t calls = 0;
	const AgentDirectoryIdentityResolver resolver = [&calls](std::wstring_view path) {
		++calls;
		if (path == L"S:\\src") return std::optional(std::wstring(L"c:\\physical\\repo\\src"));
		if (path == L"C:\\registered") return std::optional(std::wstring(L"c:\\physical\\repo"));
		if (path == L"C:\\other") return std::optional(std::wstring(L"c:\\other"));
		return std::optional<std::wstring>{};
	};

	const auto result = ProjectAgentWorkspaces(records, L"S:\\src", {}, resolver);

	ASSERT_TRUE(result.Succeeded());
	ASSERT_EQ(0U, result.CurrentIndex());
	EXPECT_EQ(3U, calls);
}

TEST(AgentWorkspacesModel, PreservesSelectionAndProjectsDetachedAndSafetyFlags)
{
	auto current = Record(L"C:\\repo", L"c:\\repo");
	const worktree::GitWorktreeRecord selected{
		{ L"C:\\other", L"c:\\other" }, "0123456789abcdef", std::nullopt, std::string{}, std::string{},
	};
	const std::vector records{ current, selected };
	const AgentDirectoryIdentityResolver resolver = [](std::wstring_view) {
		return std::optional(std::wstring(L"c:\\repo"));
	};

	const auto result = ProjectAgentWorkspaces(records, L"C:\\repo", L"c:\\other", resolver);

	ASSERT_TRUE(result.Succeeded());
	ASSERT_EQ(1U, result.SelectedIndex());
	EXPECT_EQ(L"Detached", result.Rows()[1].branch);
	EXPECT_TRUE(result.Rows()[1].detached);
	EXPECT_TRUE(result.Rows()[1].locked);
	EXPECT_TRUE(result.Rows()[1].prunable);
}

TEST(AgentWorkspacesModel, FailsClosedWithoutResolvingAnUnboundedRecordSet)
{
	std::vector<worktree::GitWorktreeRecord> records;
	for (std::size_t index = 0; index < 129; ++index) {
		const auto suffix = std::to_wstring(index);
		records.push_back(Record(L"C:\\worktree" + suffix, L"c:\\worktree" + suffix));
	}
	std::size_t calls = 0;
	const AgentDirectoryIdentityResolver resolver = [&calls](std::wstring_view) {
		++calls;
		return std::optional(std::wstring(L"c:\\missing"));
	};

	const auto result = ProjectAgentWorkspaces(records, L"C:\\missing", {}, resolver);

	EXPECT_EQ(EAgentWorkspacesProjectionStatus::CurrentWorktreeUnavailable, result.Status());
	EXPECT_TRUE(result.Rows().empty());
	EXPECT_EQ(1U, calls);
}

TEST(AgentWorkspacesModel, ReportsEmptyAndInvalidWorkspaceInputsExplicitly)
{
	const std::vector<worktree::GitWorktreeRecord> records;
	EXPECT_EQ(EAgentWorkspacesProjectionStatus::NoWorkspace,
		ProjectAgentWorkspaces(records, L"").Status());
	const AgentDirectoryIdentityResolver failing = [](std::wstring_view) {
		return std::optional<std::wstring>{};
	};
	EXPECT_EQ(EAgentWorkspacesProjectionStatus::InvalidWorkspacePath,
		ProjectAgentWorkspaces(records, L"C:\\missing", {}, failing).Status());
}

} // namespace
} // namespace workbench::agent
