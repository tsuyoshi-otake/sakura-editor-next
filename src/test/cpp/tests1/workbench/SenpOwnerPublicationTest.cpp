/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "../senp/TestExtensionPackages.h"
#include "cxx/ResourceHolder.hpp"
#include <gtest/gtest.h>

#include "env/ShareDataTestSuite.hpp"
#include "outline/CDlgFuncList.h"
#include "workbench/SenpOwnerPublication.h"
#include "workbench/SenpViewDeclarations.h"
#include "workbench/SenpExtensionActivation.h"
#include "workbench/SenpWindowExtensions.h"

#include <array>
#include <deque>

namespace workbench {
namespace {
using Clock = std::chrono::steady_clock;

struct TargetState final { int revoked{}; std::function<void()> onRevoke; };
class Target final : public ISenpOwnerProjectionTarget {
public:
	explicit Target(std::shared_ptr<TargetState> state) : m_state(std::move(state)) {}
	bool BeginDocument(std::wstring_view, const senp::effect::OperationContext&) noexcept override { return true; }
	bool PublishDocument(const senp::effect::OperationContext&, senp::effect::PublishDocument) noexcept override { return true; }
	bool FailDocument(const senp::effect::OperationContext&, senp::InvocationStatus) noexcept override { return true; }
	bool CompleteCommand(const senp::effect::OperationContext&, senp::effect::CompleteCommand) noexcept override { return true; }
	bool ReleaseResource(std::wstring_view) noexcept override { return true; }
	void Revoke() noexcept override { ++m_state->revoked; if (m_state->onRevoke) m_state->onRevoke(); }
private:
	std::shared_ptr<TargetState> m_state;
};

class Body final : public viewcontainer::ISenpViewBody {
public:
	explicit Body(viewcontainer::SenpViewBodyHost host) : m_host(std::move(host))
	{
		m_window = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 1, 1,
			m_host.Parent(), nullptr, ::GetModuleHandleW(nullptr), nullptr);
	}
	~Body() override { Close(); }
	cxx::WindowMessage::Handle Window() const noexcept override { return m_window.get(); }
	void Layout(const RECT& bounds, unsigned int) noexcept override
	{
		if (m_window) (void)::SetWindowPos(m_window, nullptr, bounds.left, bounds.top,
			bounds.right - bounds.left, bounds.bottom - bounds.top, SWP_NOACTIVATE | SWP_NOZORDER);
	}
	void SetVisible(bool visible) noexcept override { if (m_window) ::ShowWindow(m_window, visible ? SW_SHOWNA : SW_HIDE); }
	void SetPalette(const theme::ThemePalette&, layout::EViewContainerLocation) noexcept override {}
	bool Focus() noexcept override
	{
		if (!m_window) return false;
		::SetFocus(m_window);
		return ::GetFocus() == m_window;
	}
	bool PreTranslate(MSG&) noexcept override { return false; }
	void Close() noexcept override
	{
		m_host = {};
		m_window.reset(nullptr);
	}
private:
	viewcontainer::SenpViewBodyHost m_host;
	cxx::ResourceHolder<&::DestroyWindow> m_window;
};

class RuntimeLifecycle final {
public:
	int starts{}, stops{}, joins{}, destroyed{};
	bool permitExit{ true };
	//! Off by default: most of these tests want a runtime that admits nothing, so
	//! that a publication's own bookkeeping is what they observe. A test that
	//! needs to read the events themselves opts in.
	bool admitEvents{};
	std::function<void()> onStop;

	void PushEvent(senp::effect::Event event) { m_events.push_back(std::move(event)); }
	[[nodiscard]] const std::vector<senp::effect::Event>& Events() const noexcept { return m_events; }
private:
	std::vector<senp::effect::Event> m_events;
};

class Runtime final : public senp::ISenpEffectRuntime {
public:
	Runtime(senp::EffectRuntimeLaunch launch, std::vector<senp::effect::Effect> activation,
		std::shared_ptr<RuntimeLifecycle> lifecycle = {})
		: m_launch(std::move(launch)), m_activation(std::move(activation)), m_lifecycle(std::move(lifecycle)) {}
	~Runtime() override { if (m_lifecycle) ++m_lifecycle->destroyed; }
	senp::InvocationAdmission Start() override
	{
		if (m_lifecycle) ++m_lifecycle->starts;
		m_state.phase = senp::RuntimePhase::Active;
		auto context = m_launch.context;
		context.operationId = L"activation";
		m_results.push_back({ context, true, senp::InvocationStatus::EffectsReady, {}, std::move(m_activation) });
		return { senp::AdmissionStatus::Accepted, context.operationId };
	}
	senp::InvocationAdmission Submit(senp::effect::OperationContext context, senp::effect::Event event,
		senp::CSenpRuntimeSession::Time) override
	{
		if (!m_lifecycle || !m_lifecycle->admitEvents) return { senp::AdmissionStatus::Busy };
		// An admitted request needs a result, or the owner keeps waiting for one
		// and the next turn is refused rather than merely quiet.
		context.operationId = L"request." + std::to_wstring(++m_sequence);
		m_lifecycle->PushEvent(std::move(event));
		m_results.push_back({ context, false, senp::InvocationStatus::EffectsReady });
		return { senp::AdmissionStatus::Accepted, context.operationId };
	}
	bool Cancel(std::wstring_view) override { return true; }
	void Stop(senp::effect::StopReason) override
	{
		if (m_lifecycle) {
			++m_lifecycle->stops;
			if (m_lifecycle->onStop) m_lifecycle->onStop();
			if (!m_lifecycle->permitExit) return;
		}
		m_state.phase = senp::RuntimePhase::Stopped;
		m_state.workerExited = true;
		m_state.processExitConfirmed = true;
	}
	void Join() override
	{
		if (!m_lifecycle) return;
		++m_lifecycle->joins;
		if (!m_lifecycle->permitExit) throw std::runtime_error("injected join failure");
		m_state.phase = senp::RuntimePhase::Stopped;
		m_state.workerExited = true; m_state.processExitConfirmed = true;
	}
	std::optional<senp::InvocationResult> TakeCompleted() override
	{
		if (m_results.empty()) return {};
		auto result = std::move(m_results.front());
		m_results.pop_front();
		return result;
	}
	senp::EffectRuntimeSnapshot Snapshot() const override { return m_state; }
private:
	senp::EffectRuntimeLaunch m_launch;
	std::vector<senp::effect::Effect> m_activation;
	std::deque<senp::InvocationResult> m_results;
	senp::EffectRuntimeSnapshot m_state;
	std::shared_ptr<RuntimeLifecycle> m_lifecycle;
	std::int64_t m_sequence{};
};

class DeclaredState final {
public:
	[[nodiscard]] const std::optional<senp::ContributionOwnerIdentity>& Owner() const noexcept { return m_owner; }
	void SetOwner(senp::ContributionOwnerIdentity owner) noexcept { m_owner = std::move(owner); }
	void ResetOwner() noexcept { m_owner.reset(); }
	[[nodiscard]] const std::vector<SenpOwnerBoundTree>& Bindings() const noexcept { return m_bindings; }
	void SetBindings(std::vector<SenpOwnerBoundTree> bindings) noexcept { m_bindings = std::move(bindings); }
	void ClearBindings() noexcept { m_bindings.clear(); }
	bool permitCommit{ true };
	int pumped{};
	int cleared{};
private:
	std::optional<senp::ContributionOwnerIdentity> m_owner;
	std::vector<SenpOwnerBoundTree> m_bindings;
};

class DeclaredPublication final : public ISenpDeclaredTreePublication {
public:
	DeclaredPublication(std::shared_ptr<DeclaredState> state,
		senp::CSenpContributionOwners& owners, senp::ContributionOwnerIdentity owner,
		std::vector<SenpOwnerBoundTree> bindings)
		: m_state(std::move(state)), m_owners(owners), m_owner(std::move(owner)),
		m_previous(m_state->Owner()), m_bindings(std::move(bindings)) {}
	bool CanCommit() const noexcept override
	{
		return !m_closed && !m_committed && m_state->permitCommit && m_state->Owner() == m_previous;
	}
	bool Commit() noexcept override
	{
		if (!CanCommit()) return false;
		m_state->SetOwner(std::move(m_owner));
		m_state->SetBindings(std::move(m_bindings));
		m_generation = m_state->Owner()->Generation();
		m_committed = true;
		return true;
	}
	bool Pump() noexcept override
	{
		if (!m_committed || m_closed || !m_state->Owner()
			|| m_state->Owner()->Generation() != m_generation) return false;
		EXPECT_TRUE(m_owners.IsCurrent(*m_state->Owner()));
		++m_state->pumped;
		return true;
	}
	void Close() noexcept override
	{
		if (m_closed) return;
		m_closed = true;
		if (!m_committed || !m_state->Owner() || m_state->Owner()->Generation() != m_generation) return;
		m_state->ResetOwner();
		m_state->ClearBindings();
		++m_state->cleared;
	}
private:
	std::shared_ptr<DeclaredState> m_state;
	senp::CSenpContributionOwners& m_owners;
	senp::ContributionOwnerIdentity m_owner;
	std::optional<senp::ContributionOwnerIdentity> m_previous;
	std::vector<SenpOwnerBoundTree> m_bindings;
	std::int64_t m_generation{};
	bool m_committed{};
	bool m_closed{};
};

// A test changes a package by replacing complete declarations, just as a
// management revision supplies a newly decoded manifest.
void ReplaceRuntimeCommand(senp::RuntimeContribution& runtime, std::size_t index, senp::CommandContribution command)
{
	auto commands = runtime.Commands();
	commands.at(index) = std::move(command);
	runtime = { runtime.SchemaVersion(), runtime.Abi(), runtime.ActivationEvents(), runtime.Capabilities(),
		runtime.Compatible(), std::move(commands), runtime.ViewTitle(), runtime.ViewItemContext() };
}

void ReplaceTitleActions(senp::RuntimeContribution& runtime, std::vector<senp::ViewTitleMenuContribution> actions)
{
	runtime = { runtime.SchemaVersion(), runtime.Abi(), runtime.ActivationEvents(), runtime.Capabilities(),
		runtime.Compatible(), runtime.Commands(), std::move(actions), runtime.ViewItemContext() };
}

void ReplaceItemActions(senp::RuntimeContribution& runtime, std::vector<senp::ViewItemMenuContribution> actions)
{
	runtime = { runtime.SchemaVersion(), runtime.Abi(), runtime.ActivationEvents(), runtime.Capabilities(),
		runtime.Compatible(), runtime.Commands(), runtime.ViewTitle(), std::move(actions) };
}

struct ViewChange final {
	const std::optional<std::wstring> id;
	const std::optional<std::wstring> container;
	const std::optional<std::wstring> title;
	const std::optional<std::wstring> provider;
};

void ChangeView(senp::ViewContribution& view, const ViewChange& change)
{
	view = { change.id.value_or(view.Id()), change.container.value_or(view.ContainerId()),
		change.title.value_or(view.Title()), change.provider.value_or(view.Provider()), view.Order() };
}

void ChangeFirstView(senp::ExtensionDescriptor& extension, const ViewChange& change)
{
	auto views = extension.Views();
	ChangeView(views.front(), change);
	senp::test::Revise(extension, { .views = std::move(views) });
}

void ChangeContainerIcon(senp::ExtensionDescriptor& extension, std::wstring icon)
{
	auto containers = extension.ViewContainers();
	auto& container = containers.front();
	container = { container.Id(), container.Title(), std::move(icon), container.Order() };
	senp::test::Revise(extension, { .containers = std::move(containers) });
}

void RenameView(senp::ExtensionDescriptor& extension, const std::wstring& containerId, const std::wstring& viewId)
{
	auto containers = extension.ViewContainers();
	auto& container = containers.front();
	container = { containerId, container.Title(), container.Icon(), container.Order() };
	auto views = extension.Views();
	for (auto& view : views) ChangeView(view, { .id = viewId, .container = containerId });
	senp::test::Revise(extension, { .containers = std::move(containers), .views = std::move(views) });
}

template<class Change>
void ChangeRuntime(senp::ExtensionDescriptor& extension, Change&& change)
{
	auto runtime = extension.Runtime();
	change(runtime);
	senp::test::Revise(extension, { .runtime = std::move(runtime) });
}

class SenpOwnerPublicationTest : public testing::Test, public env::ShareDataTestSuite {
protected:
	static void SetUpTestSuite() { SetUpShareData(); }
	static void TearDownTestSuite() { TearDownShareData(); }

