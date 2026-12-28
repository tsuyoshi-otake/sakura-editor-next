#include "pch.h"

#include "workbench/activity/ActivityBarEntryProjection.h"
#include "workbench/layout/WorkbenchIds.h"
#include "sakura_rc.h"

#include <array>
#include <optional>
#include <string_view>
#include <utility>

namespace workbench::activity {
namespace {

layout::RegisteredWorkbenchViewContainer Container(std::string id,
	layout::EViewContainerLocation location, std::int32_t order)
{
	return layout::RegisteredWorkbenchViewContainer{ layout::WorkbenchViewContainerDescriptor{
		.id = std::move(id), .title = "Container", .location = location, .order = order } };
}

TEST(ActivityBarEntryProjection, ProjectsTheRequestedSideBarLocation)
{
	const layout::WorkbenchContributionSnapshot snapshot{ 1, {}, {
		Container("sidebar.first", layout::EViewContainerLocation::Sidebar, 10),
		Container("auxiliary.first", layout::EViewContainerLocation::AuxiliaryBar, 0),
		Container("sidebar.second", layout::EViewContainerLocation::Sidebar, 0),
	}, {}, {} };
	const std::array renderable{ std::string_view("sidebar.first"), std::string_view("auxiliary.first"),
		std::string_view("sidebar.second") };
	ActivityBarProjectionOptions options{ .renderableBuiltins = renderable };

	const auto sidebar = ProjectActivityBarEntries(snapshot, options);
	ASSERT_EQ(2U, sidebar.size());
	EXPECT_EQ("sidebar.second", sidebar[0].Id());
	EXPECT_EQ("sidebar.first", sidebar[1].Id());

	const auto auxiliary = ProjectActivityBarEntries(snapshot, options,
		layout::EViewContainerLocation::AuxiliaryBar);
	ASSERT_EQ(1U, auxiliary.size());
	EXPECT_EQ("auxiliary.first", auxiliary[0].Id());

	const auto panel = ProjectActivityBarEntries(snapshot, options,
		layout::EViewContainerLocation::Panel);
	EXPECT_TRUE(panel.empty());
}

TEST(ActivityBarEntryProjection, DefaultPrimaryBarFollowsVSCodeNavigationOrder)
{
	const std::array expected{
		layout::ids::viewContainer::Explorer, layout::ids::viewContainer::Search,
		layout::ids::viewContainer::SourceControl, layout::ids::viewContainer::RunAndDebug,
		layout::ids::viewContainer::Extensions,
	};
	const layout::WorkbenchContributionRegistry registry;
	const ActivityBarProjectionOptions options{ .renderableBuiltins = expected };
	const auto entries = ProjectActivityBarEntries(registry.Snapshot(), options);
	ASSERT_EQ(expected.size(), entries.size());
	for (std::size_t i = 0; i < expected.size(); ++i) EXPECT_EQ(expected[i], entries[i].Id());
}

TEST(ActivityBarEntryProjection, ExtensionContributedContainersSitBelowSourceControl)
{
	// The declared orders are the ones the shipped packages carry, and every one
	// of them is smaller than Explorer's. Read literally they put a package's icon
	// above the editor's own navigation, which is what the reserved band exists to
	// prevent: the package still orders its own icons, but only inside the band.
	// Projects is the exception the host names itself - it is the workspace
	// switcher the editor opens with, so its declared order is honoured literally.
	layout::WorkbenchContributionRegistry registry;
	const std::array containers{
		layout::WorkbenchViewContainerDescriptor{ .id = "sakura.view.projects", .title = "Projects",
			.location = layout::EViewContainerLocation::Sidebar, .order = 5, .icon = "project",
			.supportedLocations = { layout::EViewContainerLocation::Sidebar } },
		layout::WorkbenchViewContainerDescriptor{ .id = "github-pull-requests", .title = "GitHub",
			.location = layout::EViewContainerLocation::Sidebar, .order = 6, .icon = "github",
			.supportedLocations = { layout::EViewContainerLocation::Sidebar } },
		layout::WorkbenchViewContainerDescriptor{ .id = "github-actions", .title = "GitHub Actions",
			.location = layout::EViewContainerLocation::Sidebar, .order = 7,
			.icon = "resources/icons/light/explorer.svg",
			.supportedLocations = { layout::EViewContainerLocation::Sidebar } },
	};
	ASSERT_TRUE(registry.RegisterExtensionContributions(containers, {}));

	const std::array renderable{
		layout::ids::viewContainer::Explorer, layout::ids::viewContainer::Search,
		layout::ids::viewContainer::SourceControl, layout::ids::viewContainer::Extensions,
		std::string_view("sakura.view.projects"), std::string_view("github-pull-requests"),
		std::string_view("github-actions"),
	};
	const ActivityBarProjectionOptions options{ .renderableBuiltins = renderable };

	const auto entries = ProjectActivityBarEntries(registry.Snapshot(), options);
	ASSERT_EQ(7U, entries.size());
	// Declared 5, honoured as 5, so it keeps the seat above Explorer.
	EXPECT_EQ("sakura.view.projects", entries[0].Id());
	EXPECT_EQ(std::string(layout::ids::viewContainer::Explorer), entries[1].Id());
	EXPECT_EQ(std::string(layout::ids::viewContainer::Search), entries[2].Id());
	EXPECT_EQ(std::string(layout::ids::viewContainer::SourceControl), entries[3].Id());
	// Below Source Control, in the relative order the packages asked for.
	EXPECT_EQ("github-pull-requests", entries[4].Id());
	EXPECT_EQ("github-actions", entries[5].Id());
	// Extensions keeps the last seat, so the band never runs past the bar's end.
	EXPECT_EQ(std::string(layout::ids::viewContainer::Extensions), entries[6].Id());
	// A manifest image path reaches the painter verbatim, beside codicon names.
	EXPECT_EQ(L"github", entries[4].Codicon());
	EXPECT_EQ(L"resources/icons/light/explorer.svg", entries[5].Codicon());
}

TEST(ActivityBarEntryProjection, ManifestContainerIconsResolveToACodiconOrABoundedImagePath)
{
	using Registry = layout::WorkbenchContributionRegistry;
	EXPECT_EQ(std::optional<std::string>("github"), Registry::ContainerIconName("$(github)"));
	EXPECT_EQ(std::optional<std::string>("resources/icons/light/explorer.svg"),
		Registry::ContainerIconName("resources/icons/light/explorer.svg"));
	EXPECT_EQ(std::optional<std::string>("media/icon.png"), Registry::ContainerIconName("media/icon.png"));
	// The SENP manifest rule: no traversal, no absolute or drive paths, no
	// URLs, no backslashes, and only the image kinds a manifest may name.
	for (const std::string_view rejected : { "", "$()", "$(a b)", "$(github", "github",
		"/resources/icon.svg", "./icon.svg", "../icon.svg", "resources/../icon.svg",
		"resources//icon.svg", "resources\\icon.svg", "resources/icon.svgz", "C:/icon.svg",
		"https://example.com/icon.svg" }) {
		EXPECT_FALSE(Registry::ContainerIconName(rejected).has_value()) << rejected;
	}
}

TEST(ActivityBarEntryProjection, OnlyTheHostsOwnNavigationEscapesTheBand)
{
	// The exemption is a list the host holds, not a manifest field, so declaring
	// the same order as Projects buys an installed package nothing.
	EXPECT_TRUE(layout::IsFirstPartyNavigationViewContainer("sakura.view.projects"));
	EXPECT_FALSE(layout::IsFirstPartyNavigationViewContainer("github-pull-requests"));
	EXPECT_FALSE(layout::IsFirstPartyNavigationViewContainer("sakura.view.projects.impostor"));

	layout::WorkbenchContributionRegistry registry;
	const std::array containers{
		layout::WorkbenchViewContainerDescriptor{ .id = "impostor", .title = "Impostor",
			.location = layout::EViewContainerLocation::Sidebar, .order = 5, .icon = "project",
			.supportedLocations = { layout::EViewContainerLocation::Sidebar } },
	};
	ASSERT_TRUE(registry.RegisterExtensionContributions(containers, {}));
	const std::array renderable{
		layout::ids::viewContainer::Explorer, std::string_view("impostor"),
	};
	const ActivityBarProjectionOptions options{ .renderableBuiltins = renderable };

	const auto entries = ProjectActivityBarEntries(registry.Snapshot(), options);
	ASSERT_EQ(2U, entries.size());
	EXPECT_EQ(std::string(layout::ids::viewContainer::Explorer), entries[0].Id());
	EXPECT_EQ("impostor", entries[1].Id());
}

TEST(ActivityBarEntryProjection, ANegativeDeclaredOrderCannotEscapeTheExtensionBand)
{
	// -10'000 is the smallest order manifest parsing accepts. It must land on the
	// band floor rather than above Explorer, or the clamp is decoration.
	EXPECT_EQ(layout::kExtensionViewContainerOrderBase, layout::ExtensionViewContainerOrder(-10'000));
	EXPECT_GT(layout::ExtensionViewContainerOrder(-10'000), 40);
	EXPECT_LT(layout::ExtensionViewContainerOrder(10'000), layout::kExtensionsViewContainerOrder);
}

TEST(ActivityBarEntryProjection, OptionsCanSelectTheAuxiliaryLocation)
{
	const layout::WorkbenchContributionSnapshot snapshot{ 1, {}, {
		Container("sidebar", layout::EViewContainerLocation::Sidebar, 0),
		Container("auxiliary", layout::EViewContainerLocation::AuxiliaryBar, 0),
	}, {}, {} };
	const std::array renderable{ std::string_view("sidebar"), std::string_view("auxiliary") };
	ActivityBarProjectionOptions options{
		.renderableBuiltins = renderable,
		.location = layout::EViewContainerLocation::AuxiliaryBar,
	};

	const auto entries = ProjectActivityBarEntries(snapshot, options);
	ASSERT_EQ(1U, entries.size());
	EXPECT_EQ("auxiliary", entries.front().Id());
}

TEST(ActivityBarEntryProjection, LiveLayoutOverridesContributionOrderAndLocation)
{
	const layout::WorkbenchContributionSnapshot snapshot{ 1, {}, {
		Container("projects", layout::EViewContainerLocation::Sidebar, 5),
		Container("explorer", layout::EViewContainerLocation::Sidebar, 10),
		Container("search", layout::EViewContainerLocation::Sidebar, 20),
	}, {}, {} };
	layout::WorkbenchLayoutStateSnapshot layoutState;
	layoutState.EditContainers() = {
		{ "projects", layout::EWorkbenchViewContainerLocation::SideBar, 30 },
		{ "explorer", layout::EWorkbenchViewContainerLocation::AuxiliaryBar, 10 },
		{ "search", layout::EWorkbenchViewContainerLocation::SideBar, 0 },
	};
	const std::array renderable{
		std::string_view("projects"), std::string_view("explorer"), std::string_view("search") };
	ActivityBarProjectionOptions options{
		.renderableBuiltins = renderable,
		.layoutState = &layoutState,
	};

	const auto primary = ProjectActivityBarEntries(snapshot, options);
	ASSERT_EQ(2U, primary.size());
	EXPECT_EQ("search", primary[0].Id());
	EXPECT_EQ("projects", primary[1].Id());
	const auto auxiliary = ProjectActivityBarEntries(snapshot, options,
		layout::EViewContainerLocation::AuxiliaryBar);
	ASSERT_EQ(1U, auxiliary.size());
	EXPECT_EQ("explorer", auxiliary[0].Id());
}

TEST(ActivityBarEntryProjection, ReordersOnlyVisibleViewContainers)
{
	std::vector<ActivityBarEntry> entries{
		{ "projects", L"Projects" },
		{ "hidden", L"Hidden", {}, ActivityBarEntryKind::ViewContainer, true, false },
		{ "explorer", L"Explorer" },
		{ std::string(kAccountsActivityId), L"Accounts", {}, ActivityBarEntryKind::GlobalAction },
	};

	const auto moved = ReorderActivityBarContainers(entries, "projects", 2);
	ASSERT_TRUE(moved.has_value());
	EXPECT_EQ((std::vector<std::string>{ "explorer", "projects" }), *moved);
	EXPECT_FALSE(ReorderActivityBarContainers(entries, "missing", 0).has_value());
}

TEST(ActivityBarEntryProjection, ExtensionsUsesTheStableContainerIdAndCodicon)
{
	const layout::WorkbenchContributionSnapshot snapshot{ 1, {}, {
		Container(std::string(layout::ids::viewContainer::Extensions),
			layout::EViewContainerLocation::Sidebar, 50),
	}, {}, {} };
	const std::array renderable{ layout::ids::viewContainer::Extensions };
	ActivityBarProjectionOptions options{ .renderableBuiltins = renderable };

	const auto entries = ProjectActivityBarEntries(snapshot, options);
	ASSERT_EQ(1U, entries.size());
	EXPECT_EQ(layout::ids::viewContainer::Extensions, entries.front().Id());
	EXPECT_EQ(L"extensions", entries.front().Codicon());
	EXPECT_EQ(STR_WORKBENCH_EXTENSIONS_TITLE,
		ResolveBuiltinActivityTitleResourceId(layout::ids::viewContainer::Extensions));
	EXPECT_EQ(STR_WORKBENCH_DEBUG_TITLE,
		ResolveActivityTitleResourceId(layout::ids::viewContainer::RunAndDebug));
	EXPECT_EQ(STR_WORKBENCH_PROJECTS_TITLE,
		ResolveBuiltinActivityTitleResourceId(layout::ids::viewContainer::Projects));
}

TEST(ActivityBarEntryProjection, ProjectsUsesOneStableContainerEntryAndProjectCodicon)
{
	layout::WorkbenchContributionRegistry registry;
	const std::array containers{ layout::WorkbenchViewContainerDescriptor{
		.id = std::string(layout::ids::viewContainer::Projects),
		.title = "Projects",
		.location = layout::EViewContainerLocation::Sidebar,
		.order = 5,
		.icon = "project",
		.supportedLocations = { layout::EViewContainerLocation::Sidebar,
			layout::EViewContainerLocation::AuxiliaryBar },
	} };
	const std::array views{ layout::WorkbenchViewDescriptor{
		.id = std::string(layout::ids::view::Projects),
		.containerId = std::string(layout::ids::viewContainer::Projects),
		.title = "Projects",
		.order = 10,
		.provider = "sakura.projects",
	} };
	ASSERT_TRUE(registry.RegisterExtensionContributions(containers, views));
	const auto snapshot = registry.Snapshot();
	const std::array renderable{ layout::ids::viewContainer::Projects };
	ActivityBarProjectionOptions options{ .renderableBuiltins = renderable };

	const auto entries = ProjectActivityBarEntries(snapshot, options);
	ASSERT_EQ(1U, entries.size());
	EXPECT_EQ(layout::ids::viewContainer::Projects, entries.front().Id());
	EXPECT_EQ(L"project", entries.front().Codicon());
	EXPECT_EQ(L"Projects", entries.front().Label());
}

TEST(ActivityBarEntryProjection, InjectedResolverLocalizesBuiltinLabelWithoutChangingIdentity)
{
	const layout::WorkbenchContributionSnapshot snapshot{ 1, {}, {
		Container(std::string(layout::ids::viewContainer::Extensions),
			layout::EViewContainerLocation::Sidebar, 50),
	}, {}, {} };
	const std::array renderable{ layout::ids::viewContainer::Extensions };
	const ActivityBarTitleResolver resolver = [](std::string_view id, std::wstring_view fallback) {
		if (id == layout::ids::viewContainer::Extensions) return std::wstring(L"拡張機能");
		return std::wstring(fallback);
	};
	ActivityBarProjectionOptions options{
		.renderableBuiltins = renderable,
		.titleResolver = resolver,
	};

	const auto entries = ProjectActivityBarEntries(snapshot, options);
	ASSERT_EQ(1U, entries.size());
	EXPECT_EQ(layout::ids::viewContainer::Extensions, entries.front().Id());
	EXPECT_EQ(L"拡張機能", entries.front().Label());
	EXPECT_EQ(L"extensions", entries.front().Codicon());
}

TEST(ActivityBarEntryProjection, InjectedResolverLocalizesGlobalActionsWithStableIdsAndCodicons)
{
	const ActivityBarTitleResolver resolver = [](std::string_view id, std::wstring_view fallback) {
		if (id == kAccountsActivityId) return std::wstring(L"アカウント");
		if (id == kManageActivityId) return std::wstring(L"管理");
		return std::wstring(fallback);
	};
	std::vector<ActivityBarEntry> entries;

	AppendGlobalActivityActions(entries, resolver);
	ASSERT_EQ(2U, entries.size());
	EXPECT_EQ(kAccountsActivityId, entries[0].Id());
	EXPECT_EQ(L"アカウント", entries[0].Label());
	EXPECT_EQ(L"account", entries[0].Codicon());
	EXPECT_EQ(ActivityBarEntryKind::GlobalAction, entries[0].Kind());
	EXPECT_EQ(kManageActivityId, entries[1].Id());
	EXPECT_EQ(L"管理", entries[1].Label());
	EXPECT_EQ(L"settings-gear", entries[1].Codicon());
	EXPECT_EQ(ActivityBarEntryKind::GlobalAction, entries[1].Kind());
	EXPECT_EQ(STR_WORKBENCH_ACTIVITY_ACCOUNTS,
		ResolveGlobalActivityTitleResourceId(kAccountsActivityId));
	EXPECT_EQ(STR_WORKBENCH_ACTIVITY_MANAGE,
		ResolveActivityTitleResourceId(kManageActivityId));

	// Reprojection must not duplicate the stable GlobalCompositeBar actions.
	AppendGlobalActivityActions(entries, resolver);
	EXPECT_EQ(2U, entries.size());
}

} // namespace
} // namespace workbench::activity
