/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "workbench/panel/CBottomPanelTool.h"
#include "workbench/viewcontainer/CViewContainerPages.h"
#include "workbench/viewcontainer/ViewContainerPagePool.h"

#include <array>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace workbench::viewcontainer {

struct ViewContainerPagePoolTestPeer final {
	static void FailNextStateStaging(ViewContainerPagePool& pool) noexcept
	{
		pool.FailNextStateStagingForTest();
	}
};

namespace {

constexpr std::string_view kContainerId = "sample.container";
constexpr ViewContainerFocusToken kFocusToken{ 41 };

enum class FactoryFault { Projection, Creation };

enum class FakeStep : std::uint8_t {
	CaptureFocus,
	Detach,
	Reparent,
	Attach,
	RestoreFocus,
	Close,
};

struct FakePageState final {
	void BeforeClose(std::function<void()> callback) { beforeClose = std::move(callback); }
	void FailInOrder(std::initializer_list<FakeStep> steps) { failures.assign(steps); }
	void ClearCalls() { calls.clear(); }
	[[nodiscard]] const auto& Calls() const { return calls; }
	[[nodiscard]] bool AllFailuresObserved() const { return failures.empty(); }
	[[nodiscard]] const auto& AttachedHost() const { return attachedHost; }
	[[nodiscard]] const auto& HostBounds() const { return projectionHostBounds; }
	[[nodiscard]] const auto& ContentBounds() const { return projectionContentBounds; }

	ViewContainerNativeHandle parent{};
	ViewContainerNativeHandle nestedParent{};
	bool focused{};
	bool closed{};
	int factoryCalls{};
	int livePages{};
	int destructCalls{};
	int closeCalls{};
	unsigned int projectionDpi{};
	int projectionLayoutCalls{};
	int projectionContentRefreshCalls{};

private:
	friend class FakePage;
	std::function<void()> beforeClose;
	std::vector<FakeStep> calls;
	std::vector<FakeStep> failures;
	std::optional<ViewContainerPageHost> attachedHost;
	std::optional<RECT> projectionHostBounds;
	std::optional<RECT> projectionContentBounds;

	[[nodiscard]] bool ShouldFail(const FakeStep step)
	{
		calls.push_back(step);
		if (failures.empty() || failures.front() != step) return false;
		failures.erase(failures.begin());
		return true;
	}
};

class FakePage final : public IViewContainerPage, public IViewContainerPageProjection {
public:
	FakePage(std::shared_ptr<FakePageState> state, std::string containerId)
		: m_state(std::move(state)), m_containerId(std::move(containerId))
	{
		++m_state->livePages;
	}

	~FakePage() override
	{
		m_state->attachedHost.reset();
		m_state->parent = 0;
		m_state->nestedParent = 0;
		m_state->focused = false;
		--m_state->livePages;
		++m_state->destructCalls;
	}

	[[nodiscard]] std::string_view ContainerId() const noexcept override { return m_containerId; }

	[[nodiscard]] ViewContainerFocusCaptureResult CaptureFocusToken() noexcept override
	{
		if (m_state->ShouldFail(FakeStep::CaptureFocus)) {
			return { EViewContainerFocusCaptureStatus::Failed, std::nullopt };
		}
		if (!m_state->focused) return { EViewContainerFocusCaptureStatus::NoFocus, std::nullopt };
		return { EViewContainerFocusCaptureStatus::Captured, kFocusToken };
	}

	[[nodiscard]] EViewContainerPageDetachStatus Detach(
		const ViewContainerPageHost& host) noexcept override
	{
		if (m_state->ShouldFail(FakeStep::Detach) || m_state->attachedHost != host) {
			return EViewContainerPageDetachStatus::Failed;
		}
		m_state->attachedHost.reset();
		m_state->focused = false;
		return EViewContainerPageDetachStatus::Detached;
	}

	[[nodiscard]] EViewContainerPageReparentStatus Reparent(
		const ViewContainerNativeHandle nativeParent) noexcept override
	{
		if (m_state->ShouldFail(FakeStep::Reparent)) {
			return EViewContainerPageReparentStatus::Failed;
		}
		m_state->parent = nativeParent;
		m_state->nestedParent = nativeParent;
		return EViewContainerPageReparentStatus::Reparented;
	}

	[[nodiscard]] EViewContainerPageAttachStatus Attach(
		const ViewContainerPageHost& host) noexcept override
	{
		if (m_state->ShouldFail(FakeStep::Attach) || m_state->attachedHost
			|| m_state->parent != host.NativeParent()) {
			return EViewContainerPageAttachStatus::Failed;
		}
		m_state->attachedHost = host;
		m_state->focused = false;
		return EViewContainerPageAttachStatus::Attached;
	}

	[[nodiscard]] EViewContainerFocusRestoreStatus RestoreFocusToken(
		const ViewContainerFocusToken token) noexcept override
	{
		if (m_state->ShouldFail(FakeStep::RestoreFocus) || !m_state->attachedHost
			|| token != kFocusToken) {
			return EViewContainerFocusRestoreStatus::Failed;
		}
		m_state->focused = true;
		return EViewContainerFocusRestoreStatus::Restored;
	}

	[[nodiscard]] EViewContainerPageCloseStatus Close() noexcept override
	{
		++m_state->closeCalls;
		if (m_state->beforeClose) m_state->beforeClose();
		if (m_state->ShouldFail(FakeStep::Close)) return EViewContainerPageCloseStatus::Failed;
		m_state->closed = true;
		m_state->attachedHost.reset();
		m_state->parent = 0;
		m_state->nestedParent = 0;
		m_state->focused = false;
		return EViewContainerPageCloseStatus::Closed;
	}

	void ActivateProjection() noexcept override {}
	void DeactivateProjection() noexcept override {}
	[[nodiscard]] bool PreTranslateProjection(MSG&) noexcept override { return false; }
	void LayoutProjection(const RECT& hostBounds, const RECT& contentBounds,
		const unsigned int dpi) noexcept override
	{
		m_state->projectionHostBounds = hostBounds;
		m_state->projectionContentBounds = contentBounds;
		m_state->projectionDpi = dpi;
		++m_state->projectionLayoutCalls;
	}
	void SetProjectionVisible(bool) noexcept override {}
	void RefreshProjectionContent() noexcept override
	{
		++m_state->projectionContentRefreshCalls;
	}

private:
	std::shared_ptr<FakePageState> m_state;
	std::string m_containerId;
};

class FakePageWithoutProjection final : public IViewContainerPage {
public:
	FakePageWithoutProjection(std::shared_ptr<FakePageState> state, std::string containerId)
		: m_state(std::move(state)), m_containerId(std::move(containerId))
	{
		++m_state->livePages;
	}

	~FakePageWithoutProjection() override
	{
		--m_state->livePages;
		++m_state->destructCalls;
	}