	void SetUp() override
	{
		m_owner = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480,
			nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, m_owner.get());
	}
	void TearDown() override { m_owner.reset(nullptr); }

	SenpOwnerPublicationOptions Options(std::shared_ptr<TargetState> target) const
	{
		layout::WorkbenchViewContainerDescriptor container{
			"sample.senp", "Sample", layout::EViewContainerLocation::Sidebar, 10, "", false,
			{ layout::EViewContainerLocation::Sidebar },
		};
		layout::WorkbenchViewDescriptor view{
			"sample.projects", container.id, "Projects", 10, true, true, "senp.tree",
		};
		return {
			m_owner, { std::move(container) }, { { std::move(view), { "sample.open" } } },
			std::make_unique<Target>(std::move(target)), [](std::string_view) { return true; },
			[](viewcontainer::SenpViewBodyHost host, std::shared_ptr<tree::SenpTreeProvider>, std::wstring) {
				auto body = std::make_unique<Body>(std::move(host));
				return body->Window() ? std::unique_ptr<viewcontainer::ISenpViewBody>(std::move(body)) : nullptr;
			},
		};
	}

	static senp::EffectRuntimeLaunch Launch()
	{
		return { .hostExecutable = L"host.exe", .modulePath = L"module.wasm",
			.moduleSha256 = std::wstring(64, L'a'), .extensionId = L"sample.extension",
			.context = { .workspaceRevision = 7, .accountGeneration = 9 } };
	}
	static senp::test::PackageCatalog Packages()
	{
		senp::ExtensionDescriptor extension({ .id = L"sample.extension", .modulePath = L"module.wasm",
			.moduleSha256 = std::wstring(64, L'a'), .archiveSha256 = std::wstring(64, L'b'), .enabled = true },
			{}, {}, { { L"sample.senp", L"Sample", L"$(github)", 10 } },
			{ { L"sample.projects", L"sample.senp", L"Projects", L"senp.tree", 10 } },
			{ 2, L"sakura:senp/extension@3.0.0", { L"onView:sample.projects" },
				{}, true, { { L"sample.open", L"Open" } } });
		return senp::test::PackageCatalog(std::move(extension));
	}
	static senp::test::PackageCatalog PackagesWithRefresh()
	{
		auto snapshot = Packages();
		ChangeRuntime(snapshot.First(), [](auto& runtime) {
			runtime.AddCommand({ L"sample.refresh", L"Refresh", L"$(refresh)" });
			ReplaceTitleActions(runtime, { { L"sample.refresh", { L"sample.projects" } } });
		});
		return snapshot;
	}
	static senp::test::PackageCatalog PackagesWithLogs()
	{
		auto snapshot = Packages();
		ChangeRuntime(snapshot.First(), [](auto& runtime) {
			runtime.AddCommand({ L"sample.logs", L"View logs", L"resources/icons/light/logs.svg" });
			ReplaceItemActions(runtime, { { L"sample.logs", {}, { L"job" }, {} } });
		});
		return snapshot;
	}
	//! The pane whose header (control 1) carries the View title; its title
	//! actions are controls 2 onward. A parked page keeps every ViewContainer
	//! directly under the parking parent, and that container's panes below it.
	auto FindPane(const wchar_t* title) const
	{
		auto pane = ::GetWindow(m_owner, GW_CHILD); // the first container, then each of its panes
		for (auto container = pane; container; container = ::GetWindow(container, GW_HWNDNEXT))
			for (pane = ::GetWindow(container, GW_CHILD); pane; pane = ::GetWindow(pane, GW_HWNDNEXT)) {
				wchar_t header[64]{};
				if (::GetWindowTextW(::GetDlgItem(pane, 1), header, 64) && std::wcscmp(header, title) == 0) return pane;
			}
		return pane; // null: no container published that View
	}

	cxx::ResourceHolder<&::DestroyWindow> m_owner;
};

TEST_F(SenpOwnerPublicationTest, WindowPackagesKeepDeclarationsDormantAndRetireBeforeRemovingPages)
{
	layout::WorkbenchContributionRegistry catalog;
	// A removed foreign generation must remain in the allocation history.
	auto foreign = catalog.PrepareOwnerReplacement({ "foreign.extension", 100 }, 0, {}, {});
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Committed, catalog.Commit(std::move(foreign).TakeChange()));
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Committed, catalog.DisposeOwner({ "foreign.extension", 100 }));
	CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	auto target = std::make_shared<TargetState>(); auto runtime = std::make_shared<RuntimeLifecycle>();
	int factories{};
	runtime->onStop = [&] { EXPECT_TRUE(pages.Contains("sample.senp")); EXPECT_GT(target->revoked, 0); };
	CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
		[&](const auto& descriptor, const auto& owner) {
			++factories; EXPECT_EQ(descriptor.Id(), owner.ExtensionId());
			EXPECT_GT(owner.Generation(), 0); EXPECT_EQ(7, owner.WorkspaceRevision()); EXPECT_EQ(9, owner.AccountGeneration());
			return std::make_unique<Target>(target);
		}, [](std::string_view) { return true; },
		[runtime](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, runtime); }, SenpGitHubCliDiagnosticQuery{});
	auto snapshot = Packages();
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	EXPECT_TRUE(pages.Contains("sample.senp")); EXPECT_EQ(101U, catalog.Snapshot().Owners().front().Generation());
	EXPECT_EQ(SenpExtensionActivationState::Dormant, extensions.State(L"sample.extension"));
	ASSERT_TRUE(extensions.Poll(Clock::now())); EXPECT_EQ(0, factories); EXPECT_EQ(0, runtime->starts);
	const auto revision = catalog.Snapshot().Revision();
	ASSERT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"sample.projects", false, Clock::now()));
	EXPECT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"sample.projects", false, Clock::now()));
	ASSERT_TRUE(extensions.Poll(Clock::now()));
	EXPECT_EQ(SenpExtensionActivationState::Active, extensions.State(L"sample.extension"));
	EXPECT_EQ(1, factories); EXPECT_EQ(1, runtime->starts); EXPECT_EQ(revision, catalog.Snapshot().Revision());
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	EXPECT_EQ(1, factories);
	snapshot.NextRevision(); senp::test::Revise(snapshot.First(), { .enabled = false });
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	EXPECT_EQ(1, runtime->stops); EXPECT_EQ(1, target->revoked); EXPECT_FALSE(pages.Contains("sample.senp"));
	ASSERT_TRUE(extensions.Poll(Clock::now())); EXPECT_EQ(1, runtime->destroyed);
	EXPECT_TRUE(catalog.Snapshot().Owners().empty());
	snapshot.NextRevision(); senp::test::Revise(snapshot.First(), { .enabled = true });
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	EXPECT_EQ(102U, catalog.Snapshot().Owners().front().Generation()); EXPECT_EQ(1, factories);
	EXPECT_EQ(SenpExtensionActivationState::Dormant, extensions.State(L"sample.extension"));
	EXPECT_TRUE(extensions.Close()); EXPECT_FALSE(pages.Contains("sample.senp"));
	EXPECT_EQ(SenpWindowExtensionsStatus::Stopped, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	EXPECT_FALSE(extensions.Poll(Clock::now())); pages.Close();
}

TEST_F(SenpOwnerPublicationTest, WindowPackagesCarryAnImagePathContainerIconVerbatim)
{
	// Upstream packages name their container icon by a package-relative image
	// path. The catalog keeps it verbatim for the Activity Bar's compiled-in
	// vocabulary; an unbounded path is refused before any declaration exists.
	const auto run = [&](std::wstring icon, std::string& published) {
		layout::WorkbenchContributionRegistry catalog;
		CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
		EXPECT_TRUE(pages.Create(m_owner));
		auto target = std::make_shared<TargetState>();
		CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
			[&](const auto&, const auto&) { return std::make_unique<Target>(target); },
			[](std::string_view) { return true; },
			[](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}); }, SenpGitHubCliDiagnosticQuery{});
		auto snapshot = Packages();
		ChangeContainerIcon(snapshot.First(), std::move(icon));
		const auto status = extensions.Synchronize(snapshot, 7, 9, Clock::now());
		for (const auto& registered : catalog.Snapshot().ViewContainers()) {
			if (registered.Descriptor().id == "sample.senp") published = registered.Descriptor().icon;
		}
		EXPECT_TRUE(extensions.Close()); pages.Close();
		return status;
	};
	std::string published;
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, run(L"resources/icons/light/explorer.svg", published));
	EXPECT_EQ("resources/icons/light/explorer.svg", published);
	published.clear();
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, run(L"$(github)", published));
	EXPECT_EQ("github", published);
	published.clear();
	// An unbounded path excludes this one package rather than failing the
	// window: the snapshot still applies and records the reason (#352).
	EXPECT_EQ(SenpWindowExtensionsStatus::Synchronized, run(L"../explorer.svg", published));
	EXPECT_TRUE(published.empty());
}

TEST_F(SenpOwnerPublicationTest, WindowPackagesCarryAnImagePathContainerIconVerbatim_ExcludedRow)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	auto target = std::make_shared<TargetState>();
	CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
		[&](const auto&, const auto&) { return std::make_unique<Target>(target); },
		[](std::string_view) { return true; },
		[](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}); }, SenpGitHubCliDiagnosticQuery{});
	auto snapshot = Packages();
	ChangeContainerIcon(snapshot.First(), L"../explorer.svg");
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	const auto exclusion = extensions.Exclusion(L"sample.extension");
	ASSERT_TRUE(exclusion.has_value());
	EXPECT_EQ(SenpWindowExtensionExclusionKind::Unsupported, exclusion->Kind());
	EXPECT_EQ(L"icon", exclusion->Reason());
	EXPECT_FALSE(extensions.Exclusion(L"other.extension").has_value());
	EXPECT_TRUE(extensions.Close()); pages.Close();
}

TEST_F(SenpOwnerPublicationTest, ViewTitleActionsReachOnlyTheBoundRuntime)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	auto target = std::make_shared<TargetState>(); auto runtime = std::make_shared<RuntimeLifecycle>();
	runtime->admitEvents = true;
	CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
		[target](const auto&, const auto&) { return std::make_unique<Target>(target); },
		[](std::string_view) { return true; },
		[runtime](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, runtime); }, SenpGitHubCliDiagnosticQuery{});
	auto snapshot = PackagesWithRefresh();
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	const auto pane = FindPane(L"Projects");
	ASSERT_NE(nullptr, pane);
	const auto refresh = ::GetDlgItem(pane, 2);
	ASSERT_NE(nullptr, refresh);
	// Mount the page in a visible host, so a refused click below is refused for
	// want of a binding rather than because the pane is not on screen.
	const auto host = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
		0, 0, 320, 400, m_owner, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	ASSERT_NE(nullptr, host);
	ASSERT_TRUE(pages.Attach("sample.senp", { "test.host", layout::EViewContainerLocation::Sidebar,
		reinterpret_cast<viewcontainer::ViewContainerNativeHandle>(host) }).Succeeded());
	const RECT bounds{ 0, 0, 320, 400 };
	pages.LayoutPageProjection("sample.senp", bounds, bounds, 96);
	pages.SetPageVisible("sample.senp", true);
	const auto invoked = [&] {
		return std::ranges::count_if(runtime->Events(), [](const auto& event) {
			const auto* command = std::get_if<senp::effect::CommandInvoked>(&event);
			return command && command->commandId == L"sample.refresh" && command->arguments.empty();
		});
	};
	// BM_CLICK runs the control's own mouse loop, which needs the button on a
	// visible desktop; every window this fixture raises stays hidden. Send what
	// the button itself would send instead, and address it by the control's own
	// ID, which is the only part of the notification the pane reads.
	const auto click = [&] {
		::SendMessageW(pane, WM_COMMAND, MAKEWPARAM(::GetDlgCtrlID(refresh), BN_CLICKED), 0);
		(void)extensions.Poll(Clock::now());
	};
	// SENP activates on `onView:` alone: a click with no bound runtime neither
	// starts the extension nor queues the command for a later one.
	click();
	EXPECT_EQ(0, runtime->starts); EXPECT_EQ(0, invoked());
	EXPECT_EQ(SenpExtensionActivationState::Dormant, extensions.State(L"sample.extension"));
	ASSERT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"sample.projects", false, Clock::now()));
	ASSERT_TRUE(extensions.Poll(Clock::now()));
	ASSERT_EQ(SenpExtensionActivationState::Active, extensions.State(L"sample.extension"));
	EXPECT_EQ(0, invoked());
	click();
	EXPECT_EQ(1, invoked());
	// The title bar is part of the declaration; changing it is a structural edit.
	// The conflict excludes this package's update but retains its live cohort and
	// still applies the rest of the snapshot (#352).
	const auto revision = catalog.Snapshot().Revision();
	snapshot.NextRevision(); ChangeRuntime(snapshot.First(), [](auto& runtime) { ReplaceTitleActions(runtime, {}); });
	EXPECT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	const auto conflict = extensions.Exclusion(L"sample.extension");
	ASSERT_TRUE(conflict.has_value());
	EXPECT_EQ(SenpWindowExtensionExclusionKind::Conflict, conflict->Kind());
	EXPECT_EQ(revision, catalog.Snapshot().Revision()); EXPECT_EQ(0, runtime->stops);
	EXPECT_EQ(SenpExtensionActivationState::Active, extensions.State(L"sample.extension"));
	EXPECT_TRUE(extensions.Close()); pages.Close(); ::DestroyWindow(host);
	EXPECT_EQ(1, invoked());
}

TEST_F(SenpOwnerPublicationTest, ViewTitleActionsTheNativeTitleBarCannotShowAreRefused)
{
	const auto run = [&](const auto& mutate) {
		layout::WorkbenchContributionRegistry catalog;
		CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
		EXPECT_TRUE(pages.Create(m_owner));
		auto target = std::make_shared<TargetState>();
		CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
			[&](const auto&, const auto&) { return std::make_unique<Target>(target); },
			[](std::string_view) { return true; },
			[](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}); }, SenpGitHubCliDiagnosticQuery{});
		auto snapshot = PackagesWithRefresh();
		ChangeRuntime(snapshot.First(), mutate);
		// One package this window cannot compose is excluded, never the window.
		const auto status = extensions.Synchronize(snapshot, 7, 9, Clock::now());
		EXPECT_FALSE(pages.Contains("sample.senp") && status != SenpWindowExtensionsStatus::Synchronized);
		const auto exclusion = extensions.Exclusion(L"sample.extension");
		EXPECT_TRUE(extensions.Close()); pages.Close();
		return std::pair{ status, exclusion };
	};
	const auto composed = std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional<SenpWindowExtensionExclusion>{} };
	EXPECT_EQ(composed, run([](auto&) {}));
	// A manifest ThemeIcon may be upper case; no bundled codicon is.
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Unsupported, L"icon" }) }),
		run([](auto& runtime) {
			ReplaceRuntimeCommand(runtime, 1, senp::CommandContribution(L"sample.refresh", L"Refresh", L"$(Refresh)"));
		}));
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Invalid, L"menu" }) }),
		run([](auto& runtime) {
			ReplaceTitleActions(runtime, { senp::ViewTitleMenuContribution(L"sample.refresh", { L"sample.other" }) });
		}));
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Invalid, L"menu" }) }),
		run([](auto& runtime) {
			ReplaceTitleActions(runtime, { senp::ViewTitleMenuContribution(L"sample.missing", { L"sample.projects" }) });
		}));
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Invalid, L"menu" }) }),
		run([](auto& runtime) {
			runtime.AddViewTitle({ L"sample.refresh", { L"sample.projects" } });
		}));
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Unsupported, L"actions" }) }),
		run([](auto& runtime) {
			for (int i = 0; i != 8; ++i) {
				const auto id = L"sample.extra" + std::to_wstring(i);
				runtime.AddCommand({ id, L"Extra", L"$(refresh)" });
				runtime.AddViewTitle({ id, { L"sample.projects" } });
			}
		}));
}