	[[nodiscard]] std::string_view ContainerId() const noexcept override { return m_containerId; }
	[[nodiscard]] ViewContainerFocusCaptureResult CaptureFocusToken() noexcept override
	{
		return { EViewContainerFocusCaptureStatus::NoFocus, std::nullopt };
	}
	[[nodiscard]] EViewContainerPageDetachStatus Detach(
		const ViewContainerPageHost&) noexcept override
	{
		return EViewContainerPageDetachStatus::Detached;
	}
	[[nodiscard]] EViewContainerPageReparentStatus Reparent(
		ViewContainerNativeHandle) noexcept override
	{
		return EViewContainerPageReparentStatus::Reparented;
	}
	[[nodiscard]] EViewContainerPageAttachStatus Attach(
		const ViewContainerPageHost&) noexcept override
	{
		return EViewContainerPageAttachStatus::Attached;
	}
	[[nodiscard]] EViewContainerFocusRestoreStatus RestoreFocusToken(
		ViewContainerFocusToken) noexcept override
	{
		return EViewContainerFocusRestoreStatus::Restored;
	}
	[[nodiscard]] EViewContainerPageCloseStatus Close() noexcept override
	{
		++m_state->closeCalls;
		m_state->closed = true;
		return EViewContainerPageCloseStatus::Closed;
	}

private:
	std::shared_ptr<FakePageState> m_state;
	std::string m_containerId;
};

constexpr layout::SupportedViewContainerLocations kSideBarLocations{
	layout::EViewContainerLocation::Sidebar, layout::EViewContainerLocation::AuxiliaryBar };

ViewContainerPageFactory PageFactory(const std::shared_ptr<FakePageState>& state,
	std::string containerId = std::string(kContainerId))
{
	return [state, id = std::move(containerId)]() -> std::unique_ptr<IViewContainerPage> {
		++state->factoryCalls;
		return std::make_unique<FakePage>(state, id);
	};
}

ViewContainerPageDescriptor Descriptor(const std::shared_ptr<FakePageState>& state,
	std::string containerId = std::string(kContainerId),
	layout::SupportedViewContainerLocations supportedLocations = kSideBarLocations)
{
	auto factory = PageFactory(state, containerId);
	return { std::move(containerId), supportedLocations, std::move(factory) };
}

ViewContainerPageDescriptor FactoryDescriptor(ViewContainerPageFactory factory)
{
	return { std::string(kContainerId), kSideBarLocations, std::move(factory) };
}

ViewContainerPageRegistry RegistryWith(const std::shared_ptr<FakePageState>& state)
{
	ViewContainerPageRegistry registry;
	const auto result = registry.RegisterBatch({ Descriptor(state) });
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Registered, result.status);
	return registry;
}

ViewContainerPageHost SideBarHost()
{
	return { "workbench.parts.sidebar", layout::EViewContainerLocation::Sidebar, 101 };
}

ViewContainerPageHost AuxiliaryHost()
{
	return { "workbench.parts.auxiliarybar", layout::EViewContainerLocation::AuxiliaryBar, 202 };
}

ViewContainerPageHost PanelHost()
{
	return { "workbench.parts.panel", layout::EViewContainerLocation::Panel, 303 };
}

class FakePaneCompositePageHostService final : public IViewContainerPageHostService {
public:
	explicit FakePaneCompositePageHostService(std::shared_ptr<FakePageState> state)
		: m_state(std::move(state)), m_pool(m_registry)
	{
		const auto registered = m_registry.RegisterBatch({ Descriptor(m_state,
			std::string(kContainerId), {
				layout::EViewContainerLocation::Sidebar,
				layout::EViewContainerLocation::Panel,
				layout::EViewContainerLocation::AuxiliaryBar,
			}) });
		m_usable = registered.Succeeded() && m_pool.Acquire(kContainerId).Succeeded();
	}

	[[nodiscard]] bool IsUsable() const noexcept override { return m_usable; }
	[[nodiscard]] ViewContainerPagePoolAttachResult Attach(const std::string_view containerId,
		const ViewContainerPageHost& host) noexcept override
	{
		return m_pool.Attach(containerId, host);
	}
	[[nodiscard]] ViewContainerPagePoolDetachResult Detach(
		const std::string_view containerId) noexcept override
	{
		return m_pool.Detach(containerId);
	}
	[[nodiscard]] cxx::WindowMessage::Handle AttachedHost(
		const std::string_view containerId) const noexcept override
	{
		const auto result = m_pool.State(containerId);
		if (result.status != EViewContainerPageStateStatus::Found || !result.Snapshot() ||
			result.Snapshot()->State() != EViewContainerPageStableState::Attached || !result.Snapshot()->Host()) {
			return nullptr;
		}
		return cxx::WindowMessage::Sender(result.Snapshot()->Host()->NativeParent());
	}
	[[nodiscard]] bool SupportsLocation(const std::string_view containerId,
		const layout::EViewContainerLocation location) const noexcept override
	{
		const auto* descriptor = m_registry.Find(containerId);
		return descriptor != nullptr && descriptor->Supports(location);
	}
	[[nodiscard]] std::vector<std::string> PageIds() const override
	{
		return { std::string(kContainerId) };
	}
	void ActivatePage(std::string_view) noexcept override {}
	void DeactivatePage(std::string_view) noexcept override { ++deactivations; }
	[[nodiscard]] bool PreTranslatePage(std::string_view, MSG&) noexcept override { return false; }
	void LayoutPageProjection(std::string_view, const RECT& hostBounds,
		const RECT& contentBounds, unsigned int) noexcept override
	{
		wrapperBounds = hostBounds;
		pageContentBounds = contentBounds;
	}
	void SetPageVisible(std::string_view, bool visible) override { pageVisible = visible; }
	void NotifyPageLayout(std::string_view) override
	{
		++layoutNotifications;
		const auto action = std::exchange(nextLayout, {});
		if (action) action();
	}
	void OnNextLayout(std::function<void()> action) { nextLayout = std::move(action); }

	[[nodiscard]] const RECT& WrapperBounds() const { return wrapperBounds; }
	[[nodiscard]] const RECT& ContentBounds() const { return pageContentBounds; }
	[[nodiscard]] bool IsPageVisible() const { return pageVisible; }
	[[nodiscard]] int LayoutNotifications() const { return layoutNotifications; }
	[[nodiscard]] int Deactivations() const { return deactivations; }

private:
	ViewContainerPageRegistry m_registry;
	std::shared_ptr<FakePageState> m_state;
	ViewContainerPagePool m_pool;
	RECT wrapperBounds{};
	RECT pageContentBounds{};
	bool pageVisible{};
	int layoutNotifications{};
	int deactivations{};
	std::function<void()> nextLayout;
	bool m_usable{};
};

TEST(ViewContainerPagePool, RepeatedAcquireCreatesOneLogicalPage)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	{
		ViewContainerPagePool pool(registry);
		const auto first = pool.Acquire(kContainerId);
		const auto second = pool.Acquire(kContainerId);

		EXPECT_EQ(EViewContainerPageAcquireStatus::Created, first.status);
		EXPECT_EQ(EViewContainerPageAcquireStatus::Existing, second.status);
		EXPECT_EQ(first.page, second.page);
		EXPECT_EQ(1, state->factoryCalls);
		EXPECT_EQ(1U, pool.Size());
		EXPECT_EQ(1, state->livePages);
	}
	EXPECT_EQ(1, state->closeCalls);
	EXPECT_EQ(1, state->destructCalls);
	EXPECT_EQ(0, state->livePages);
}