TEST_F(SenpOwnerPublicationTest, InlineItemActionsDrawOnlyBundledIconsAndAreNotAStructuralField)
{
	const auto run = [&](const auto& mutate) {
		layout::WorkbenchContributionRegistry catalog;
		CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
		EXPECT_TRUE(pages.Create(m_owner));
		auto target = std::make_shared<TargetState>();
		CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
			[&](const auto&, const auto&) { return std::make_unique<Target>(target); },
			[](std::string_view) { return true; },
			[](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}); }, SenpGitHubCliDiagnosticQuery{});
		auto snapshot = PackagesWithLogs();
		ChangeRuntime(snapshot.First(), mutate);
		const auto status = extensions.Synchronize(snapshot, 7, 9, Clock::now());
		EXPECT_FALSE(pages.Contains("sample.senp") && status != SenpWindowExtensionsStatus::Synchronized);
		const auto exclusion = extensions.Exclusion(L"sample.extension");
		// Row actions belong to each runtime generation, so a changed set is not
		// a structural edit of the declaration the way a title action is.
		if (status == SenpWindowExtensionsStatus::Synchronized && !exclusion) {
			snapshot.NextRevision();
			ChangeRuntime(snapshot.First(), [](auto& runtime) {
				ReplaceItemActions(runtime, { { L"sample.logs", {}, { L"completed" }, {} } });
			});
			EXPECT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
		}
		EXPECT_TRUE(extensions.Close()); pages.Close();
		return std::pair{ status, exclusion };
	};
	const auto composed = std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional<SenpWindowExtensionExclusion>{} };
	EXPECT_EQ(composed, run([](auto&) {}));
	EXPECT_EQ(composed, run([](auto& runtime) {
		ReplaceRuntimeCommand(runtime, 1, senp::CommandContribution(L"sample.logs", L"View logs", L"$(output)"));
	}));
	// A ThemeIcon that is not a lower-case bundled codicon cannot draw.
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Unsupported, L"icon" }) }),
		run([](auto& runtime) {
			ReplaceRuntimeCommand(runtime, 1, senp::CommandContribution(L"sample.logs", L"View logs", L"$(Output)"));
		}));
	// A package image path draws only when it names a compiled-in icon.
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Unsupported, L"icon" }) }),
		run([](auto& runtime) {
			ReplaceRuntimeCommand(runtime, 1, senp::CommandContribution(L"sample.logs", L"View logs", L"resources/unknown.svg"));
		}));
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Invalid, L"menu" }) }),
		run([](auto& runtime) {
			ReplaceItemActions(runtime, { senp::ViewItemMenuContribution(L"sample.logs", { L"sample.other" }, { L"job" }, {}) });
		}));
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Invalid, L"menu" }) }),
		run([](auto& runtime) {
			ReplaceItemActions(runtime, { senp::ViewItemMenuContribution(L"sample.missing", {}, { L"job" }, {}) });
		}));
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Invalid, L"menu" }) }),
		run([](auto& runtime) {
			runtime.AddViewItemContext({ L"sample.logs", { L"sample.projects" }, { L"step" }, {} });
		}));
	EXPECT_EQ((std::pair{ SenpWindowExtensionsStatus::Synchronized,
		std::optional(SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Unsupported, L"actions" }) }),
		run([](auto& runtime) {
			for (int i = 0; i != 8; ++i) {
				const auto id = L"sample.act" + std::to_wstring(i);
				runtime.AddCommand({ id, L"Act", L"$(output)" });
				runtime.AddViewItemContext({ id, { L"sample.projects" }, {}, { L"job" } });
			}
		}));
}

TEST(SenpWindowExtensionsGeneration, CatalogSuggestionIsNonReservingAndExhaustsAtProtocolLimit)
{
	layout::WorkbenchContributionRegistry catalog;
	EXPECT_EQ(1U, catalog.NextOwnerGeneration()); EXPECT_EQ(1U, catalog.NextOwnerGeneration());
	auto candidate = catalog.PrepareOwnerReplacement({ "last.extension", INT64_MAX }, 0, {}, {});
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Prepared, candidate.status);
	EXPECT_EQ(1U, catalog.NextOwnerGeneration());
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Committed, catalog.Commit(std::move(candidate).TakeChange()));
	EXPECT_EQ(0U, catalog.NextOwnerGeneration());
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Committed, catalog.DisposeOwner({ "last.extension", INT64_MAX }));
	EXPECT_EQ(0U, catalog.NextOwnerGeneration());
}

TEST_F(SenpOwnerPublicationTest, WindowPackageConflictsPreserveLiveRuntimeAndRollbackNewDeclarations)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	auto target = std::make_shared<TargetState>(); auto runtime = std::make_shared<RuntimeLifecycle>();
	CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
		[target](const auto&, const auto&) { return std::make_unique<Target>(target); },
		[](std::string_view) { return true; },
		[runtime](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, runtime); }, SenpGitHubCliDiagnosticQuery{});
	auto snapshot = Packages();
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	ASSERT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"sample.projects", false, Clock::now()));
	ASSERT_TRUE(extensions.Poll(Clock::now()));
	const auto revision = catalog.Snapshot().Revision();
	snapshot.NextRevision(); ChangeFirstView(snapshot.First(), { .title = L"Changed" });
	// A structural update conflicts: the old cohort stays live, the update is
	// excluded with a reason, and the snapshot still applies (#352).
	EXPECT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	EXPECT_EQ(revision, catalog.Snapshot().Revision()); EXPECT_EQ(0, runtime->stops);
	EXPECT_EQ(SenpExtensionActivationState::Active, extensions.State(L"sample.extension"));
	const auto conflict = extensions.Exclusion(L"sample.extension");
	ASSERT_TRUE(conflict.has_value());
	EXPECT_EQ(SenpWindowExtensionExclusionKind::Conflict, conflict->Kind());
	ChangeFirstView(snapshot.First(), { .title = L"Projects" });
	ChangeFirstView(snapshot.First(), { .provider = L"unknown.provider" });
	// An unsupported package is excluded per package; its old cohort is not
	// retained (only a structural conflict is), while the window still applies
	// the snapshot for every other package.
	snapshot.NextRevision();
	EXPECT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	const auto unsupported = extensions.Exclusion(L"sample.extension");
	ASSERT_TRUE(unsupported.has_value());
	EXPECT_EQ(SenpWindowExtensionExclusionKind::Unsupported, unsupported->Kind());
	EXPECT_EQ(L"provider", unsupported->Reason());
	EXPECT_EQ(1, runtime->stops); EXPECT_EQ(1, target->revoked);
	EXPECT_FALSE(pages.Contains("sample.senp"));
	EXPECT_FALSE(extensions.State(L"sample.extension").has_value());
	ChangeFirstView(snapshot.First(), { .provider = L"senp.tree" });
	snapshot.NextRevision();
	EXPECT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	EXPECT_FALSE(extensions.Exclusion(L"sample.extension").has_value());
	EXPECT_TRUE(pages.Contains("sample.senp"));
	EXPECT_EQ(SenpExtensionActivationState::Dormant, extensions.State(L"sample.extension"));
	auto added = snapshot.First(); senp::test::Revise(added, { .id = L"added.extension" });
	RenameView(added, L"added.container", L"added.view");
	snapshot.Add(added);
	// Ordered after the successful new cohort: page collision exercises
	// per-package rollback of a refused registration.
	auto rejected = added; senp::test::Revise(rejected, { .id = L"zzz.extension" });
	RenameView(rejected, L"reserved.page", L"rejected.view");
	snapshot.Add(rejected);
	snapshot.NextRevision();
	ASSERT_TRUE(pages.RegisterContributedPages({ { "reserved.page", { layout::EViewContainerLocation::Sidebar },
		[]() -> std::unique_ptr<viewcontainer::IViewContainerPage> { return {}; } } }).Succeeded());
	EXPECT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	const auto registration = extensions.Exclusion(L"zzz.extension");
	ASSERT_TRUE(registration.has_value());
	EXPECT_EQ(L"registration", registration->Reason());
	EXPECT_TRUE(pages.Contains("added.container")); EXPECT_TRUE(pages.Contains("reserved.page"));
	EXPECT_FALSE(pages.Contains("zzz.extension")); EXPECT_TRUE(pages.Contains("sample.senp"));
	EXPECT_EQ(2U, catalog.Snapshot().Owners().size());
	EXPECT_EQ(1, runtime->stops); EXPECT_EQ(1, runtime->starts);
	ASSERT_TRUE(extensions.Poll(Clock::now()));
	EXPECT_EQ(SenpExtensionActivationState::Dormant, extensions.State(L"sample.extension"));
	EXPECT_TRUE(extensions.Close()); EXPECT_TRUE(pages.Contains("reserved.page")); pages.Close();
}

TEST_F(SenpOwnerPublicationTest, OneUnsupportedPackageNeverStopsTheWindow)
{
	// A second enabled package that this window cannot compose: each mutator
	// stands for a real defect class, and each must exclude only itself (#352).
	const auto cases = std::to_array<std::pair<std::function<void(senp::ExtensionDescriptor&)>,
		SenpWindowExtensionExclusion>>({
		{ [](auto& extension) { const auto& value = extension.Runtime();
			senp::test::Revise(extension, { .runtime = senp::RuntimeContribution{ value.SchemaVersion(), value.Abi(), value.ActivationEvents(), value.Capabilities(),
				false, value.Commands(), value.ViewTitle(), value.ViewItemContext() } }); },
			{ SenpWindowExtensionExclusionKind::Incompatible, L"runtime" } },
		{ [](auto& extension) { ChangeFirstView(extension, { .provider = L"unknown.provider" }); },
			{ SenpWindowExtensionExclusionKind::Unsupported, L"provider" } },
		{ [](auto& extension) {
			ChangeRuntime(extension, [](auto& declaration) {
				for (int i = 0; i != 9; ++i) {
					const auto id = L"dev.act" + std::to_wstring(i);
					declaration.AddCommand({ id, L"Act", L"$(add)" });
					declaration.AddViewTitle({ id, { L"dev.view" } });
				}
			}); },
			{ SenpWindowExtensionExclusionKind::Unsupported, L"actions" } },
		{ [](auto& extension) {
			ChangeRuntime(extension, [](auto& declaration) {
				declaration.AddCommand({ L"dev.refresh", L"Refresh", L"$(Refresh)" });
				declaration.AddViewTitle({ L"dev.refresh", { L"dev.view" } });
			}); },
			{ SenpWindowExtensionExclusionKind::Unsupported, L"icon" } },
		{ [](auto& extension) { ChangeFirstView(extension, { .container = L"foreign.container" }); },
			{ SenpWindowExtensionExclusionKind::Unsupported, L"container" } },
		{ [](auto& extension) { ChangeFirstView(extension, { .id = L"sample.projects" }); },
			{ SenpWindowExtensionExclusionKind::Conflict, L"registration" } },
	});
	for (const auto& [mutate, expected] : cases) {
		layout::WorkbenchContributionRegistry catalog;
		CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
		ASSERT_TRUE(pages.Create(m_owner));
		auto target = std::make_shared<TargetState>(); auto runtime = std::make_shared<RuntimeLifecycle>();
		std::vector<std::wstring> factories;
		CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
			[&](const auto& descriptor, const auto&) {
				factories.push_back(descriptor.Id());
				return std::make_unique<Target>(target);
			},
			[](std::string_view) { return true; },
			[runtime](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, runtime); }, SenpGitHubCliDiagnosticQuery{});
		auto snapshot = Packages();
		auto dev = snapshot.First();
		senp::test::Revise(dev, { .id = L"dev.extension" });
		RenameView(dev, L"dev.container", L"dev.view");
		senp::test::Revise(dev, { .runtime = senp::RuntimeContribution{ 2, dev.Runtime().Abi(), { L"onView:dev.view" }, {}, true, dev.Runtime().Commands(),
		dev.Runtime().ViewTitle(), dev.Runtime().ViewItemContext() } });
		mutate(dev);
		snapshot.Add(std::move(dev));
		ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
		// The good package composes and activates; the excluded one is neither
		// registered nor ever offered to the activation/authority path.
		EXPECT_TRUE(pages.Contains("sample.senp"));
		EXPECT_EQ(SenpExtensionActivationState::Dormant, extensions.State(L"sample.extension"));
		EXPECT_FALSE(extensions.State(L"dev.extension").has_value());
		EXPECT_EQ(SenpExtensionActivationState::Unsupported,
			extensions.RequestView(L"dev.view", false, Clock::now()));
		EXPECT_EQ(SenpExtensionActivationState::Preparing,
			extensions.RequestView(L"sample.projects", false, Clock::now()));
		ASSERT_TRUE(extensions.Poll(Clock::now()));
		EXPECT_EQ(SenpExtensionActivationState::Active, extensions.State(L"sample.extension"));
		EXPECT_EQ(std::vector<std::wstring>{ L"sample.extension" }, factories);
		EXPECT_EQ(1, runtime->starts);
		const auto exclusion = extensions.Exclusion(L"dev.extension");
		ASSERT_TRUE(exclusion.has_value());
		EXPECT_EQ(expected, *exclusion);
		EXPECT_TRUE(extensions.Close()); pages.Close();
	}
}

TEST_F(SenpOwnerPublicationTest, AStructuralConflictRetainsItsCohortWhileOthersApply)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	auto target = std::make_shared<TargetState>(); auto runtime = std::make_shared<RuntimeLifecycle>();
	CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
		[target](const auto&, const auto&) { return std::make_unique<Target>(target); },
		[](std::string_view) { return true; },
		[runtime](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, runtime); }, SenpGitHubCliDiagnosticQuery{});
	auto snapshot = Packages();
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	ASSERT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"sample.projects", false, Clock::now()));
	ASSERT_TRUE(extensions.Poll(Clock::now()));
	ASSERT_EQ(SenpExtensionActivationState::Active, extensions.State(L"sample.extension"));
	const auto owners0 = catalog.Snapshot().Owners();
	const auto found0 = std::ranges::find(owners0, "sample.extension", &layout::WorkbenchContributionOwner::Id);
	ASSERT_NE(owners0.end(), found0);
	const auto owner = found0->Generation();

	// The same snapshot both conflicts on one package and adds another: the
	// conflict keeps its previous cohort and reports itself, while the new
	// package registers and can activate (#352).
	snapshot.NextRevision();
	ChangeFirstView(snapshot.First(), { .title = L"Changed" });
	auto added = Packages().First();
	senp::test::Revise(added, { .id = L"added.extension" });
	RenameView(added, L"added.container", L"added.view");
	senp::test::Revise(added, { .runtime = senp::RuntimeContribution{ 2, added.Runtime().Abi(), { L"onView:added.view" }, {}, true, added.Runtime().Commands(),
		added.Runtime().ViewTitle(), added.Runtime().ViewItemContext() } });
	snapshot.Add(added);
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	const auto conflict = extensions.Exclusion(L"sample.extension");
	ASSERT_TRUE(conflict.has_value());
	EXPECT_EQ(SenpWindowExtensionExclusionKind::Conflict, conflict->Kind());
	const auto owners1 = catalog.Snapshot().Owners();
	const auto found1 = std::ranges::find(owners1, "sample.extension", &layout::WorkbenchContributionOwner::Id);
	ASSERT_NE(owners1.end(), found1);
	EXPECT_EQ(owner, found1->Generation());
	EXPECT_EQ(0, runtime->stops);
	EXPECT_EQ(SenpExtensionActivationState::Active, extensions.State(L"sample.extension"));
	EXPECT_TRUE(pages.Contains("added.container"));
	EXPECT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"added.view", false, Clock::now()));
	ASSERT_TRUE(extensions.Poll(Clock::now()));
	EXPECT_EQ(2, runtime->starts);
	EXPECT_TRUE(extensions.Close()); pages.Close();
}

TEST_F(SenpOwnerPublicationTest, ARefusedLivePackageLosesItsRuntimeBeforeItsDeclaration)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	auto target = std::make_shared<TargetState>(); auto runtime = std::make_shared<RuntimeLifecycle>();
	CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
		[target](const auto&, const auto&) { return std::make_unique<Target>(target); },
		[](std::string_view) { return true; },
		[runtime](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, runtime); }, SenpGitHubCliDiagnosticQuery{});
	auto snapshot = Packages();
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	ASSERT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"sample.projects", false, Clock::now()));
	ASSERT_TRUE(extensions.Poll(Clock::now()));
	ASSERT_EQ(SenpExtensionActivationState::Active, extensions.State(L"sample.extension"));
	// The declaration's native ViewContainer windows are parked children; they
	// exist exactly as long as the declaration does.
	const auto parked = [&] {
		int count = 0;
		for (auto child = ::GetWindow(pages.ParkingParent(), GW_CHILD); child != nullptr;
			child = ::GetWindow(child, GW_HWNDNEXT)) ++count;
		return count;
	};
	const int live = parked();
	ASSERT_LT(0, live);
	// Once the package's catalog owner is no longer current, its unchanged
	// declaration cannot re-register: Register refuses it with Conflict.
	const auto owners = catalog.Snapshot().Owners();
	const auto current = std::ranges::find(owners, "sample.extension", &layout::WorkbenchContributionOwner::Id);
	ASSERT_NE(owners.end(), current);
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Committed, catalog.DisposeOwner(*current));
	int parkedAtRevoke = -1;
	target->onRevoke = [&] { parkedAtRevoke = parked(); };
	snapshot.NextRevision();
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	const auto exclusion = extensions.Exclusion(L"sample.extension");
	ASSERT_TRUE(exclusion.has_value());
	EXPECT_EQ((SenpWindowExtensionExclusion{ SenpWindowExtensionExclusionKind::Conflict, L"registration" }), *exclusion);
	EXPECT_EQ(1, runtime->stops); EXPECT_EQ(1, target->revoked);
	// The window stops a runtime before it removes that runtime's declaration,
	// as it does for any package that leaves the cohort.
	EXPECT_EQ(live, parkedAtRevoke);
	EXPECT_GT(live, parked());
	EXPECT_FALSE(extensions.State(L"sample.extension").has_value());
	target->onRevoke = {};
	EXPECT_TRUE(extensions.Close()); pages.Close();
}