TEST(ViewContainerPagePool, KeepsOneLogicalPageAndAllOwnedWindowsAcrossBothSideBars)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	const auto sideBar = SideBarHost();
	const auto auxiliary = AuxiliaryHost();
	const auto logicalPage = pool.Acquire(kContainerId).page;
	ASSERT_NE(nullptr, logicalPage);

	EXPECT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, sideBar).status);
	EXPECT_EQ(logicalPage, pool.Acquire(kContainerId).page);
	EXPECT_EQ(sideBar.NativeParent(), state->nestedParent);
	const auto attachCalls = state->Calls().size();
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::AlreadyAttached,
		pool.Attach(kContainerId, sideBar).status);
	EXPECT_EQ(attachCalls, state->Calls().size());

	state->focused = true;
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, auxiliary).status);
	EXPECT_EQ(std::optional(auxiliary), state->AttachedHost());
	EXPECT_EQ(auxiliary.NativeParent(), state->parent);
	EXPECT_EQ(auxiliary.NativeParent(), state->nestedParent);
	EXPECT_TRUE(state->focused);

	EXPECT_EQ(EViewContainerPagePoolDetachStatus::Detached, pool.Detach(kContainerId).status);
	EXPECT_FALSE(state->AttachedHost());
	EXPECT_EQ(0U, state->parent);
	EXPECT_EQ(0U, state->nestedParent);
	EXPECT_FALSE(state->focused);
	EXPECT_EQ(EViewContainerPagePoolDetachStatus::AlreadyDetached,
		pool.Detach(kContainerId).status);

	EXPECT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, sideBar).status);
	EXPECT_EQ(std::optional(sideBar), state->AttachedHost());
	EXPECT_EQ(sideBar.NativeParent(), state->parent);
	EXPECT_EQ(sideBar.NativeParent(), state->nestedParent);
	EXPECT_TRUE(state->focused);
	EXPECT_EQ(logicalPage, pool.Acquire(kContainerId).page);
	EXPECT_EQ(1, state->factoryCalls);
}

TEST(ViewContainerPagePool, MovesOneRetainedPageAcrossAllThreePaneCompositeHosts)
{
	auto state = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered,
		registry.RegisterBatch({ Descriptor(state, std::string(kContainerId), {
			layout::EViewContainerLocation::Sidebar,
			layout::EViewContainerLocation::Panel,
			layout::EViewContainerLocation::AuxiliaryBar,
		}) }).status);
	ViewContainerPagePool pool(registry);
	const auto* retainedPage = pool.Acquire(kContainerId).page;
	ASSERT_NE(nullptr, retainedPage);

	const std::array hosts{ SideBarHost(), PanelHost(), AuxiliaryHost() };
	for (std::size_t index = 0; index < hosts.size(); ++index) {
		if (index != 0) state->focused = true;
		const auto attached = pool.Attach(kContainerId, hosts[index]);
		ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached, attached.status);
		EXPECT_EQ(retainedPage, pool.Acquire(kContainerId).page);
		ASSERT_TRUE(state->AttachedHost().has_value());
		EXPECT_EQ(hosts[index], *state->AttachedHost());
		EXPECT_EQ(hosts[index].NativeParent(), state->parent);
		EXPECT_EQ(hosts[index].NativeParent(), state->nestedParent);
		if (index != 0) EXPECT_TRUE(state->focused);
	}
	EXPECT_EQ(1, state->factoryCalls);
	EXPECT_EQ(1, state->livePages);
}

TEST(ViewContainerPagePool, PanelHostFocusRestoreFailureReturnsToThePrimaryHost)
{
	auto state = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered,
		registry.RegisterBatch({ Descriptor(state, std::string(kContainerId), {
			layout::EViewContainerLocation::Sidebar,
			layout::EViewContainerLocation::Panel,
			layout::EViewContainerLocation::AuxiliaryBar,
		}) }).status);
	ViewContainerPagePool pool(registry);
	const auto* retainedPage = pool.Acquire(kContainerId).page;
	ASSERT_NE(nullptr, retainedPage);
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, SideBarHost()).status);
	state->focused = true;
	state->FailInOrder({ FakeStep::RestoreFocus });

	const auto failed = pool.Attach(kContainerId, PanelHost());
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::FocusRestoreFailed, failed.status);
	ASSERT_TRUE(failed.FinalState().has_value());
	ASSERT_TRUE(failed.FinalState()->Host().has_value());
	EXPECT_EQ(SideBarHost(), *failed.FinalState()->Host());
	EXPECT_EQ(retainedPage, pool.Acquire(kContainerId).page);
	ASSERT_TRUE(state->AttachedHost().has_value());
	EXPECT_EQ(SideBarHost(), *state->AttachedHost());
	EXPECT_TRUE(state->focused);
	EXPECT_EQ(1, state->factoryCalls);
}

TEST(ViewContainerPagePool, ProductionContributionHostRoutesRootAndLocalContentTogether)
{
	auto state = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered,
		registry.RegisterBatch({ Descriptor(state, std::string(kContainerId), {
			layout::EViewContainerLocation::Sidebar,
			layout::EViewContainerLocation::Panel,
			layout::EViewContainerLocation::AuxiliaryBar,
		}) }).status);
	ViewContainerPagePool pool(registry);
	ContributedViewContainerPageHost host(pool);
	const std::array ids{ std::string(kContainerId) };
	ASSERT_TRUE(host.Initialize(ids));
	ASSERT_TRUE(host.IsUsable());
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, SideBarHost()).status);
	const RECT sideBarClient{ 0, 0, 320, 500 };
	host.Layout(kContainerId, sideBarClient, sideBarClient, 96);
	host.RefreshContent(kContainerId);
	ASSERT_TRUE(state->HostBounds().has_value());
	EXPECT_EQ(0, state->HostBounds()->left);
	EXPECT_EQ(0, state->HostBounds()->top);
	EXPECT_EQ(320, state->HostBounds()->right);
	EXPECT_EQ(500, state->HostBounds()->bottom);
	ASSERT_TRUE(state->ContentBounds().has_value());
	EXPECT_EQ(0, state->ContentBounds()->left);
	EXPECT_EQ(0, state->ContentBounds()->top);
	EXPECT_EQ(320, state->ContentBounds()->right);
	EXPECT_EQ(500, state->ContentBounds()->bottom);
	EXPECT_EQ(96U, state->projectionDpi);
	EXPECT_EQ(1, state->projectionLayoutCalls);
	EXPECT_EQ(1, state->projectionContentRefreshCalls);

	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, PanelHost()).status);

	const RECT wrapper{ 0, 34, 640, 200 };
	const RECT content{ 0, 0, 640, 166 };
	host.Layout(kContainerId, wrapper, content, 144);

	ASSERT_TRUE(state->HostBounds().has_value());
	EXPECT_EQ(0, state->HostBounds()->left);
	EXPECT_EQ(34, state->HostBounds()->top);
	EXPECT_EQ(640, state->HostBounds()->right);
	EXPECT_EQ(200, state->HostBounds()->bottom);
	ASSERT_TRUE(state->ContentBounds().has_value());
	EXPECT_EQ(0, state->ContentBounds()->left);
	EXPECT_EQ(0, state->ContentBounds()->top);
	EXPECT_EQ(640, state->ContentBounds()->right);
	EXPECT_EQ(166, state->ContentBounds()->bottom);
	EXPECT_EQ(144U, state->projectionDpi);
	EXPECT_EQ(2, state->projectionLayoutCalls);
	EXPECT_EQ(1, state->factoryCalls);
}