TEST_F(SenpOwnerPublicationTest, DuplicateAndOverflowingPackagesExcludeOnlyThemselves)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	auto target = std::make_shared<TargetState>();
	CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
		[&](const auto&, const auto&) { return std::make_unique<Target>(target); },
		[](std::string_view) { return true; },
		[](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}); }, SenpGitHubCliDiagnosticQuery{});
	auto snapshot = Packages();
	// Two enabled packages claim one ID; neither may compose under it.
	auto duplicate = snapshot.First();
	senp::test::Revise(duplicate, { .id = L"dup.extension" });
	RenameView(duplicate, L"dup.container", L"dup.view");
	snapshot.Add(duplicate);
	snapshot.Add(duplicate);
	for (int i = 0; i != 64; ++i) {
		auto extra = snapshot.First();
		senp::test::Revise(extra, { .id = L"extra.extension-" + std::to_wstring(i) });
		RenameView(extra, L"extra.container-" + std::to_wstring(i), L"extra.view-" + std::to_wstring(i));
		snapshot.Add(std::move(extra));
	}
	// Both "dup.extension" claimants are excluded, so "sample.extension" and
	// extra 0..62 are the 64 packages that compose; extra 63 is over the bound.
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
	const auto ambiguous = extensions.Exclusion(L"dup.extension");
	ASSERT_TRUE(ambiguous.has_value());
	EXPECT_EQ(SenpWindowExtensionExclusionKind::Invalid, ambiguous->Kind());
	EXPECT_EQ(L"duplicate", ambiguous->Reason());
	EXPECT_FALSE(pages.Contains("dup.container"));
	EXPECT_FALSE(extensions.State(L"dup.extension").has_value());
	EXPECT_FALSE(extensions.Exclusion(L"sample.extension").has_value());
	const auto overflow = extensions.Exclusion(L"extra.extension-63");
	ASSERT_TRUE(overflow.has_value());
	EXPECT_EQ(SenpWindowExtensionExclusionKind::Unsupported, overflow->Kind());
	EXPECT_EQ(L"limit", overflow->Reason());
	EXPECT_FALSE(extensions.Exclusion(L"extra.extension-62").has_value());
	EXPECT_TRUE(pages.Contains("sample.senp"));
	EXPECT_EQ(64U, catalog.Snapshot().Owners().size());
	EXPECT_TRUE(extensions.Close()); pages.Close();
}

TEST_F(SenpOwnerPublicationTest, WindowCloseRetainsFailedRuntimeCleanupWithoutPollingRetries)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	auto target = std::make_shared<TargetState>(); auto runtime = std::make_shared<RuntimeLifecycle>();
	runtime->permitExit = false;
	CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
		[target](const auto&, const auto&) { return std::make_unique<Target>(target); },
		[](std::string_view) { return true; },
		[runtime](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, runtime); }, SenpGitHubCliDiagnosticQuery{});
	ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(Packages(), 7, 9, Clock::now()));
	ASSERT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"sample.projects", false, Clock::now()));
	ASSERT_TRUE(extensions.Poll(Clock::now()));
	EXPECT_FALSE(extensions.Close()); EXPECT_EQ(1, runtime->joins); EXPECT_EQ(0, runtime->destroyed);
	EXPECT_FALSE(pages.Contains("sample.senp")); EXPECT_TRUE(catalog.Snapshot().Owners().empty());
	for (int i = 0; i != 3; ++i) EXPECT_FALSE(extensions.Poll(Clock::now()));
	EXPECT_EQ(1, runtime->joins);
	EXPECT_EQ(SenpExtensionActivationState::Stopped, extensions.RequestView(L"sample.projects", true, Clock::now()));
	runtime->permitExit = true;
	EXPECT_TRUE(extensions.Close()); EXPECT_EQ(2, runtime->joins); EXPECT_EQ(1, runtime->destroyed);
	EXPECT_EQ(1, target->revoked); pages.Close();
}

TEST_F(SenpOwnerPublicationTest, WindowDeclarationConflictsCannotSuppressAuthorityRevocation)
{
	for (const bool accountChanged : { false, true }) {
		layout::WorkbenchContributionRegistry catalog;
		CDlgFuncList dialog; viewcontainer::CViewContainerPages pages(dialog);
		ASSERT_TRUE(pages.Create(m_owner));
		auto target = std::make_shared<TargetState>(); auto runtime = std::make_shared<RuntimeLifecycle>();
		CSenpWindowExtensions extensions(catalog, pages, L"host.exe",
			[target](const auto&, const auto&) { return std::make_unique<Target>(target); },
			[](std::string_view) { return true; },
			[runtime](auto launch) { return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, runtime); }, SenpGitHubCliDiagnosticQuery{});
		auto snapshot = Packages();
		ASSERT_EQ(SenpWindowExtensionsStatus::Synchronized, extensions.Synchronize(snapshot, 7, 9, Clock::now()));
		ASSERT_EQ(SenpExtensionActivationState::Preparing, extensions.RequestView(L"sample.projects", false, Clock::now()));
		ASSERT_TRUE(extensions.Poll(Clock::now()));
		snapshot.NextRevision();
		if (accountChanged) ChangeFirstView(snapshot.First(), { .title = L"Conflicting update" });
		else {
			senp::test::Revise(snapshot.First(), { .enabled = false });
			auto unsupported = Packages().First(); senp::test::Revise(unsupported, { .id = L"unsupported.extension" });
			ChangeFirstView(unsupported, { .provider = L"unknown.provider" });
			snapshot.Add(unsupported);
		}
		// A scope change or a disable revokes the old cohort outright: the
		// conflict is reported on the row but nothing unauthorized is retained,
		// and the window itself keeps running (#352).
		EXPECT_EQ(SenpWindowExtensionsStatus::Synchronized,
			extensions.Synchronize(snapshot, 7, accountChanged ? 10 : 9, Clock::now()));
		EXPECT_EQ(1, runtime->stops); EXPECT_EQ(1, target->revoked);
		EXPECT_FALSE(extensions.State(L"sample.extension").has_value());
		EXPECT_FALSE(pages.Contains("sample.senp")); EXPECT_TRUE(catalog.Snapshot().Owners().empty());
		if (accountChanged) {
			const auto exclusion = extensions.Exclusion(L"sample.extension");
			ASSERT_TRUE(exclusion.has_value());
			EXPECT_EQ(SenpWindowExtensionExclusionKind::Conflict, exclusion->Kind());
		} else {
			EXPECT_FALSE(extensions.Exclusion(L"sample.extension").has_value());
			const auto excluded = extensions.Exclusion(L"unsupported.extension");
			ASSERT_TRUE(excluded.has_value());
			EXPECT_EQ(SenpWindowExtensionExclusionKind::Unsupported, excluded->Kind());
			EXPECT_EQ(L"provider", excluded->Reason());
		}
		// Retained runtime slots still own their physical cleanup.
		ASSERT_TRUE(extensions.Poll(Clock::now()));
		EXPECT_EQ(1, runtime->destroyed);
		EXPECT_TRUE(extensions.Close()); pages.Close();
	}
}