TEST(ViewContainerPagePool, ProductionContributionHostFailsClosedWithoutNativeCompanion)
{
	auto state = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	ViewContainerPageDescriptor descriptor{
		std::string(kContainerId),
		{
			layout::EViewContainerLocation::Sidebar,
			layout::EViewContainerLocation::Panel,
			layout::EViewContainerLocation::AuxiliaryBar,
		},
		[state]() -> std::unique_ptr<IViewContainerPage> {
			++state->factoryCalls;
			return std::make_unique<FakePageWithoutProjection>(
				state, std::string(kContainerId));
		},
	};
	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered,
		registry.RegisterBatch({ std::move(descriptor) }).status);
	ViewContainerPagePool pool(registry);
	ContributedViewContainerPageHost host(pool);
	const std::array ids{ std::string(kContainerId) };

	EXPECT_FALSE(host.Initialize(ids));
	EXPECT_FALSE(host.IsUsable());
	EXPECT_EQ(1, state->factoryCalls);
	EXPECT_EQ(1, state->closeCalls);
	EXPECT_EQ(1, state->destructCalls);
	EXPECT_EQ(0, state->livePages);
	const auto terminal = pool.State(kContainerId);
	ASSERT_EQ(EViewContainerPageStateStatus::Found, terminal.status);
	ASSERT_TRUE(terminal.Snapshot().has_value());
	EXPECT_EQ(EViewContainerPageStableState::Closed, terminal.Snapshot()->State());
	EXPECT_EQ(EViewContainerPageAcquireStatus::PoolClosed,
		pool.Acquire(kContainerId).status);
	EXPECT_EQ(EViewContainerPagePoolShutdownStatus::AlreadyClosed,
		pool.Shutdown().status);
}

TEST(ViewContainerPagePool, BottomPanelAdapterPropagatesFocusFailureAndUsesWrapperLocalContent)
{
	auto state = std::make_shared<FakePageState>();
	auto pages = std::make_shared<FakePaneCompositePageHostService>(state);
	ASSERT_TRUE(pages->IsUsable());
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pages->Attach(kContainerId, SideBarHost()).status);
	state->focused = true;
	state->FailInOrder({ FakeStep::RestoreFocus });

	const cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED,
		0, 0, 640, 200, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_NE(nullptr, parent.get());
	workbench::panel::CBottomPanelTool panel({}, pages);
	ASSERT_TRUE(panel.Create(parent.get()));
	ASSERT_TRUE(panel.ApplyActiveContainer(kContainerId));
	EXPECT_EQ(workbench::panel::EBottomPanelPageAttachStatus::Failed,
		panel.AttachActivePage());
	ASSERT_TRUE(state->AttachedHost().has_value());
	EXPECT_EQ(SideBarHost(), *state->AttachedHost());
	EXPECT_TRUE(state->focused);

	ASSERT_EQ(workbench::panel::EBottomPanelPageAttachStatus::Attached,
		panel.AttachActivePage());
	panel.Layout(RECT{ 0, 0, 640, 200 }, 96);
	EXPECT_EQ(0, pages->WrapperBounds().left);
	EXPECT_EQ(34, pages->WrapperBounds().top);
	EXPECT_EQ(640, pages->WrapperBounds().right);
	EXPECT_EQ(200, pages->WrapperBounds().bottom);
	EXPECT_EQ(0, pages->ContentBounds().left);
	EXPECT_EQ(0, pages->ContentBounds().top);
	EXPECT_EQ(640, pages->ContentBounds().right);
	EXPECT_EQ(166, pages->ContentBounds().bottom);
	EXPECT_TRUE(pages->IsPageVisible());
	EXPECT_GT(pages->LayoutNotifications(), 0);
	EXPECT_EQ(1, state->factoryCalls);

	panel.Close();
	EXPECT_TRUE(::IsWindow(parent.get())); // The panel borrows its parent.
}

TEST(ViewContainerPagePool, BottomPanelRepairsAttachmentAfterLayoutExceptionAndDefersNestedClose)
{
	using namespace workbench::panel;
	auto state = std::make_shared<FakePageState>();
	auto pages = std::make_shared<FakePaneCompositePageHostService>(state);
	ASSERT_TRUE(pages->IsUsable());
	const cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED,
		0, 0, 640, 200, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_NE(nullptr, parent.get());
	CBottomPanelTool panel({}, pages);
	ASSERT_TRUE(panel.Create(parent.get()));
	panel.Layout(RECT{ 0, 0, 640, 200 }, 96);
	ASSERT_EQ(containerIds::Terminal, panel.AttachedContainerId());
	ASSERT_TRUE(panel.ApplyActiveContainer(kContainerId));
	pages->OnNextLayout([&] {
		EXPECT_EQ(EBottomPanelPageAttachStatus::Failed, panel.AttachActivePage());
		EXPECT_EQ(EBottomPanelPageDetachStatus::Failed, panel.DetachActivePage());
		EXPECT_FALSE(panel.ApplyActiveContainer(containerIds::Output));
		throw FakeStep::Attach;
	});
	EXPECT_EQ(EBottomPanelPageAttachStatus::Failed, panel.AttachActivePage());
	EXPECT_EQ(kContainerId, panel.ActiveContainerId());
	EXPECT_EQ(containerIds::Terminal, panel.AttachedContainerId());
	EXPECT_FALSE(state->AttachedHost());
	EXPECT_EQ(1, state->factoryCalls);
	ASSERT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	EXPECT_EQ(kContainerId, panel.AttachedContainerId());
	ASSERT_TRUE(state->AttachedHost());
	EXPECT_EQ(layout::EViewContainerLocation::Panel, state->AttachedHost()->Location());

	ASSERT_EQ(EBottomPanelPageDetachStatus::Detached, panel.DetachActivePage());
	pages->OnNextLayout([&] { panel.Close(); });
	EXPECT_EQ(EBottomPanelPageAttachStatus::Closed, panel.AttachActivePage());
	EXPECT_FALSE(panel.AttachedContainerId());
	EXPECT_FALSE(state->AttachedHost());
	EXPECT_TRUE(::IsWindow(parent.get()));
	EXPECT_EQ(0, state->closeCalls); // The retained page still belongs to the pool.
}

TEST(ViewContainerPagePool, BottomPanelRetainsActualDestinationWhenCleanupCannotDetachIt)
{
	using namespace workbench::panel;
	auto state = std::make_shared<FakePageState>();
	auto pages = std::make_shared<FakePaneCompositePageHostService>(state);
	const cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED,
		0, 0, 640, 200, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_NE(nullptr, parent.get());
	CBottomPanelTool panel({}, pages);
	ASSERT_TRUE(panel.Create(parent.get()));
	ASSERT_TRUE(panel.ApplyActiveContainer(kContainerId));
	pages->OnNextLayout([&] {
		state->FailInOrder({ FakeStep::Detach });
		throw FakeStep::Attach;
	});
	EXPECT_EQ(EBottomPanelPageAttachStatus::Failed, panel.AttachActivePage());
	EXPECT_TRUE(state->AllFailuresObserved());
	EXPECT_EQ(kContainerId, panel.AttachedContainerId());
	ASSERT_TRUE(state->AttachedHost());
	EXPECT_EQ(layout::EViewContainerLocation::Panel, state->AttachedHost()->Location());
	EXPECT_EQ(EBottomPanelPageDetachStatus::Detached, panel.DetachActivePage());
	EXPECT_FALSE(panel.AttachedContainerId());
	EXPECT_FALSE(state->AttachedHost());

	ASSERT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	ASSERT_TRUE(pages->Attach(kContainerId, SideBarHost()).Succeeded());
	const auto deactivations = pages->Deactivations();
	EXPECT_EQ(EBottomPanelPageDetachStatus::Detached, panel.DetachActivePage());
	EXPECT_EQ(deactivations, pages->Deactivations());
	EXPECT_EQ(std::optional(SideBarHost()), state->AttachedHost());
}

TEST(ViewContainerPagePool, BottomPanelCallbacksCannotReplaceCommittedSelectionOnReentryOrFailure)
{
	using namespace workbench::panel;
	CBottomPanelTool panel;
	int requests = 0;
	panel.SetContainerSelectionCallback([&](std::string_view requested) -> bool {
		++requests;
		EXPECT_EQ(containerIds::Output, requested);
		EXPECT_FALSE(panel.RequestContainerSelection(containerIds::Terminal));
		panel.SetContainerSelectionCallback({});
		throw FakeStep::Attach;
	});
	EXPECT_FALSE(panel.RequestContainerSelection(containerIds::Output));
	EXPECT_EQ(1, requests);
	EXPECT_EQ(containerIds::Terminal, panel.ActiveContainerId());
	EXPECT_TRUE(panel.RequestContainerSelection(containerIds::Output));
	EXPECT_EQ(containerIds::Output, panel.ActiveContainerId());

	panel.SetOutputSnapshot({ 0, false, "old", {
		{ .channelId = "old", .label = L"Old" },
		{ .channelId = "new", .label = L"New" },
	} });
	panel.SetOutputChannelSelectionCallback([&](const std::string& requested) {
		EXPECT_FALSE(panel.RequestOutputChannelSelection("new"));
		panel.SetOutputChannelSelectionCallback({});
		panel.SetOutputSnapshot({ 0, false, "replacement", {
			{ .channelId = "replacement", .label = L"Replacement" },
		} });
		EXPECT_EQ("new", requested);
		return true;
	});
	EXPECT_TRUE(panel.RequestOutputChannelSelection("new"));
	EXPECT_EQ(std::optional<std::string>("replacement"), panel.SelectedOutputChannelId());
}

TEST(ViewContainerPagePool, RejectsUnsupportedDestinationBeforeCreatingAPage)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	const ViewContainerPageHost panel{ "workbench.parts.panel",
		layout::EViewContainerLocation::Panel, 303 };

	const auto result = pool.Attach(kContainerId, panel);
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::DestinationNotSupported, result.status);
	EXPECT_EQ(EViewContainerPageCleanupOwner::None, result.cleanupOwner);
	EXPECT_EQ(0, state->factoryCalls);
	EXPECT_EQ(0U, pool.Size());
	EXPECT_TRUE(state->Calls().empty());
	EXPECT_EQ(0U, state->parent);
	EXPECT_EQ(0U, state->nestedParent);
}

TEST(ViewContainerPagePool, RejectsUnsupportedDestinationWithoutTouchingAnExistingPage)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	const auto sideBar = SideBarHost();
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, sideBar).status);
	state->focused = true;
	state->ClearCalls();
	const ViewContainerPageHost panel{ "workbench.parts.panel",
		layout::EViewContainerLocation::Panel, 303 };

	const auto result = pool.Attach(kContainerId, panel);
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::DestinationNotSupported, result.status);
	EXPECT_TRUE(state->Calls().empty());
	EXPECT_EQ(std::optional(sideBar), state->AttachedHost());
	EXPECT_EQ(sideBar.NativeParent(), state->parent);
	EXPECT_EQ(sideBar.NativeParent(), state->nestedParent);
	EXPECT_TRUE(state->focused);
	EXPECT_EQ(1, state->factoryCalls);
}

TEST(ViewContainerPagePool, EveryForwardMoveFailureRestoresTheOldAttachmentAndFocus)
{
	const std::vector<std::pair<FakeStep, EViewContainerPagePoolAttachStatus>> failures{
		{ FakeStep::CaptureFocus, EViewContainerPagePoolAttachStatus::FocusCaptureFailed },
		{ FakeStep::Detach, EViewContainerPagePoolAttachStatus::DetachFailed },
		{ FakeStep::Reparent, EViewContainerPagePoolAttachStatus::ReparentFailed },
		{ FakeStep::Attach, EViewContainerPagePoolAttachStatus::AttachFailed },
		{ FakeStep::RestoreFocus, EViewContainerPagePoolAttachStatus::FocusRestoreFailed },
	};
	for (const auto& [step, expectedStatus] : failures) {
		auto state = std::make_shared<FakePageState>();
		auto registry = RegistryWith(state);
		ViewContainerPagePool pool(registry);
		const auto oldHost = SideBarHost();
		ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
			pool.Attach(kContainerId, oldHost).status);
		state->focused = true;
		state->ClearCalls();
		state->FailInOrder({ step });

		const auto result = pool.Attach(kContainerId, AuxiliaryHost());
		EXPECT_EQ(expectedStatus, result.status) << static_cast<int>(step);
		EXPECT_EQ(EViewContainerPageTransitionStage::None, result.rollbackFailedStage);
		ASSERT_TRUE(result.FinalState());
		EXPECT_EQ(EViewContainerPageStableState::Attached, result.FinalState()->State());
		EXPECT_EQ(std::optional(oldHost), result.FinalState()->Host());
		EXPECT_EQ(std::optional(oldHost), state->AttachedHost());
		EXPECT_EQ(oldHost.NativeParent(), state->parent);
		EXPECT_EQ(oldHost.NativeParent(), state->nestedParent);
		EXPECT_TRUE(state->focused);
		EXPECT_EQ(EViewContainerPageCleanupOwner::PagePool, result.cleanupOwner);
		EXPECT_TRUE(state->AllFailuresObserved());
	}
}

TEST(ViewContainerPagePool, RollbackFailureIsExplicitAndLeavesAKnownSingleAttachmentState)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	const auto oldHost = SideBarHost();
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, oldHost).status);
	state->focused = true;
	// Destination Attach fails, then reparenting back to the old host fails.
	state->FailInOrder({ FakeStep::Attach, FakeStep::Reparent });

	const auto result = pool.Attach(kContainerId, AuxiliaryHost());
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::RollbackFailed, result.status);
	EXPECT_EQ(EViewContainerPageTransitionStage::Attach, result.failedStage);
	EXPECT_EQ(EViewContainerPageTransitionStage::Reparent, result.rollbackFailedStage);
	ASSERT_TRUE(result.FinalState());
	EXPECT_EQ(EViewContainerPageStableState::Detached, result.FinalState()->State());
	EXPECT_FALSE(result.FinalState()->Host());
	EXPECT_FALSE(state->AttachedHost());
	EXPECT_EQ(AuxiliaryHost().NativeParent(), state->parent);
	EXPECT_EQ(AuxiliaryHost().NativeParent(), state->nestedParent);
	EXPECT_EQ(EViewContainerPageCleanupOwner::PagePool, result.cleanupOwner);
}