TEST_F(SenpOwnerPublicationTest, NativeDeclarationsPublishBeforeRuntimeAndSurviveItsRevocation)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog;
	viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	int activations{};
	CSenpViewDeclarations declarations(catalog, pages,
		[&](std::wstring_view, bool) { ++activations; return SenpExtensionActivationState::Preparing; },
		[](std::string_view) { return true; }, SenpGitHubCliDiagnosticQuery{});
	const std::vector<layout::WorkbenchViewContainerDescriptor> containers{
		{ "sample.senp", "Sample", layout::EViewContainerLocation::Sidebar, 10, "", false,
			{ layout::EViewContainerLocation::Sidebar } } };
	const std::vector<layout::WorkbenchViewDescriptor> views{
		{ "sample.projects", "sample.senp", "Projects", 10, true, true, "senp.tree" } };
	ASSERT_EQ(SenpViewDeclarationStatus::Registered, declarations.Register({ "sample.extension", 100 }, containers, views));
	EXPECT_TRUE(pages.Contains("sample.senp")); EXPECT_EQ(0, activations);
	const auto revision = catalog.Snapshot().Revision();
	EXPECT_EQ(SenpViewDeclarationStatus::Unchanged, declarations.Register({ "sample.extension", 101 }, containers, views));
	EXPECT_EQ(revision, catalog.Snapshot().Revision());
	senp::CSenpContributionOwners owners([](senp::EffectRuntimeLaunch launch) {
		return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{});
	});
	CSenpOwnerPublicationHub hub(owners, catalog, pages);
	auto target = std::make_shared<TargetState>();
	auto change = owners.Prepare(Launch(), std::wstring(64, L'b'),
		[&](const auto& candidate, const auto* previous) {
			return hub.Prepare(candidate, previous, SenpOwnerPublicationOptions(
				{ { views.front(), { "sample.open" } } }, std::make_unique<Target>(target),
				[&](const auto& owner, auto trees) { return declarations.Bind(owner, std::move(trees)); }));
		}, Clock::now());
	ASSERT_EQ(senp::OwnerChangeStatus::Accepted, change.Status());
	owners.Poll(Clock::now()); ASSERT_TRUE(hub.Pump(Clock::now()));
	ASSERT_TRUE(owners.IsCurrent(change.Owner()));
	ASSERT_TRUE(declarations.Pump(L"sample.extension", SenpExtensionActivationState::Active));
	EXPECT_EQ(revision, catalog.Snapshot().Revision());
	EXPECT_TRUE(owners.Revoke(L"sample.extension", senp::effect::StopReason::Disabled));
	ASSERT_TRUE(declarations.Pump(L"sample.extension", SenpExtensionActivationState::Disabled));
	EXPECT_TRUE(pages.Contains("sample.senp")); EXPECT_EQ(revision, catalog.Snapshot().Revision());
	EXPECT_EQ(100U, catalog.Snapshot().Owners().front().Generation());
	EXPECT_EQ(1, target->revoked);
	hub.Close();
	ASSERT_TRUE(declarations.Remove(L"sample.extension"));
	EXPECT_FALSE(pages.Contains("sample.senp")); EXPECT_TRUE(catalog.Snapshot().Owners().empty());
	ASSERT_EQ(SenpViewDeclarationStatus::Registered, declarations.Register({ "sample.extension", 101 }, containers, views));
	EXPECT_TRUE(pages.Contains("sample.senp")); EXPECT_EQ(0, activations);
	declarations.Close();
	EXPECT_FALSE(pages.Contains("sample.senp")); EXPECT_TRUE(catalog.Snapshot().Owners().empty());
	EXPECT_EQ(SenpViewDeclarationStatus::Stopped, declarations.Register({ "sample.extension", 102 }, containers, views));
	pages.Close();
}

TEST_F(SenpOwnerPublicationTest, WorkspaceSnapshotsSeedLateCommitsAndThenReachThemDirectly)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog;
	viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	CSenpViewDeclarations declarations(catalog, pages,
		[](std::wstring_view, bool) { return SenpExtensionActivationState::Preparing; },
		[](std::string_view) { return true; }, SenpGitHubCliDiagnosticQuery{});
	const std::vector<layout::WorkbenchViewContainerDescriptor> containers{
		{ "sample.senp", "Sample", layout::EViewContainerLocation::Sidebar, 10, "", false,
			{ layout::EViewContainerLocation::Sidebar } } };
	const std::vector<layout::WorkbenchViewDescriptor> views{
		{ "sample.projects", "sample.senp", "Projects", 10, true, true, "senp.tree" } };
	ASSERT_EQ(SenpViewDeclarationStatus::Registered,
		declarations.Register({ "sample.extension", 100 }, containers, views));
	auto lifecycle = std::make_shared<RuntimeLifecycle>();
	lifecycle->admitEvents = true;
	senp::CSenpContributionOwners owners([lifecycle](senp::EffectRuntimeLaunch launch) {
		return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{}, lifecycle);
	});
	CSenpOwnerPublicationHub hub(owners, catalog, pages);
	// Refused where it is published rather than where it would be admitted: a
	// root id with a space is not one the wire's charset accepts.
	EXPECT_FALSE(hub.PublishWorkspace({ { { L"root 0", L"main", {} } } }));
	// Published while no owner exists at all, which is the ordering the window
	// produces: the Source Control worker has a branch long before a package is
	// activated. Without the hub retaining it, this package would start with no
	// repositories and stay that way until the workspace next changed.
	EXPECT_TRUE(hub.PublishWorkspace({ { { L"root:0", L"main", {} } } }));
	auto target = std::make_shared<TargetState>();
	auto change = owners.Prepare(Launch(), std::wstring(64, L'b'),
		[&](const auto& candidate, const auto* previous) {
			return hub.Prepare(candidate, previous, SenpOwnerPublicationOptions(
				{ { views.front(), { "sample.open" } } }, std::make_unique<Target>(target),
				[&](const auto& owner, auto trees) { return declarations.Bind(owner, std::move(trees)); }));
		}, Clock::now());
	ASSERT_EQ(senp::OwnerChangeStatus::Accepted, change.Status());
	owners.Poll(Clock::now());
	ASSERT_TRUE(hub.Pump(Clock::now()));
	ASSERT_EQ(1U, lifecycle->Events().size());
	const auto* seeded = std::get_if<senp::effect::WorkspaceChanged>(&lifecycle->Events()[0]);
	ASSERT_NE(nullptr, seeded);
	ASSERT_EQ(1U, seeded->repositories.size());
	EXPECT_EQ(L"main", seeded->repositories[0].branch);

	// Once committed, the publication is an audience in its own right.
	EXPECT_TRUE(hub.PublishWorkspace({ { { L"root:0", L"feature", {} } } }));
	owners.Poll(Clock::now());
	ASSERT_TRUE(hub.Pump(Clock::now()));
	ASSERT_EQ(2U, lifecycle->Events().size());
	const auto* replaced = std::get_if<senp::effect::WorkspaceChanged>(&lifecycle->Events()[1]);
	ASSERT_NE(nullptr, replaced);
	ASSERT_EQ(1U, replaced->repositories.size());
	EXPECT_EQ(L"feature", replaced->repositories[0].branch);

	hub.Close();
	declarations.Close();
	pages.Close();
}

TEST_F(SenpOwnerPublicationTest, NativeDeclarationConflictsPreserveCatalogAndOtherPages)
{
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog;
	viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	CSenpViewDeclarations declarations(catalog, pages,
		[](std::wstring_view, bool) { return SenpExtensionActivationState::Preparing; },
		[](std::string_view) { return true; }, SenpGitHubCliDiagnosticQuery{});
	std::vector<layout::WorkbenchViewContainerDescriptor> containers{
		{ "sample.senp", "Sample", layout::EViewContainerLocation::Sidebar, 10, "", false,
			{ layout::EViewContainerLocation::Sidebar } } };
	std::vector<layout::WorkbenchViewDescriptor> views{
		{ "sample.projects", "sample.senp", "Projects", 10, true, true, "senp.tree" } };
	ASSERT_EQ(SenpViewDeclarationStatus::Registered, declarations.Register({ "sample.extension", 1 }, containers, views));
	const auto revision = catalog.Snapshot().Revision();
	const std::vector<layout::WorkbenchViewDescriptor> changedViews{
		{ "sample.projects", "sample.senp", "Changed declaration", 10, true, true, "senp.tree" } };
	EXPECT_EQ(SenpViewDeclarationStatus::Conflict, declarations.Register({ "sample.extension", 2 }, containers, changedViews));
	EXPECT_EQ(SenpViewDeclarationStatus::Failed, declarations.Register({ "foreign.extension", 2 }, containers, changedViews));
	ASSERT_TRUE(pages.RegisterContributedPages({ { "reserved.page", { layout::EViewContainerLocation::Sidebar },
		[]() -> std::unique_ptr<viewcontainer::IViewContainerPage> { return {}; } } }).Succeeded());
	const std::vector<layout::WorkbenchViewContainerDescriptor> reservedContainers{
		{ "reserved.page", "Sample", layout::EViewContainerLocation::Sidebar, 10, "", false,
			{ layout::EViewContainerLocation::Sidebar } } };
	const std::vector<layout::WorkbenchViewDescriptor> reservedViews{
		{ "reserved.view", "reserved.page", "Changed declaration", 10, true, true, "senp.tree" } };
	EXPECT_EQ(SenpViewDeclarationStatus::Failed, declarations.Register({ "foreign.extension", 2 }, reservedContainers, reservedViews));
	EXPECT_EQ(revision, catalog.Snapshot().Revision()); EXPECT_EQ(1U, catalog.Snapshot().Owners().size());
	EXPECT_TRUE(pages.Contains("sample.senp")); EXPECT_TRUE(pages.Contains("reserved.page"));
	declarations.Close();
	EXPECT_FALSE(pages.Contains("sample.senp")); EXPECT_TRUE(pages.Contains("reserved.page"));
	EXPECT_TRUE(catalog.Snapshot().Owners().empty()); pages.Close();
}