TEST(ViewContainerPagePool, RollbackDetachFailureReportsTheDestinationAsTheStableOwner)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	const auto oldHost = SideBarHost();
	const auto destination = AuxiliaryHost();
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, oldHost).status);
	state->focused = true;
	// Forward focus restore fails after destination attach. Rollback then cannot
	// detach that destination, so callers must not attach another page beside it.
	state->FailInOrder({ FakeStep::RestoreFocus, FakeStep::Detach });

	const auto result = pool.Attach(kContainerId, destination);
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::RollbackFailed, result.status);
	EXPECT_EQ(EViewContainerPageTransitionStage::RestoreFocus, result.failedStage);
	EXPECT_EQ(EViewContainerPageTransitionStage::Detach, result.rollbackFailedStage);
	ASSERT_TRUE(result.FinalState());
	EXPECT_EQ(EViewContainerPageStableState::Attached, result.FinalState()->State());
	EXPECT_EQ(std::optional(destination), result.FinalState()->Host());
	EXPECT_EQ(std::optional(destination), state->AttachedHost());
	EXPECT_EQ(destination.NativeParent(), state->parent);
	EXPECT_EQ(destination.NativeParent(), state->nestedParent);
	EXPECT_FALSE(state->focused);
}

TEST(ViewContainerPagePool, FailedDetachReparentRollsBackTheOldAttachmentAndFocus)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	const auto oldHost = SideBarHost();
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, oldHost).status);
	state->focused = true;
	state->FailInOrder({ FakeStep::Reparent });

	const auto result = pool.Detach(kContainerId);
	EXPECT_EQ(EViewContainerPagePoolDetachStatus::ReparentFailed, result.status);
	EXPECT_EQ(EViewContainerPageTransitionStage::Reparent, result.failedStage);
	EXPECT_EQ(EViewContainerPageTransitionStage::None, result.rollbackFailedStage);
	ASSERT_TRUE(result.FinalState());
	EXPECT_EQ(EViewContainerPageStableState::Attached, result.FinalState()->State());
	EXPECT_EQ(std::optional(oldHost), state->AttachedHost());
	EXPECT_EQ(oldHost.NativeParent(), state->parent);
	EXPECT_EQ(oldHost.NativeParent(), state->nestedParent);
	EXPECT_TRUE(state->focused);
}

TEST(ViewContainerPagePool, StateStagingFailureStopsBeforeNativeWorkAndRemainsRetryable)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	const auto oldHost = SideBarHost();
	const auto destination = AuxiliaryHost();
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, oldHost).status);
	state->focused = true;
	state->ClearCalls();

	ViewContainerPagePoolTestPeer::FailNextStateStaging(pool);
	const auto failedAttach = pool.Attach(kContainerId, destination);
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::InternalFailure, failedAttach.status);
	EXPECT_FALSE(failedAttach.FinalState());
	EXPECT_EQ(EViewContainerPageCleanupOwner::PagePool, failedAttach.cleanupOwner);
	EXPECT_TRUE(state->Calls().empty());
	EXPECT_EQ(std::optional(oldHost), state->AttachedHost());
	EXPECT_EQ(oldHost.NativeParent(), state->parent);
	EXPECT_TRUE(state->focused);

	const auto unchanged = pool.State(kContainerId);
	ASSERT_EQ(EViewContainerPageStateStatus::Found, unchanged.status);
	ASSERT_TRUE(unchanged.Snapshot());
	EXPECT_EQ(EViewContainerPageStableState::Attached, unchanged.Snapshot()->State());
	EXPECT_EQ(std::optional(oldHost), unchanged.Snapshot()->Host());
	EXPECT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, destination).status);

	state->ClearCalls();
	ViewContainerPagePoolTestPeer::FailNextStateStaging(pool);
	const auto failedDetach = pool.Detach(kContainerId);
	EXPECT_EQ(EViewContainerPagePoolDetachStatus::InternalFailure, failedDetach.status);
	EXPECT_FALSE(failedDetach.FinalState());
	EXPECT_EQ(EViewContainerPageCleanupOwner::PagePool, failedDetach.cleanupOwner);
	EXPECT_TRUE(state->Calls().empty());
	EXPECT_EQ(std::optional(destination), state->AttachedHost());
	EXPECT_EQ(destination.NativeParent(), state->parent);

	ViewContainerPagePoolTestPeer::FailNextStateStaging(pool);
	const auto failedState = pool.State(kContainerId);
	EXPECT_EQ(EViewContainerPageStateStatus::InternalFailure, failedState.status);
	EXPECT_FALSE(failedState.Snapshot());
	const auto recoveredState = pool.State(kContainerId);
	ASSERT_EQ(EViewContainerPageStateStatus::Found, recoveredState.status);
	ASSERT_TRUE(recoveredState.Snapshot());
	EXPECT_EQ(std::optional(destination), recoveredState.Snapshot()->Host());
	EXPECT_EQ(EViewContainerPagePoolDetachStatus::Detached, pool.Detach(kContainerId).status);
}

TEST(ViewContainerPagePool, RegistryRejectsInvalidAndDuplicateBatchesAtomically)
{
	auto state = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Registered,
		registry.RegisterBatch({ Descriptor(state, "existing.container") }).status);

	auto invalid = Descriptor(state, "invalid.container", {});
	const auto invalidResult = registry.RegisterBatch(
		{ Descriptor(state, "candidate.container"), std::move(invalid) });
	EXPECT_EQ(EViewContainerPageRegistrationStatus::InvalidDescriptor, invalidResult.status);
	EXPECT_EQ(1U, registry.Size());
	EXPECT_EQ(nullptr, registry.Find("candidate.container"));

	const auto invalidId = registry.RegisterBatch({ Descriptor(state, "") });
	EXPECT_EQ(EViewContainerPageRegistrationStatus::InvalidDescriptor, invalidId.status);
	EXPECT_EQ(1U, registry.Size());

	const auto duplicateBatch = registry.RegisterBatch(
		{ Descriptor(state, "duplicate.container"), Descriptor(state, "duplicate.container") });
	EXPECT_EQ(EViewContainerPageRegistrationStatus::DuplicateContainerId, duplicateBatch.status);
	EXPECT_EQ(1U, registry.Size());
	EXPECT_EQ(nullptr, registry.Find("duplicate.container"));

	const auto duplicateExisting = registry.RegisterBatch({ Descriptor(state, "existing.container") });
	EXPECT_EQ(EViewContainerPageRegistrationStatus::DuplicateContainerId, duplicateExisting.status);
	EXPECT_EQ(1U, registry.Size());
}

TEST(ViewContainerPagePool, ProjectsDeclarativeHostViewsThroughRegisteredProviders)
{
	auto state = std::make_shared<FakePageState>();
	layout::WorkbenchContributionRegistry contributions;
	const std::array containers{ layout::WorkbenchViewContainerDescriptor{
		.id = std::string(kContainerId),
		.title = "Sample",
		.location = layout::EViewContainerLocation::Sidebar,
		.order = 45,
		.icon = "worktree",
		.supportedLocations = { layout::EViewContainerLocation::Sidebar,
			layout::EViewContainerLocation::AuxiliaryBar },
	} };
	const std::array views{ layout::WorkbenchViewDescriptor{
		.id = "sample.view",
		.containerId = std::string(kContainerId),
		.title = "Sample View",
		.order = 10,
		.provider = "sample.provider",
	} };
	ASSERT_TRUE(contributions.RegisterExtensionContributions(containers, views));
	const std::array providers{ HostViewProviderDescriptor{
		.id = "sample.provider",
		.factory = PageFactory(state),
	} };

	const std::array throwingProviders{ HostViewProviderDescriptor{
		.id = "sample.provider",
		.factoryForContainer = [](std::string_view) -> ViewContainerPageFactory {
			throw FactoryFault::Projection;
		},
	} };
	const auto failed = ProjectHostViewPages(contributions.Snapshot(), throwingProviders);
	EXPECT_EQ(EHostViewPageProjectionStatus::Failed, failed.status);
	EXPECT_TRUE(failed.descriptors.empty());
	EXPECT_EQ(0, state->factoryCalls);

	auto projected = ProjectHostViewPages(contributions.Snapshot(), providers);
	ASSERT_EQ(EHostViewPageProjectionStatus::Projected, projected.status);
	ASSERT_EQ(1U, projected.descriptors.size());
	EXPECT_EQ(kContainerId, projected.descriptors.front().ContainerId());
	EXPECT_TRUE(projected.descriptors.front().Supports(
		layout::EViewContainerLocation::AuxiliaryBar));
	ViewContainerPageRegistry registry;
	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered,
		registry.RegisterBatch(std::move(projected.descriptors)).status);
	ViewContainerPagePool pool(registry);
	EXPECT_TRUE(pool.Acquire(kContainerId).Succeeded());
	EXPECT_EQ(1, state->factoryCalls);
	EXPECT_EQ(EViewContainerPagePoolShutdownStatus::Closed, pool.Shutdown().status);
}

TEST(ViewContainerPagePool, HostViewProjectionFailsClosedForUnknownAndDuplicateProviders)
{
	auto state = std::make_shared<FakePageState>();
	layout::WorkbenchContributionRegistry contributions;
	const std::array containers{ layout::WorkbenchViewContainerDescriptor{
		.id = std::string(kContainerId),
		.title = "Sample",
		.location = layout::EViewContainerLocation::Sidebar,
		.order = 45,
		.icon = "worktree",
		.supportedLocations = { layout::EViewContainerLocation::Sidebar },
	} };
	const std::array views{ layout::WorkbenchViewDescriptor{
		.id = "sample.view",
		.containerId = std::string(kContainerId),
		.title = "Sample View",
		.order = 10,
		.provider = "sample.provider",
	} };
	ASSERT_TRUE(contributions.RegisterExtensionContributions(containers, views));
	const auto snapshot = contributions.Snapshot();
	const std::array unknownProviders{ HostViewProviderDescriptor{
		.id = "different.provider",
		.factory = PageFactory(state),
	} };
	EXPECT_EQ(EHostViewPageProjectionStatus::UnknownProvider,
		ProjectHostViewPages(snapshot, unknownProviders).status);
	const std::array duplicateProviders{
		HostViewProviderDescriptor{ .id = "sample.provider", .factory = PageFactory(state) },
		HostViewProviderDescriptor{ .id = "sample.provider", .factory = PageFactory(state) },
	};
	EXPECT_EQ(EHostViewPageProjectionStatus::InvalidProvider,
		ProjectHostViewPages(snapshot, duplicateProviders).status);

	auto duplicateViews = snapshot.Views();
	duplicateViews.emplace_back(layout::WorkbenchViewDescriptor{
		.id = "sample.secondView",
		.containerId = std::string(kContainerId),
		.title = "Second",
		.order = 20,
		.provider = "sample.provider",
	});
	const layout::WorkbenchContributionSnapshot duplicateViewSnapshot{
		snapshot.Revision(), snapshot.Parts(), snapshot.ViewContainers(), std::move(duplicateViews), snapshot.Owners() };
	const std::array providers{ HostViewProviderDescriptor{
		.id = "sample.provider",
		.factory = PageFactory(state),
	} };
	EXPECT_EQ(EHostViewPageProjectionStatus::DuplicateContainerId,
		ProjectHostViewPages(duplicateViewSnapshot, providers).status);
}

TEST(ViewContainerPagePool, InvalidHostDoesNotAcquireOrReparentAPage)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	const ViewContainerPageHost invalid[] = {
		{ "", layout::EViewContainerLocation::Sidebar, 101 },
		{ "workbench.parts.sidebar", static_cast<layout::EViewContainerLocation>(255), 101 },
		{ "workbench.parts.sidebar", layout::EViewContainerLocation::Sidebar, 0 },
	};
	for (const auto& host : invalid) {
		const auto result = pool.Attach(kContainerId, host);
		EXPECT_EQ(EViewContainerPagePoolAttachStatus::InvalidHost, result.status);
		EXPECT_FALSE(result.FinalState());
		EXPECT_EQ(EViewContainerPageCleanupOwner::None, result.cleanupOwner);
	}
	EXPECT_EQ(0, state->factoryCalls);
	EXPECT_EQ(0U, pool.Size());
	const auto accepted = pool.Attach(kContainerId, SideBarHost());
	ASSERT_TRUE(accepted.Succeeded());
	ASSERT_TRUE(accepted.FinalState());
	EXPECT_TRUE(accepted.FinalState()->IsAttachedTo(SideBarHost().NativeParent()));
	EXPECT_FALSE(accepted.FinalState()->IsAttachedTo(AuxiliaryHost().NativeParent()));
}

TEST(ViewContainerPagePool, FactoryExceptionsAndCyclesLeaveNoPublishedPageAndAllowRetry)
{
	auto state = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	ViewContainerPagePool pool(registry);
	int attempts = 0;
	auto descriptor = FactoryDescriptor([&, create = PageFactory(state)] {
		if (++attempts == 1) throw FactoryFault::Creation;
		EXPECT_EQ(0U, pool.Size());
		EXPECT_EQ(EViewContainerPageStateStatus::NotAcquired, pool.State(kContainerId).status);
		EXPECT_EQ(EViewContainerPageAcquireStatus::FactoryFailed, pool.Acquire(kContainerId).status);
		return create();
	});
	ASSERT_TRUE(registry.RegisterBatch({ std::move(descriptor) }).Succeeded());
	const auto failure = pool.Acquire(kContainerId);
	EXPECT_EQ(EViewContainerPageAcquireStatus::FactoryFailed, failure.status);
	EXPECT_EQ(EViewContainerPageCleanupOwner::None, failure.cleanupOwner);
	EXPECT_EQ(nullptr, failure.page);
	EXPECT_EQ(0U, pool.Size());
	const auto retry = pool.Acquire(kContainerId);
	ASSERT_EQ(EViewContainerPageAcquireStatus::Created, retry.status);
	EXPECT_EQ(retry.page, pool.Acquire(kContainerId).page);
	EXPECT_EQ(2, attempts);
	EXPECT_EQ(1, state->factoryCalls);
}