TEST_F(SenpOwnerPublicationTest, AtomicallyPublishesCatalogPagesAndQueuedActivation)
{
	std::vector<senp::effect::Effect> activation{ senp::effect::InvalidateTree{ L"sample.projects" } };
	senp::CSenpContributionOwners owners([&](senp::EffectRuntimeLaunch launch) {
		return std::make_unique<Runtime>(std::move(launch), std::move(activation));
	});
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog;
	viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	CSenpOwnerPublicationHub hub(owners, catalog, pages);
	auto target = std::make_shared<TargetState>();
	auto change = owners.Prepare(Launch(), std::wstring(64, L'b'),
		[&](const auto& candidate, const auto* previous) {
			return hub.Prepare(candidate, previous, Options(target));
		}, Clock::now());
	ASSERT_EQ(senp::OwnerChangeStatus::Accepted, change.Status());
	EXPECT_FALSE(pages.Contains("sample.senp"));

	owners.Poll(Clock::now());
	ASSERT_TRUE(hub.Pump(Clock::now()));
	ASSERT_TRUE(pages.Contains("sample.senp"));
	const std::vector<std::string> invalidRemoval{ "sample.senp", "workbench.view.explorer" };
	EXPECT_FALSE(pages.RemoveContributedPages(invalidRemoval));
	EXPECT_TRUE(pages.Contains("sample.senp"));
	const auto snapshot = catalog.Snapshot();
	ASSERT_EQ(1U, snapshot.Owners().size());
	EXPECT_EQ("sample.extension", snapshot.Owners()[0].Id());
	EXPECT_EQ(static_cast<std::uint64_t>(change.Owner().Generation()), snapshot.Owners()[0].Generation());
	const auto view = std::ranges::find_if(snapshot.Views(),
		[](const auto& item) { return item.Descriptor().id == "sample.projects"; });
	ASSERT_NE(snapshot.Views().end(), view);
	EXPECT_EQ("senp.tree", view->Descriptor().provider);
	auto terminal = owners.TakeTransition();
	ASSERT_TRUE(terminal);
	EXPECT_EQ(senp::OwnerChangeStatus::Activated, terminal->Status());

	ASSERT_TRUE(owners.Revoke(L"sample.extension", senp::effect::StopReason::Updated));
	owners.Poll(Clock::now());
	EXPECT_EQ(1, target->revoked);
	EXPECT_TRUE(catalog.Snapshot().Owners().empty());
	EXPECT_FALSE(pages.Contains("sample.senp"));
	auto reenabled = owners.Prepare(Launch(), std::wstring(64, L'b'),
		[&](const auto& candidate, const auto* previous) {
			return hub.Prepare(candidate, previous, Options(target));
		}, Clock::now());
	ASSERT_EQ(senp::OwnerChangeStatus::Accepted, reenabled.Status());
	owners.Poll(Clock::now());
	auto activatedAgain = owners.TakeTransition();
	ASSERT_TRUE(activatedAgain);
	EXPECT_EQ(senp::OwnerChangeStatus::Activated, activatedAgain->Status());
	EXPECT_TRUE(pages.Contains("sample.senp"));
	EXPECT_TRUE(owners.Revoke(L"sample.extension", senp::effect::StopReason::Shutdown));
	EXPECT_FALSE(pages.Contains("sample.senp"));
	pages.Close();
}

TEST_F(SenpOwnerPublicationTest, RevisionConflictPublishesNeitherCandidate)
{
	std::vector<senp::effect::Effect> activation;
	senp::CSenpContributionOwners owners([&](senp::EffectRuntimeLaunch launch) {
		return std::make_unique<Runtime>(std::move(launch), std::move(activation));
	});
	layout::WorkbenchContributionRegistry catalog;
	CDlgFuncList dialog;
	viewcontainer::CViewContainerPages pages(dialog);
	ASSERT_TRUE(pages.Create(m_owner));
	CSenpOwnerPublicationHub hub(owners, catalog, pages);
	auto target = std::make_shared<TargetState>();
	auto change = owners.Prepare(Launch(), std::wstring(64, L'b'),
		[&](const auto& candidate, const auto* previous) {
			return hub.Prepare(candidate, previous, Options(target));
		}, Clock::now());
	ASSERT_EQ(senp::OwnerChangeStatus::Accepted, change.Status());
	auto other = catalog.PrepareOwnerReplacement({ "other.extension", 1 }, 0, {}, {});
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Prepared, other.status);
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Committed, catalog.Commit(std::move(other).TakeChange()));

	owners.Poll(Clock::now());
	EXPECT_FALSE(pages.Contains("sample.senp"));
	EXPECT_TRUE(std::ranges::none_of(catalog.Snapshot().Owners(),
		[](const auto& owner) { return owner.Id() == "sample.extension"; }));
	auto terminal = owners.TakeTransition();
	ASSERT_TRUE(terminal);
	EXPECT_EQ(senp::OwnerChangeStatus::Failed, terminal->Status());
	EXPECT_EQ(1, target->revoked);
	pages.Close();
}

TEST_F(SenpOwnerPublicationTest, DeclaredBindingsRetainCatalogAcrossReplacementFailureAndRevocation)
{
	senp::CSenpContributionOwners owners([](senp::EffectRuntimeLaunch launch) {
		return std::make_unique<Runtime>(std::move(launch), std::vector<senp::effect::Effect>{});
	});
	layout::WorkbenchContributionRegistry catalog;
	const layout::WorkbenchContributionOwner declarationOwner{ "sample.extension", 1 };
	const layout::WorkbenchViewContainerDescriptor container{
		"sample.senp", "Sample", layout::EViewContainerLocation::Sidebar, 10, "", false,
		{ layout::EViewContainerLocation::Sidebar } };
	const layout::WorkbenchViewDescriptor view{
		"sample.projects", container.id, "Projects", 10, true, true, "senp.tree" };
	auto declaration = catalog.PrepareOwnerReplacement(declarationOwner, 0,
		std::span(&container, 1), std::span(&view, 1));
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Prepared, declaration.status);
	ASSERT_EQ(layout::EWorkbenchContributionChangeStatus::Committed, catalog.Commit(std::move(declaration).TakeChange()));
	CDlgFuncList dialog;
	viewcontainer::CViewContainerPages pages(dialog);
	CSenpOwnerPublicationHub hub(owners, catalog, pages);
	auto state = std::make_shared<DeclaredState>();
	auto target = std::make_shared<TargetState>();
	auto prepare = [&](wchar_t digest) {
		return owners.Prepare(Launch(), std::wstring(64, digest),
			[&](const auto& candidate, const auto* previous) {
				return hub.Prepare(candidate, previous, SenpOwnerPublicationOptions{
					{ { view, { "sample.open" } } }, std::make_unique<Target>(target),
					[&](const auto& owner, auto bindings) {
						return std::make_unique<DeclaredPublication>(state, owners, owner, std::move(bindings));
					} });
			}, Clock::now());
	};
	auto initial = prepare(L'b');
	ASSERT_EQ(senp::OwnerChangeStatus::Accepted, initial.Status());
	EXPECT_FALSE(state->Owner());
	owners.Poll(Clock::now());
	ASSERT_TRUE(owners.IsCurrent(initial.Owner()));
	EXPECT_EQ(0, state->pumped);
	ASSERT_TRUE(hub.Pump(Clock::now()));
	EXPECT_EQ(1, state->pumped);
	ASSERT_EQ(1U, state->Bindings().size());
	EXPECT_EQ(L"sample.projects", state->Bindings().front().ViewId());
	auto originalProvider = state->Bindings().front().Provider();
	ASSERT_TRUE(owners.TakeTransition());

	auto rejected = prepare(L'c');
	ASSERT_EQ(senp::OwnerChangeStatus::Accepted, rejected.Status());
	state->permitCommit = false;
	owners.Poll(Clock::now());
	auto failed = owners.TakeTransition();
	ASSERT_TRUE(failed);
	EXPECT_EQ(senp::OwnerChangeStatus::Failed, failed->Status());
	EXPECT_TRUE(owners.IsCurrent(initial.Owner()));
	EXPECT_EQ(originalProvider, state->Bindings().front().Provider());
	EXPECT_EQ(0, state->cleared);
	EXPECT_TRUE(catalog.IsOwnerCurrent(declarationOwner));

	state->permitCommit = true;
	auto replacement = prepare(L'd');
	ASSERT_EQ(senp::OwnerChangeStatus::Accepted, replacement.Status());
	owners.Poll(Clock::now());
	ASSERT_TRUE(owners.IsCurrent(replacement.Owner()));
	ASSERT_TRUE(state->Owner());
	EXPECT_EQ(replacement.Owner(), *state->Owner());
	EXPECT_NE(originalProvider, state->Bindings().front().Provider());
	EXPECT_EQ(0, state->cleared);
	EXPECT_EQ(2, target->revoked);
	ASSERT_TRUE(hub.Pump(Clock::now()));
	EXPECT_TRUE(catalog.IsOwnerCurrent(declarationOwner));
	ASSERT_TRUE(owners.Revoke(L"sample.extension", senp::effect::StopReason::Disabled));
	EXPECT_FALSE(state->Owner());
	EXPECT_TRUE(state->Bindings().empty());
	EXPECT_EQ(1, state->cleared);
	EXPECT_EQ(3, target->revoked);
	EXPECT_TRUE(catalog.IsOwnerCurrent(declarationOwner));
	EXPECT_EQ(1, std::ranges::count_if(catalog.Snapshot().Views(),
		[](const auto& item) { return item.Descriptor().id == "sample.projects"; }));
	EXPECT_TRUE(owners.Close());
	hub.Close();
	EXPECT_EQ(1, state->cleared);
}

} // namespace
} // namespace workbench