TEST(ViewContainerPagePool, ReplacingFactoryDuringCreationCannotPublishARevokedProduct)
{
	auto original = std::make_shared<FakePageState>();
	auto replacement = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	ViewContainerPagePool pool(registry);
	auto lifetime = std::make_shared<int>(1);
	const std::weak_ptr<int> witness = lifetime;
	auto descriptor = FactoryDescriptor([&, create = PageFactory(original), pin = std::move(lifetime)] {
		EXPECT_TRUE(registry.Remove(kContainerId));
		EXPECT_TRUE(registry.RegisterBatch({ Descriptor(replacement) }).Succeeded());
		EXPECT_EQ(pin, witness.lock());
		return create();
	});
	ASSERT_TRUE(registry.RegisterBatch({ std::move(descriptor) }).Succeeded());

	const auto stale = pool.Acquire(kContainerId);
	EXPECT_EQ(EViewContainerPageAcquireStatus::FactoryFailed, stale.status);
	EXPECT_EQ(EViewContainerPageCleanupOwner::PageDestructor, stale.cleanupOwner);
	EXPECT_EQ(nullptr, stale.page);
	EXPECT_TRUE(witness.expired());
	EXPECT_EQ(0U, pool.Size());
	EXPECT_EQ(1, original->closeCalls);
	EXPECT_EQ(1, original->destructCalls);
	EXPECT_EQ(0, original->livePages);
	ASSERT_TRUE(pool.Acquire(kContainerId).Succeeded());
	EXPECT_EQ(1, replacement->factoryCalls);
	EXPECT_EQ(1, replacement->livePages);
}

TEST(ViewContainerPagePool, ShutdownInsideFactoryClosesItsUnpublishedProductExactlyOnce)
{
	auto state = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	ViewContainerPagePool pool(registry);
	auto descriptor = FactoryDescriptor([&, create = PageFactory(state)] {
		auto page = create();
		EXPECT_EQ(EViewContainerPagePoolShutdownStatus::Closed, pool.Shutdown().status);
		return page;
	});
	ASSERT_TRUE(registry.RegisterBatch({ std::move(descriptor) }).Succeeded());
	const auto result = pool.Acquire(kContainerId);
	EXPECT_EQ(EViewContainerPageAcquireStatus::PoolClosed, result.status);
	EXPECT_EQ(EViewContainerPageCleanupOwner::PageDestructor, result.cleanupOwner);
	EXPECT_EQ(nullptr, result.page);
	EXPECT_EQ(0U, pool.Size());
	EXPECT_EQ(EViewContainerPagePoolShutdownStatus::AlreadyClosed, pool.Shutdown().status);
	EXPECT_EQ(1, state->closeCalls);
	EXPECT_EQ(1, state->destructCalls);
	EXPECT_EQ(0, state->livePages);
}

TEST(ViewContainerPagePool, InvalidFactoryProductIsClosedAndDestroyedWithoutPoolOwnership)
{
	auto state = std::make_shared<FakePageState>();
	ViewContainerPageRegistry registry;
	auto descriptor = FactoryDescriptor([state]() -> std::unique_ptr<IViewContainerPage> {
		++state->factoryCalls;
		return std::make_unique<FakePage>(state, "wrong.container");
	});
	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered,
		registry.RegisterBatch({ std::move(descriptor) }).status);
	ViewContainerPagePool pool(registry);

	const auto result = pool.Acquire(kContainerId);
	EXPECT_EQ(EViewContainerPageAcquireStatus::InvalidPage, result.status);
	EXPECT_EQ(EViewContainerPageCleanupOwner::PageDestructor, result.cleanupOwner);
	EXPECT_EQ(1, state->closeCalls);
	EXPECT_EQ(1, state->destructCalls);
	EXPECT_EQ(0, state->livePages);
	EXPECT_EQ(0U, pool.Size());
}

TEST(ViewContainerPagePool, CloseIsExactlyOnceAndHostValuesAreNeverOwned)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	ASSERT_EQ(EViewContainerPagePoolAttachStatus::Attached,
		pool.Attach(kContainerId, SideBarHost()).status);

	state->BeforeClose([&] {
		const auto duringClose = pool.Acquire(kContainerId);
		EXPECT_EQ(EViewContainerPageAcquireStatus::PageClosed, duringClose.status);
		EXPECT_EQ(nullptr, duringClose.page);
		EXPECT_EQ(EViewContainerPagePoolCloseStatus::AlreadyClosed, pool.Close(kContainerId).status);
		const auto observed = pool.State(kContainerId);
		ASSERT_TRUE(observed.Snapshot());
		EXPECT_EQ(EViewContainerPageStableState::Closed, observed.Snapshot()->State());
		EXPECT_FALSE(observed.Snapshot()->Host());
	});
	const auto first = pool.Close(kContainerId);
	EXPECT_EQ(EViewContainerPagePoolCloseStatus::Closed, first.status);
	ASSERT_TRUE(first.FinalState());
	EXPECT_EQ(EViewContainerPageStableState::Closed, first.FinalState()->State());
	EXPECT_EQ(EViewContainerPageCleanupOwner::None, first.cleanupOwner);
	EXPECT_EQ(1, state->closeCalls);
	EXPECT_EQ(1, state->destructCalls);
	EXPECT_EQ(0, state->livePages);

	EXPECT_EQ(EViewContainerPagePoolCloseStatus::AlreadyClosed, pool.Close(kContainerId).status);
	EXPECT_EQ(EViewContainerPagePoolShutdownStatus::Closed, pool.Shutdown().status);
	EXPECT_EQ(1, state->closeCalls);
	EXPECT_EQ(1, state->destructCalls);
}

TEST(ViewContainerPagePool, FailedCloseStillFinalizesOnceThroughThePageDestructor)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	ASSERT_TRUE(pool.Acquire(kContainerId).Succeeded());
	state->FailInOrder({ FakeStep::Close });

	const auto result = pool.Close(kContainerId);
	EXPECT_EQ(EViewContainerPagePoolCloseStatus::CloseFailed, result.status);
	EXPECT_EQ(EViewContainerPageCleanupOwner::PageDestructor, result.cleanupOwner);
	EXPECT_EQ(1, state->closeCalls);
	EXPECT_EQ(1, state->destructCalls);
	EXPECT_EQ(0, state->livePages);
	EXPECT_EQ(EViewContainerPagePoolCloseStatus::AlreadyClosed, pool.Close(kContainerId).status);
	EXPECT_EQ(1, state->closeCalls);
}

TEST(ViewContainerPagePool, RevokedFactoryReleaseAllowsFreshGenerationAfterCloseFailure)
{
	auto state = std::make_shared<FakePageState>();
	auto registry = RegistryWith(state);
	ViewContainerPagePool pool(registry);
	ASSERT_TRUE(pool.Acquire(kContainerId).Succeeded());
	EXPECT_FALSE(pool.Release(kContainerId));
	EXPECT_EQ(0, state->closeCalls);
	state->FailInOrder({ FakeStep::Close });
	ASSERT_TRUE(registry.Remove(kContainerId));
	ASSERT_TRUE(pool.Release(kContainerId));
	EXPECT_EQ(1, state->closeCalls);
	EXPECT_EQ(1, state->destructCalls);
	EXPECT_EQ(0U, pool.Size());
	EXPECT_TRUE(pool.Release(kContainerId));
	ASSERT_TRUE(registry.RegisterBatch({ Descriptor(state) }).Succeeded());
	ASSERT_TRUE(pool.Acquire(kContainerId).Succeeded());
	EXPECT_EQ(2, state->factoryCalls);
	EXPECT_EQ(1, state->livePages);
}

} // namespace
} // namespace workbench::viewcontainer
