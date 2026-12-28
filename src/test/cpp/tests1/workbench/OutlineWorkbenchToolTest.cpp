/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "cxx/WindowMessage.hpp"
#include "cxx/ResourceHolder.hpp"

#include "env/ShareDataTestSuite.hpp"
#include "outline/CDlgFuncList.h"
#include "outline/CFuncInfo.h"
#include "outline/CFuncInfoArr.h"
#include "sakura_rc.h"
#include "workbench/outline/COutlineWorkbenchTool.h"
#include "workbench/outline/OutlineParserWorker.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace workbench::outline {
namespace {

template <class T>
size_t AppendTemplateValue( std::vector<std::byte>& data, T value )
{
	const size_t offset = data.size();
	const auto* bytes = reinterpret_cast<const std::byte*>(&value);
	data.insert( data.end(), bytes, bytes + sizeof(value) );
	return offset;
}

void AppendTemplateString( std::vector<std::byte>& data, const wchar_t* value )
{
	do {
		AppendTemplateValue<WORD>( data, static_cast<WORD>(*value) );
	} while( *value++ != L'\0' );
}

void AlignTemplateDword( std::vector<std::byte>& data )
{
	while( (reinterpret_cast<std::uintptr_t>(data.data()) + data.size()) % 4u != 0u ){
		data.push_back(std::byte{});
	}
}

class TemplateItemOffsets final {
public:
	TemplateItemOffsets( size_t style, size_t exStyle )
		: m_style(style)
		, m_exStyle(exStyle)
	{
	}

	[[nodiscard]] size_t Style() const noexcept { return m_style; }
	[[nodiscard]] size_t ExStyle() const noexcept { return m_exStyle; }

private:
	size_t m_style;
	size_t m_exStyle;
};

TemplateItemOffsets AppendStandardTemplateItem(
	std::vector<std::byte>& data, WORD id, DWORD style, DWORD exStyle )
{
	AlignTemplateDword(data);
	const size_t styleOffset = AppendTemplateValue<DWORD>(data, style);
	const size_t exStyleOffset = AppendTemplateValue<DWORD>(data, exStyle);
	for( int i = 0; i < 4; ++i ) AppendTemplateValue<short>(data, 0);
	AppendTemplateValue<WORD>(data, id);
	AppendTemplateValue<WORD>(data, 0xffff);
	AppendTemplateValue<WORD>(data, 0x0080);
	AppendTemplateString(data, L"");
	AppendTemplateValue<WORD>(data, 0);
	return TemplateItemOffsets(styleOffset, exStyleOffset);
}

template <class T>
T ReadTemplateValue( const std::vector<std::byte>& data, size_t offset )
{
	T value{};
	std::memcpy( &value, data.data() + offset, sizeof(value) );
	return value;
}

std::shared_ptr<const OutlineDocumentSnapshot> MakeWorkerSnapshot(
	std::uint64_t identity, std::uint64_t version )
{
	auto snapshot = std::make_shared<OutlineDocumentSnapshot>(OutlineDocumentSnapshot::Metadata{
		.documentVersion = { identity, version },
		.filePath = L"worker-fixture.cpp"
	});
	EXPECT_TRUE(snapshot->AppendLine(L"int value;\r\n"));
	return snapshot;
}

class BlockingOutlineParser final {
public:
	explicit BlockingOutlineParser( bool cancellationResponsive = true ) noexcept
		: m_cancellationResponsive(cancellationResponsive)
	{
	}

	OutlineParserWorker::ParseFunction Function()
	{
		return [this](
			const OutlineDocumentSnapshot& snapshot,
			int outlineType,
			int listType,
			const OutlineParserWorker::CancelToken& cancelToken ) {
				{
					std::lock_guard lock(m_mutex);
					++m_callCount;
					m_callsChanged.notify_all();
				}
				std::unique_lock lock(m_mutex);
			while( !m_release && (!m_cancellationResponsive || !cancelToken->load(std::memory_order_acquire)) ) {
				m_callsChanged.wait_for(lock, std::chrono::milliseconds(5));
			}
			lock.unlock();
			const auto version = snapshot.metadata.documentVersion.Version();
			std::vector<OutlineSymbolDto> symbols;
			symbols.emplace_back(static_cast<int>(version + 1), 1,
				version == 3 ? L"latest" : L"stale", L"", FL_OBJ_FUNCTION, 0);
			OutlineParseResult result(snapshot, outlineType, listType, std::move(symbols));
				{
					std::lock_guard returnLock(m_mutex);
					++m_returnCount;
				}
				m_callsChanged.notify_all();
				return result;
			};
	}

	bool WaitForCalls( int expected )
	{
		std::unique_lock lock(m_mutex);
		return m_callsChanged.wait_for(lock, std::chrono::seconds(2), [this, expected] {
			return m_callCount >= expected;
		});
	}

	void Release()
	{
		{
			std::lock_guard lock(m_mutex);
			m_release = true;
		}
		m_callsChanged.notify_all();
	}

	bool WaitForReturns( int expected )
	{
		std::unique_lock lock(m_mutex);
		return m_callsChanged.wait_for(lock, std::chrono::seconds(2), [this, expected] {
			return m_returnCount >= expected;
		});
	}

private:
	std::mutex m_mutex;
	std::condition_variable m_callsChanged;
	int m_callCount = 0;
	int m_returnCount = 0;
	bool m_release = false;
	bool m_cancellationResponsive = true;
};

class MessageOnlyWindow final {
public:
	MessageOnlyWindow()
		: m_window(::CreateWindowExW(
			0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, HWND_MESSAGE, nullptr,
			::GetModuleHandleW(nullptr), nullptr))
	{
	}

	~MessageOnlyWindow() { Drain(); }

	[[nodiscard]] cxx::WindowMessage::Handle Get() const noexcept { return m_window.get(); }

	void Drain() const noexcept
	{
		if (!m_window) return;
		MSG message{};
		while( ::PeekMessageW(&message, m_window.get(), 0, 0, PM_REMOVE) != FALSE ) {}
	}

private:
	cxx::ResourceHolder<&::DestroyWindow> m_window;
};

bool WaitForWorkerIdle( OutlineParserWorker& worker, std::uint64_t expectedTerminalCount = 1 )
{
	for( int attempt = 0; attempt < 400; ++attempt ) {
		const auto state = worker.GetStateSnapshot();
		const auto terminalCount = state.completedCount + state.cancelledCount + state.failedCount;
		if( !state.active && !state.pending && terminalCount >= expectedTerminalCount ) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return false;
}

bool WaitForPostedResult( OutlineParserWorker& worker )
{
	for( int attempt = 0; attempt < 400; ++attempt ) {
		const auto state = worker.GetStateSnapshot();
		if( state.resultPending && state.resultMessagePosted ) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return false;
}

TEST(OutlineWorkbenchTool, LifecycleHasExplicitTerminalState)
{
	auto state = OutlineToolLifecycle::Idle;
	EXPECT_EQ( OutlineToolLifecycle::Idle,
		AdvanceOutlineToolLifecycle(state, OutlineToolEvent::Activate) );
	state = AdvanceOutlineToolLifecycle( state, OutlineToolEvent::Create );
	EXPECT_EQ( OutlineToolLifecycle::Inactive, state );
	EXPECT_EQ( OutlineToolLifecycle::Inactive,
		AdvanceOutlineToolLifecycle(state, OutlineToolEvent::Create) );
	state = AdvanceOutlineToolLifecycle( state, OutlineToolEvent::Activate );
	EXPECT_EQ( OutlineToolLifecycle::Active, state );
	state = AdvanceOutlineToolLifecycle( state, OutlineToolEvent::Deactivate );
	EXPECT_EQ( OutlineToolLifecycle::Inactive, state );
	state = AdvanceOutlineToolLifecycle( state, OutlineToolEvent::Close );
	EXPECT_EQ( OutlineToolLifecycle::Closed, state );
	for( const auto event : { OutlineToolEvent::Create, OutlineToolEvent::Activate,
		OutlineToolEvent::Deactivate, OutlineToolEvent::Close } ) {
		EXPECT_EQ( OutlineToolLifecycle::Closed, AdvanceOutlineToolLifecycle(state, event) );
	}
}

TEST(OutlineWorkbenchTool, GeometryClampsInvalidBoundsAndDefaultsDpi)
{
	const OutlineToolLayout layout(RECT{ -20, -10, -40, -30 }, 0);
	const RECT empty{};
	EXPECT_TRUE(::EqualRect(&empty, &layout.Bounds()));
	EXPECT_EQ(96u, layout.Dpi());
}

TEST(OutlineWorkbenchTool, GeometryPreservesHostCoordinatesAtPerMonitorDpi)
{
	const RECT expected{ 3, 31, 403, 731 };
	const OutlineToolLayout layout(expected, 192);
	EXPECT_TRUE(::EqualRect(&expected, &layout.Bounds()));
	EXPECT_EQ(192u, layout.Dpi());
}

class OutlineToolHost : public testing::Test, public env::ShareDataTestSuite {
protected:
	static void SetUpTestSuite() { SetUpShareData(); }
	static void TearDownTestSuite() { TearDownShareData(); }
};

TEST_F(OutlineToolHost, LazyHostWithoutAViewNeverPublishesAnOutline)
{
	MessageOnlyWindow page;
	ASSERT_NE(nullptr, page.Get());
	CDlgFuncList dialog;
	COutlineWorkbenchTool tool(dialog);
	ASSERT_TRUE(tool.Create(page.Get()));
	EXPECT_FALSE(dialog.RequestWorkbenchOutline(OUTLINE_CPP, true));
	EXPECT_FALSE(dialog.HasCurrentWorkbenchModel());
	EXPECT_EQ(0u, dialog.GetWorkbenchModelGeneration());
	EXPECT_EQ(0u, dialog.GetWorkbenchReparseCount());
	tool.Close();
	EXPECT_EQ(OutlineWorkerTerminal::Closed, dialog.GetLastWorkbenchTerminal());
	EXPECT_EQ(0u, dialog.GetLastWorkbenchTimings().TotalUs());
	EXPECT_EQ(0u, dialog.GetLastWorkbenchTimings().NativeCommitUs());
	EXPECT_FALSE(dialog.RequestWorkbenchOutline(OUTLINE_CPP));
	EXPECT_EQ(0u, dialog.GetWorkbenchModelGeneration());
}

TEST_F(OutlineToolHost, OnlyTheAttachedPageMayCloseTheLazyDialog)
{
	MessageOnlyWindow page;
	MessageOnlyWindow other;
	ASSERT_NE(nullptr, page.Get());
	ASSERT_NE(nullptr, other.Get());
	CDlgFuncList dialog;
	COutlineWorkbenchTool tool(dialog);
	EXPECT_FALSE(tool.Create(nullptr));
	EXPECT_FALSE(dialog.IsWorkbenchMode());
	ASSERT_TRUE(tool.Create(page.Get()));
	EXPECT_TRUE(tool.Create(page.Get()));
	EXPECT_FALSE(tool.Create(other.Get()));
	EXPECT_EQ(nullptr, tool.GetHwnd());
	EXPECT_TRUE(dialog.IsWorkbenchMode());
	{
		COutlineWorkbenchTool second(dialog);
		EXPECT_FALSE(second.Create(other.Get()));
	}
	EXPECT_TRUE(dialog.IsWorkbenchMode());
	tool.Layout(RECT{ 1, 2, 50, 99 }, 144);
	EXPECT_EQ(144u, tool.GetLayout().Dpi());
	tool.Close();
	tool.Close();
	EXPECT_EQ(OutlineToolLifecycle::Closed, tool.GetLifecycle());
	EXPECT_FALSE(dialog.IsWorkbenchMode());
	EXPECT_FALSE(tool.Create(page.Get()));
	COutlineWorkbenchTool replacement(dialog);
	EXPECT_TRUE(replacement.Create(other.Get()));
}

TEST(OutlineWorkbenchTool, CreatedInactiveDialogIsVisibleWithoutActivation)
{
	// A SHOW_RELOAD can create the child after the visible host's previous layout.
	// Visibility is independent from keyboard activation so editor focus is retained.
	EXPECT_FALSE( ShouldShowOutlineDialog(OutlineToolLifecycle::Idle) );
	EXPECT_TRUE( ShouldShowOutlineDialog(OutlineToolLifecycle::Inactive) );
	EXPECT_TRUE( ShouldShowOutlineDialog(OutlineToolLifecycle::Active) );
	EXPECT_FALSE( ShouldShowOutlineDialog(OutlineToolLifecycle::Closed) );
}

TEST(OutlineWorkbenchTool, ReloadRelayoutRequiresSuccessfulVisibleChildCreation)
{
	EXPECT_FALSE( ShouldRelayoutOutlineAfterReload(false, true, true) );
	EXPECT_FALSE( ShouldRelayoutOutlineAfterReload(true, false, true) );
	EXPECT_FALSE( ShouldRelayoutOutlineAfterReload(true, true, false) );
	EXPECT_TRUE( ShouldRelayoutOutlineAfterReload(true, true, true) );
}

TEST(OutlineRefreshScheduler, BurstEditsCaptureAndSubmitOnlyLatestVersion)
{
	OutlineRefreshScheduler scheduler;
	int armCount = 0;
	int killCount = 0;
	int refreshCount = 0;
	int closedCount = 0;
	auto arm = [&](std::uint64_t) { ++armCount; return true; };
	auto kill = [&](std::uint64_t) { ++killCount; };
	auto refresh = [&] { ++refreshCount; };
	auto closed = [&] { ++closedCount; };

	EXPECT_EQ(OutlineRefreshScheduleResult::Armed,
		scheduler.NotifyChange(true, true, {3, 17}, arm, kill, refresh, closed));
	EXPECT_EQ(OutlineRefreshScheduleResult::Armed,
		scheduler.NotifyChange(true, true, {3, 18}, arm, kill, refresh, closed));
	EXPECT_EQ(OutlineRefreshScheduleResult::Armed,
		scheduler.NotifyChange(true, true, {3, 19}, arm, kill, refresh, closed));
	EXPECT_EQ(3, armCount);
	EXPECT_EQ(2, killCount);
	EXPECT_EQ(0, refreshCount);
	EXPECT_TRUE(scheduler.CanReuse(false, OUTLINE_CPP, OUTLINE_CPP,
		{}, 0, {3, 19}));
	EXPECT_FALSE(scheduler.CanReuse(false, OUTLINE_CPP, OUTLINE_CPP,
		{}, 0, {3, 18}));

	const auto timerToken = scheduler.TimerToken();
	EXPECT_NE(0u, timerToken);
	EXPECT_TRUE(scheduler.ConsumeTimer(timerToken, true, true, {3, 19}, kill, refresh));
	EXPECT_EQ(3, killCount);
	EXPECT_EQ(1, refreshCount);
	EXPECT_EQ(0, closedCount);
	EXPECT_FALSE(scheduler.IsTimerArmed());
}

TEST(OutlineRefreshScheduler, StopAndDocumentSwitchRejectOldCallback)
{
	OutlineRefreshScheduler scheduler;
	int killCount = 0;
	int refreshCount = 0;
	auto kill = [&](std::uint64_t) { ++killCount; };
	auto refresh = [&] { ++refreshCount; };
	EXPECT_EQ(OutlineRefreshScheduleResult::Armed,
		scheduler.NotifyChange(true, true, {7, 1}, [](std::uint64_t) { return true; },
			kill, refresh, [] {}));
	const auto oldTimerToken = scheduler.TimerToken();
	EXPECT_EQ((OutlineDocumentVersion{7, 1}), scheduler.TimerVersion());
	scheduler.Stop(kill);
	EXPECT_FALSE(scheduler.TimerVersion().IsValid());
	EXPECT_EQ(1, killCount);
	EXPECT_FALSE(scheduler.ConsumeTimer(oldTimerToken, true, true, {7, 1}, kill, refresh));
	EXPECT_EQ(0, refreshCount);

	EXPECT_EQ(OutlineRefreshScheduleResult::Armed,
		scheduler.NotifyChange(true, true, {8, 0}, [](std::uint64_t) { return true; },
			kill, refresh, [] {}));
	const auto currentTimerToken = scheduler.TimerToken();
	ASSERT_NE(oldTimerToken, currentTimerToken);
	// A WM_TIMER queued before Stop must not consume or shorten the new document's debounce.
	EXPECT_FALSE(scheduler.ConsumeTimer(oldTimerToken, true, true, {8, 0}, kill, refresh));
	EXPECT_TRUE(scheduler.IsTimerArmed());
	EXPECT_EQ((OutlineDocumentVersion{8, 0}), scheduler.TimerVersion());
	EXPECT_EQ(1, killCount);
	EXPECT_EQ(0, refreshCount);
	EXPECT_TRUE(scheduler.ConsumeTimer(currentTimerToken, true, true, {8, 0}, kill, refresh));
	EXPECT_EQ(2, killCount);
	EXPECT_EQ(1, refreshCount);
}

TEST(OutlineRefreshScheduler, TimerFailureFallsBackExactlyOnce)
{
	OutlineRefreshScheduler scheduler;
	int immediateCount = 0;
	int closedCount = 0;
	EXPECT_EQ(OutlineRefreshScheduleResult::ImmediateFallback,
		scheduler.NotifyChange(true, true, {5, 4}, [](std::uint64_t) { return false; },
			[](std::uint64_t) {}, [&] { ++immediateCount; }, [&] { ++closedCount; }));
	EXPECT_EQ(1, immediateCount);
	EXPECT_EQ(0, closedCount);
	EXPECT_FALSE(scheduler.IsTimerArmed());
}

TEST(OutlineRefreshScheduler, ThrowingArmRetiresTheTokenBeforeFallback)
{
	OutlineRefreshScheduler scheduler;
	std::uint64_t installed = 0;
	std::uint64_t retired = 0;
	int immediate = 0;
	EXPECT_EQ(OutlineRefreshScheduleResult::ImmediateFallback,
		scheduler.NotifyChange(true, true, {5, 4}, [&](std::uint64_t token) -> bool {
			installed = token;
			throw std::runtime_error("after registration");
		}, [&](std::uint64_t token) {
			EXPECT_FALSE(scheduler.IsTimerArmed());
			retired = token;
		}, [&] {
			EXPECT_EQ(installed, retired);
			EXPECT_EQ(0u, scheduler.TimerToken());
			++immediate;
		}, [] { ADD_FAILURE(); }));
	EXPECT_NE(0u, installed);
	EXPECT_EQ(1, immediate);
	EXPECT_FALSE(scheduler.ConsumeTimer(installed, true, true, {5, 4},
		[](std::uint64_t) { ADD_FAILURE(); }, [] { ADD_FAILURE(); }));
}

TEST(OutlineWorkbenchTool, NestedExplorerViewUsesSideBarBackgroundForEverySurface)
{
	auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	palette = palette.WithColors({
		{ theme::ColorRole::Panel, { 0x10, 0x20, 0x30 } },
		{ theme::ColorRole::SideBar, { 0x40, 0x50, 0x60 } },
	});
	EXPECT_EQ(palette.Color(theme::ColorRole::SideBar).ToColorRef(), OutlineBackgroundColor(palette));
}

TEST(OutlineWorkbenchTool, SymbolKindsUseCanonicalCodiconImageSlots)
{
	EXPECT_EQ(10, CDlgFuncList::WorkbenchSymbolImageCount());
	EXPECT_EQ(0, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_DEFINITION));
	EXPECT_EQ(1, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_DECLARE));
	EXPECT_EQ(2, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_FUNCTION));
	EXPECT_EQ(3, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_CLASS));
	EXPECT_EQ(4, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_STRUCT));
	EXPECT_EQ(4, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_UNION));
	EXPECT_EQ(5, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_ENUM));
	EXPECT_EQ(6, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_NAMESPACE));
	EXPECT_EQ(7, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_INTERFACE));
	EXPECT_EQ(8, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_GLOBAL));
	EXPECT_EQ(9, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_ELEMENT_MAX));
	EXPECT_EQ(2, CDlgFuncList::WorkbenchSymbolImageIndex(FL_OBJ_FUNCTION | FUNCINFO_NOCLIPTEXT));
}

TEST(OutlineWorkbenchTool, SymbolImageSlotsResolveToCodiconNames)
{
	EXPECT_EQ(L"symbol-misc", CDlgFuncList::WorkbenchSymbolCodiconName(0));
	EXPECT_EQ(L"symbol-method", CDlgFuncList::WorkbenchSymbolCodiconName(1));
	EXPECT_EQ(L"symbol-function", CDlgFuncList::WorkbenchSymbolCodiconName(2));
	EXPECT_EQ(L"symbol-class", CDlgFuncList::WorkbenchSymbolCodiconName(3));
	EXPECT_EQ(L"symbol-structure", CDlgFuncList::WorkbenchSymbolCodiconName(4));
	EXPECT_EQ(L"symbol-enum", CDlgFuncList::WorkbenchSymbolCodiconName(5));
	EXPECT_EQ(L"symbol-namespace", CDlgFuncList::WorkbenchSymbolCodiconName(6));
	EXPECT_EQ(L"symbol-interface", CDlgFuncList::WorkbenchSymbolCodiconName(7));
	EXPECT_EQ(L"symbol-variable", CDlgFuncList::WorkbenchSymbolCodiconName(8));
	EXPECT_EQ(L"symbol-property", CDlgFuncList::WorkbenchSymbolCodiconName(9));
	EXPECT_EQ(L"symbol-misc", CDlgFuncList::WorkbenchSymbolCodiconName(99));
}

TEST(OutlineWorkbenchTool, ChildGeometryExactlyFillsClientWithoutBorder)
{
	EXPECT_EQ((OutlineChildLayout{RECT{0, 0, 640, 360}, false}),
		MakeOutlineChildLayout(640, 360));
	EXPECT_EQ((OutlineChildLayout{RECT{0, 0, 0, 0}, false}),
		MakeOutlineChildLayout(-10, -20));
}

TEST(OutlineWorkbenchTool, DocumentEditsRollToAFreshIdentityOrFailClosed)
{
	constexpr auto limit = (std::numeric_limits<std::uint64_t>::max)();
	std::uint64_t lastIdentity = limit - 1;
	const OutlineDocumentVersion previous{lastIdentity, limit - 1};
	const auto finalRevision = previous.Edited(lastIdentity);
	EXPECT_EQ((OutlineDocumentVersion{limit - 1, limit}), finalRevision);
	EXPECT_EQ(limit - 1, lastIdentity);
	const auto fresh = finalRevision.Edited(lastIdentity);
	EXPECT_EQ((OutlineDocumentVersion{limit, 0}), fresh);
	EXPECT_EQ(limit, lastIdentity);
	EXPECT_FALSE((OutlineDocumentVersion{limit, limit}).Edited(lastIdentity).IsValid());
	EXPECT_FALSE(OutlineDocumentVersion::Fresh(lastIdentity).IsValid());
	EXPECT_FALSE(OutlineDocumentVersion{}.Edited(lastIdentity).IsValid());
	EXPECT_EQ(limit, lastIdentity);
}

TEST(OutlineWorkbenchTool, TwentyCollapseReopenCyclesRetainCachedModelWithoutRefresh)
{
	OutlineRefreshCoordinator coordinator;
	constexpr OutlineDocumentVersion document{1, 7};
	coordinator.AdoptCommitted(document);
	for( int cycle = 0; cycle < 20; ++cycle ){
		coordinator.SetVisible(false);
		EXPECT_TRUE(coordinator.Snapshot().hasCommittedModel);
		coordinator.SetVisible(true);
		EXPECT_EQ(OutlineRefreshRequestStatus::Cached, coordinator.Request(document).status);
	}

	const auto snapshot = coordinator.Snapshot();
	EXPECT_TRUE(snapshot.visible);
	EXPECT_TRUE(snapshot.hasCommittedModel);
	EXPECT_EQ(document, snapshot.committedVersion);
	EXPECT_EQ(0u, snapshot.startedCount);
	EXPECT_EQ(20u, snapshot.cachedCount);
}

TEST(OutlineWorkbenchTool, RefreshStartsOncePerDocumentVersionAndDeduplicatesInFlightWork)
{
	OutlineRefreshCoordinator coordinator;
	constexpr OutlineDocumentVersion firstVersion{4, 10};
	const auto first = coordinator.Request(firstVersion);
	ASSERT_EQ(OutlineRefreshRequestStatus::Started, first.status);
	const auto duplicate = coordinator.Request(firstVersion);
	EXPECT_EQ(OutlineRefreshRequestStatus::InFlight, duplicate.status);
	EXPECT_EQ(first.generation, duplicate.generation);
	EXPECT_EQ(OutlineRefreshCompletion::Committed,
		coordinator.Complete(first.generation, true, firstVersion));
	EXPECT_EQ(OutlineRefreshRequestStatus::Cached, coordinator.Request(firstVersion).status);

	constexpr OutlineDocumentVersion secondVersion{4, 11};
	const auto second = coordinator.Request(secondVersion);
	ASSERT_EQ(OutlineRefreshRequestStatus::Started, second.status);
	EXPECT_EQ(OutlineRefreshRequestStatus::InFlight, coordinator.Request(secondVersion).status);
	EXPECT_EQ(OutlineRefreshCompletion::Committed,
		coordinator.Complete(second.generation, true, secondVersion));

	const auto snapshot = coordinator.Snapshot();
	EXPECT_EQ(2u, snapshot.startedCount);
	EXPECT_EQ(2u, snapshot.committedCount);
	EXPECT_EQ(2u, snapshot.deduplicatedCount);
}

TEST(OutlineWorkbenchTool, SupersededAndDocumentChangedGenerationsAreDiscarded)
{
	OutlineRefreshCoordinator coordinator;
	constexpr OutlineDocumentVersion firstVersion{9, 1};
	constexpr OutlineDocumentVersion secondVersion{9, 2};
	const auto first = coordinator.Request(firstVersion);
	const auto second = coordinator.Request(secondVersion);
	ASSERT_EQ(OutlineRefreshRequestStatus::Started, first.status);
	ASSERT_EQ(OutlineRefreshRequestStatus::Started, second.status);
	EXPECT_EQ(OutlineRefreshCompletion::Stale,
		coordinator.Complete(first.generation, true, firstVersion));
	EXPECT_TRUE(coordinator.Snapshot().refreshInFlight);
	EXPECT_EQ(OutlineRefreshCompletion::Committed,
		coordinator.Complete(second.generation, true, secondVersion));

	constexpr OutlineDocumentVersion thirdVersion{9, 3};
	constexpr OutlineDocumentVersion changedWhileParsing{9, 4};
	const auto third = coordinator.Request(thirdVersion);
	ASSERT_EQ(OutlineRefreshRequestStatus::Started, third.status);
	EXPECT_EQ(OutlineRefreshCompletion::Stale,
		coordinator.Complete(third.generation, true, changedWhileParsing));
	const auto stale = coordinator.Snapshot();
	EXPECT_FALSE(stale.refreshInFlight);
	EXPECT_TRUE(stale.hiddenRefreshPending);
	EXPECT_EQ(changedWhileParsing, stale.pendingVersion);
	EXPECT_EQ(secondVersion, stale.committedVersion);
}

TEST(OutlineWorkbenchTool, HiddenVersionChangeDefersWorkUntilVisibleAndCloseIsTerminal)
{
	OutlineRefreshCoordinator coordinator;
	coordinator.AdoptCommitted({12, 1});
	coordinator.SetVisible(false);
	EXPECT_EQ(OutlineRefreshRequestStatus::HiddenPending,
		coordinator.Request({12, 2}).status);
	EXPECT_EQ(0u, coordinator.Snapshot().startedCount);
	coordinator.SetVisible(true);
	EXPECT_EQ(OutlineRefreshRequestStatus::Started, coordinator.Request({12, 2}).status);
	coordinator.Close();
	EXPECT_EQ(OutlineRefreshRequestStatus::Closed, coordinator.Request({12, 3}).status);
	EXPECT_EQ(OutlineRefreshCompletion::Closed, coordinator.Complete(1, true, {12, 3}));
}

TEST(OutlineWorkbenchTool, NativeOutlineControlsAreBornWithoutNonClientBorders)
{
	std::vector<std::byte> dialog;
	dialog.reserve(256);
	AppendTemplateValue<DWORD>(dialog, WS_POPUP);
	AppendTemplateValue<DWORD>(dialog, 0);
	AppendTemplateValue<WORD>(dialog, 2);
	for( int i = 0; i < 4; ++i ) AppendTemplateValue<short>(dialog, 0);
	AppendTemplateString(dialog, L"");
	AppendTemplateString(dialog, L"");
	AppendTemplateString(dialog, L"");

	constexpr DWORD edgeStyles = WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE;
	const auto tree = AppendStandardTemplateItem(
		dialog, IDC_TREE_FL, WS_CHILD | WS_BORDER | TVS_HASLINES | TVS_SHOWSELALWAYS, edgeStyles );
	const auto list = AppendStandardTemplateItem(
		dialog, IDC_LIST_FL, WS_CHILD | WS_BORDER | LVS_REPORT, edgeStyles );

	ASSERT_TRUE( NormalizeWorkbenchOutlineDialogTemplate(dialog.data(), dialog.size()) );
	const DWORD treeStyle = ReadTemplateValue<DWORD>(dialog, tree.Style());
	EXPECT_EQ(0u, treeStyle & (WS_BORDER | TVS_HASLINES | TVS_SHOWSELALWAYS));
	EXPECT_EQ(static_cast<DWORD>(TVS_HASBUTTONS | TVS_LINESATROOT | TVS_FULLROWSELECT | TVS_NOHSCROLL),
		treeStyle & (TVS_HASBUTTONS | TVS_LINESATROOT | TVS_FULLROWSELECT | TVS_NOHSCROLL));
	EXPECT_EQ(0u, ReadTemplateValue<DWORD>(dialog, tree.ExStyle()) & edgeStyles);
	EXPECT_EQ(0u, ReadTemplateValue<DWORD>(dialog, list.Style()) & WS_BORDER);
	EXPECT_EQ(0u, ReadTemplateValue<DWORD>(dialog, list.ExStyle()) & edgeStyles);
}

TEST(OutlineWorkbenchTool, MalformedDialogTemplateFailsClosed)
{
	std::vector<std::byte> malformed(4);
	EXPECT_FALSE( NormalizeWorkbenchOutlineDialogTemplate(malformed.data(), malformed.size()) );
}

TEST(OutlineParserWorker, CloseDetachesWorkerNormallyAndIsIdempotent)
{
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker;
	worker.SetNotificationWindow(target.Get(), true);
	EXPECT_TRUE(worker.GetStateSnapshot().acceptingNotifications);

	// Close is owner-thread initiated but completion is retired by a reaper;
	// no worker join is allowed on this call path.
	worker.Close();
	const auto state = worker.GetStateSnapshot();
	EXPECT_TRUE(state.closed);
	EXPECT_FALSE(state.active);
	EXPECT_FALSE(state.pending);
	EXPECT_FALSE(state.acceptingNotifications);
	worker.Close();
}

TEST(OutlineParserWorker, SameVersionDeduplicatesAndLatestPendingWins)
{
	// The active parse deliberately ignores cancellation in this test.  That
	// barrier makes the v2 -> v3 pending replacement happen before v1 can exit;
	// Close has a separate cancellation-responsive parser test below.
	BlockingOutlineParser parser(false);
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker(parser.Function());
	worker.SetNotificationWindow(target.Get(), true);
	const auto first = MakeWorkerSnapshot(41, 1);
	const auto second = MakeWorkerSnapshot(41, 2);
	const auto latest = MakeWorkerSnapshot(41, 3);

	EXPECT_EQ(OutlineWorkerRequestStatus::Started,
		worker.Submit(first, OUTLINE_CPP, OUTLINE_CPP, 11).status);
	const auto firstState = worker.GetStateSnapshot();
	EXPECT_EQ(1u, firstState.active ? firstState.activeGeneration : firstState.pendingGeneration);
	ASSERT_TRUE(parser.WaitForCalls(1));
	EXPECT_EQ(OutlineWorkerRequestStatus::ActiveDeduplicated,
		worker.Submit(first, OUTLINE_CPP, OUTLINE_CPP, 11).status);
	EXPECT_EQ(OutlineWorkerRequestStatus::Queued,
		worker.Submit(second, OUTLINE_CPP, OUTLINE_CPP, 12).status);
	EXPECT_EQ(OutlineWorkerRequestStatus::PendingReplaced,
		worker.Submit(latest, OUTLINE_CPP, OUTLINE_CPP, 13).status);

	const auto queued = worker.GetStateSnapshot();
	EXPECT_TRUE(queued.active);
	EXPECT_TRUE(queued.pending);
	EXPECT_EQ(latest->metadata.documentVersion, queued.pendingVersion);
	EXPECT_FALSE(queued.resultPending);
	EXPECT_FALSE(queued.resultMessagePosted);
	parser.Release();
	ASSERT_TRUE(parser.WaitForCalls(2));
	ASSERT_TRUE(WaitForWorkerIdle(worker, 2));

	const auto done = worker.GetStateSnapshot();
	EXPECT_EQ(2u, done.startedCount);
	EXPECT_EQ(1u, done.cancelledCount);
	EXPECT_EQ(1u, done.completedCount);
	EXPECT_EQ(1u, done.supersededCount);
	EXPECT_FALSE(done.active);
	EXPECT_FALSE(done.pending);
	EXPECT_TRUE(done.resultPending);
	EXPECT_TRUE(done.resultMessagePosted);
	const auto result = worker.TakePendingResult(target.Get());
	ASSERT_NE(nullptr, result);
	EXPECT_EQ(OutlineWorkerTerminal::Parsed, result->Terminal());
	EXPECT_EQ(queued.pendingGeneration, result->Generation());
	EXPECT_EQ(latest->metadata.documentVersion, result->Parse().DocumentVersion());
	EXPECT_FALSE(worker.TakePendingResult(target.Get()));
	const auto consumed = worker.GetStateSnapshot();
	EXPECT_FALSE(consumed.resultPending);
	EXPECT_FALSE(consumed.resultMessagePosted);
	worker.Close();
}

TEST(OutlineParserWorker, DestroyedReceiverDropsTheUndeliverableResult)
{
	BlockingOutlineParser parser(false);
	OutlineParserWorker worker(parser.Function());
	{
		MessageOnlyWindow target;
		ASSERT_NE(nullptr, target.Get());
		worker.SetNotificationWindow(target.Get(), true);
		EXPECT_EQ(OutlineWorkerRequestStatus::Started,
			worker.Submit(MakeWorkerSnapshot(42, 1), OUTLINE_CPP, OUTLINE_CPP, 9).status);
		EXPECT_TRUE(parser.WaitForCalls(1));
	} // Destroy the actual receiver while its parse is still blocked.
	parser.Release();
	ASSERT_TRUE(WaitForWorkerIdle(worker));
	const auto done = worker.GetStateSnapshot();
	EXPECT_EQ(1u, done.completedCount);
	EXPECT_FALSE(done.resultPending);
	EXPECT_FALSE(done.resultMessagePosted);
	worker.Close();
}

TEST(OutlineParserWorker, CloseCancelsRunningAndPendingJobsBeforeReturning)
{
	BlockingOutlineParser parser;
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker(parser.Function());
	worker.SetNotificationWindow(target.Get(), true);
	EXPECT_EQ(OutlineWorkerRequestStatus::Started,
		worker.Submit(MakeWorkerSnapshot(52, 1), OUTLINE_CPP, OUTLINE_CPP, 0).status);
	ASSERT_TRUE(parser.WaitForCalls(1));
	EXPECT_EQ(OutlineWorkerRequestStatus::Queued,
		worker.Submit(MakeWorkerSnapshot(52, 2), OUTLINE_CPP, OUTLINE_CPP, 0).status);
	worker.Close();
	ASSERT_TRUE(parser.WaitForReturns(1));

	const auto state = worker.GetStateSnapshot();
	EXPECT_TRUE(state.closed);
	EXPECT_FALSE(state.active);
	EXPECT_FALSE(state.pending);
	EXPECT_FALSE(state.resultPending);
	EXPECT_EQ(0u, state.completedCount);
}

TEST(OutlineParserWorker, CloseDoesNotWaitForUnresponsiveParser)
{
	BlockingOutlineParser parser(false);
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker(parser.Function());
	worker.SetNotificationWindow(target.Get(), true);
	EXPECT_EQ(OutlineWorkerRequestStatus::Started,
		worker.Submit(MakeWorkerSnapshot(53, 1), OUTLINE_CPP, OUTLINE_CPP, 0).status);
	ASSERT_TRUE(parser.WaitForCalls(1));

	const auto closeStarted = std::chrono::steady_clock::now();
	worker.Close();
	const auto closeElapsed = std::chrono::steady_clock::now() - closeStarted;
	EXPECT_LT(closeElapsed, std::chrono::milliseconds(100));
	EXPECT_TRUE(worker.GetStateSnapshot().closed);

	// The parser is deliberately non-cooperative.  Releasing it after Close
	// proves that the retirement service owns the eventual join and that the UI
	// caller did not become the completion fence.
	parser.Release();
	ASSERT_TRUE(parser.WaitForReturns(1));
	for (int attempt = 0; attempt < 400; ++attempt) {
		if (worker.GetStateSnapshot().cancelledCount != 0) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	EXPECT_EQ(1u, worker.GetStateSnapshot().cancelledCount);
}

TEST(OutlineParserWorker, EditCancelsObsoleteActiveWorkBeforeDebounceFires)
{
	BlockingOutlineParser parser;
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker(parser.Function());
	worker.SetNotificationWindow(target.Get(), true);
	EXPECT_EQ(OutlineWorkerRequestStatus::Started,
		worker.Submit(MakeWorkerSnapshot(55, 1), OUTLINE_CPP, OUTLINE_CPP, 0).status);
	ASSERT_TRUE(parser.WaitForCalls(1));

	const auto cancellation = worker.CancelObsolete({55, 2});
	EXPECT_TRUE(cancellation.activeCancelled);
	EXPECT_FALSE(cancellation.pendingDiscarded);
	ASSERT_TRUE(WaitForWorkerIdle(worker));
	const auto state = worker.GetStateSnapshot();
	EXPECT_EQ(1u, state.cancelledCount);
	EXPECT_EQ(0u, state.completedCount);
	EXPECT_FALSE(state.resultPending);
	worker.Close();
}

TEST(OutlineParserWorker, EditDiscardsObsoletePendingWorkWithoutStartingIt)
{
	BlockingOutlineParser parser;
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker(parser.Function());
	worker.SetNotificationWindow(target.Get(), true);
	worker.SetPromotionPausedForTest(true);
	EXPECT_EQ(OutlineWorkerRequestStatus::Started,
		worker.Submit(MakeWorkerSnapshot(56, 1), OUTLINE_CPP, OUTLINE_CPP, 0).status);

	const auto cancellation = worker.CancelObsolete({56, 2});
	EXPECT_FALSE(cancellation.activeCancelled);
	EXPECT_TRUE(cancellation.pendingDiscarded);
	const auto state = worker.GetStateSnapshot();
	EXPECT_FALSE(state.active);
	EXPECT_FALSE(state.pending);
	EXPECT_EQ(0u, state.startedCount);
	EXPECT_EQ(1u, state.supersededCount);
	worker.SetPromotionPausedForTest(false);
	worker.Close();
}

TEST(OutlineParserWorker, PendingOnlyReplacementIsLatestWinsAndCounted)
{
	BlockingOutlineParser parser(false);
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker(parser.Function());
	worker.SetNotificationWindow(target.Get(), true);
	worker.SetPromotionPausedForTest(true);

	const auto first = worker.Submit(MakeWorkerSnapshot(57, 1), OUTLINE_CPP, OUTLINE_CPP, 0);
	ASSERT_EQ(OutlineWorkerRequestStatus::Started, first.status);
	ASSERT_EQ(1u, first.generation);
	const auto latest = worker.Submit(MakeWorkerSnapshot(57, 2), OUTLINE_CPP, OUTLINE_CPP, 0);
	EXPECT_EQ(OutlineWorkerRequestStatus::PendingReplaced, latest.status);
	EXPECT_EQ(2u, latest.generation);
	const auto pending = worker.GetStateSnapshot();
	EXPECT_FALSE(pending.active);
	EXPECT_TRUE(pending.pending);
	EXPECT_EQ(2u, pending.pendingGeneration);
	EXPECT_EQ(1u, pending.supersededCount);

	worker.SetPromotionPausedForTest(false);
	ASSERT_TRUE(parser.WaitForCalls(1));
	parser.Release();
	ASSERT_TRUE(WaitForWorkerIdle(worker));
	worker.Close();
}

TEST(OutlineParserWorker, GenerationExhaustionFailsClosedWithoutZeroGeneration)
{
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker;
	worker.SetNotificationWindow(target.Get(), true);
	worker.SetNextGenerationForTest((std::numeric_limits<std::uint64_t>::max)());
	const auto submission = worker.Submit(
		MakeWorkerSnapshot(58, 1), OUTLINE_CPP, OUTLINE_CPP, 0);
	EXPECT_EQ(OutlineWorkerRequestStatus::GenerationExhausted, submission.status);
	EXPECT_EQ(0u, submission.generation);
	const auto state = worker.GetStateSnapshot();
	EXPECT_FALSE(state.active);
	EXPECT_FALSE(state.pending);
	worker.Close();
}

TEST(OutlineParserWorker, CloseDropsPostedResultAndKeepsDeliveryBounded)
{
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker([](
		const OutlineDocumentSnapshot& snapshot,
		int outlineType,
		int listType,
		const OutlineParserWorker::CancelToken& ) {
			return OutlineParseResult(snapshot, outlineType, listType);
		});
	worker.SetNotificationWindow(target.Get(), true);
	EXPECT_EQ(OutlineWorkerRequestStatus::Started,
		worker.Submit(MakeWorkerSnapshot(63, 1), OUTLINE_CPP, OUTLINE_CPP, 0).status);
	ASSERT_TRUE(WaitForPostedResult(worker));
	const auto posted = worker.GetStateSnapshot();
	EXPECT_TRUE(posted.resultPending);
	EXPECT_TRUE(posted.resultMessagePosted);
	worker.Close();
	target.Drain();
	EXPECT_FALSE(worker.TakePendingResult(target.Get()));
}

TEST(OutlineParserWorker, OnlyTheCurrentReceiverMayClaimAPostedResultOnce)
{
	MessageOnlyWindow previous;
	MessageOnlyWindow current;
	ASSERT_NE(nullptr, previous.Get());
	ASSERT_NE(nullptr, current.Get());
	OutlineParserWorker worker([](const OutlineDocumentSnapshot& snapshot, int type, int list,
		const OutlineParserWorker::CancelToken&) { return OutlineParseResult(snapshot, type, list); });
	worker.SetNotificationWindow(previous.Get(), true);
	ASSERT_EQ(OutlineWorkerRequestStatus::Started,
		worker.Submit(MakeWorkerSnapshot(63, 1), OUTLINE_CPP, OUTLINE_CPP, 0).status);
	ASSERT_TRUE(WaitForPostedResult(worker));
	worker.SetNotificationWindow(current.Get(), true);
	EXPECT_FALSE(worker.TakePendingResult(current.Get()));
	const auto latest = worker.Submit(MakeWorkerSnapshot(63, 2), OUTLINE_CPP, OUTLINE_CPP, 7);
	ASSERT_EQ(OutlineWorkerRequestStatus::Started, latest.status);
	ASSERT_TRUE(WaitForPostedResult(worker));
	EXPECT_FALSE(worker.TakePendingResult(nullptr));
	EXPECT_FALSE(worker.TakePendingResult(previous.Get()));
	EXPECT_TRUE(worker.GetStateSnapshot().resultMessagePosted);
	auto result = worker.TakePendingResult(current.Get());
	ASSERT_TRUE(result);
	EXPECT_EQ(latest.generation, result->Generation());
	EXPECT_EQ(OutlineWorkerTerminal::Parsed, result->Terminal());
	EXPECT_EQ((OutlineDocumentVersion{63, 2}), result->Parse().DocumentVersion());
	const auto& timings = result->Parse().Timings();
	EXPECT_EQ(timings.SnapshotCaptureUs() + timings.QueueWaitUs()
		+ timings.ParserUs() + timings.DtoConstructionUs(), timings.TotalUs());
	auto uiTimings = timings;
	uiTimings.Record(OutlinePhaseTimings::Phase::Tree, 42);
	uiTimings.Commit(50, 75);
	EXPECT_EQ(0u, timings.NativeCommitUs());
	EXPECT_EQ(0u, timings.ElapsedUs(OutlinePhaseTimings::Phase::Tree));
	EXPECT_EQ(50u, uiTimings.NativeCommitUs());
	EXPECT_EQ(42u, uiTimings.ElapsedUs(OutlinePhaseTimings::Phase::Tree));
	EXPECT_FALSE(worker.TakePendingResult(current.Get()));
	EXPECT_FALSE(worker.GetStateSnapshot().resultMessagePosted);
}

TEST(OutlineParserWorker, LatestFailureIsDeliveredAsOneTerminalOutcome)
{
	MessageOnlyWindow target;
	ASSERT_NE(nullptr, target.Get());
	OutlineParserWorker worker([](
		const OutlineDocumentSnapshot&, int, int,
		const OutlineParserWorker::CancelToken& ) -> OutlineParseResult {
			throw std::runtime_error("fixture failure");
		});
	worker.SetNotificationWindow(target.Get(), true);
	const auto submission = worker.Submit(
		MakeWorkerSnapshot(69, 1), OUTLINE_CPP, OUTLINE_CPP, 7);
	ASSERT_EQ(OutlineWorkerRequestStatus::Started, submission.status);
	ASSERT_TRUE(WaitForPostedResult(worker));
	const auto state = worker.GetStateSnapshot();
	EXPECT_EQ(1u, state.failedCount);
	EXPECT_EQ(OutlineWorkerTerminal::Failed, state.lastTerminal);
	const auto result = worker.TakePendingResult(target.Get());
	ASSERT_NE(nullptr, result);
	EXPECT_EQ(OutlineWorkerTerminal::Failed, result->Terminal());
	EXPECT_EQ(submission.generation, result->Generation());
	EXPECT_EQ((OutlineDocumentVersion{69, 1}), result->Parse().DocumentVersion());
	const auto& timings = result->Parse().Timings();
	EXPECT_EQ(7u, timings.SnapshotCaptureUs());
	EXPECT_EQ(timings.SnapshotCaptureUs() + timings.QueueWaitUs(), timings.TotalUs());
	EXPECT_EQ(nullptr, worker.TakePendingResult(target.Get()));
	worker.Close();
	worker.SetNotificationWindow(target.Get(), true);
	EXPECT_FALSE(worker.GetStateSnapshot().acceptingNotifications);
	EXPECT_EQ(OutlineWorkerRequestStatus::Closed,
		worker.Submit(MakeWorkerSnapshot(69, 2), OUTLINE_CPP, OUTLINE_CPP, 0).status);
}

TEST(OutlineParserWorker, SnapshotParserReturnsLogicalPositionsWithoutLayoutFence)
{
	OutlineDocumentSnapshot snapshot({
		.documentVersion = { 74, 1 },
		.filePath = L"fixture.cpp",
		.cppAnonymousName = L"<anonymous>",
		.cppDefinitionPosition = L"<definition>",
		.javaDefinitionPosition = L"<definition>",
		.appendText = { { FL_OBJ_CLASS, L" class" } }
	});
	ASSERT_TRUE(snapshot.AppendLine(L"class Sample {\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"\tvoid Method() {}\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"};"));
	ASSERT_TRUE(snapshot.IsValid());
	ASSERT_EQ(5, snapshot.LineCount());
	for( int index = 0; index < snapshot.LineCount(); ++index ) {
		const auto line = snapshot.Line(index);
		ASSERT_TRUE(line.has_value());
		EXPECT_EQ(L'\0', line->data()[line->size()]);
	}
	const auto cppResult = OutlineParserWorker::ParseSnapshot(
		snapshot, OUTLINE_CPP, OUTLINE_CPP, std::make_shared<std::atomic_bool>(false));
	ASSERT_EQ(2u, cppResult.Symbols().size());
	EXPECT_EQ(1, cppResult.Symbols()[0].LogicalLine());
	EXPECT_EQ(1, cppResult.Symbols()[0].LogicalColumn());
	EXPECT_EQ(L"Sample", cppResult.Symbols()[0].Name());
	EXPECT_EQ(FL_OBJ_CLASS, cppResult.Symbols()[0].Info());
	EXPECT_EQ(0, cppResult.Symbols()[0].Depth());
	EXPECT_EQ(4, cppResult.Symbols()[1].LogicalLine());
	EXPECT_EQ(1, cppResult.Symbols()[1].LogicalColumn());
	EXPECT_EQ(L"Sample::Method", cppResult.Symbols()[1].Name());
	EXPECT_EQ(FL_OBJ_FUNCTION, cppResult.Symbols()[1].Info());
	EXPECT_EQ(0, cppResult.Symbols()[1].Depth());
	EXPECT_EQ(L" class", cppResult.AppendText().at(FL_OBJ_CLASS));
		ASSERT_EQ(2u, cppResult.TreeNodes().size());
		EXPECT_FALSE(cppResult.TreeNodes()[0].IsDummy());
		EXPECT_EQ(0, cppResult.TreeNodes()[0].SymbolIndex());
		EXPECT_EQ(-1, cppResult.TreeNodes()[0].ParentNodeIndex());
		EXPECT_EQ(L"Sample class", cppResult.TreeNodes()[0].Label());
		EXPECT_EQ(1, cppResult.TreeNodes()[1].SymbolIndex());
		EXPECT_EQ(0, cppResult.TreeNodes()[1].ParentNodeIndex());
		EXPECT_EQ(L"Method", cppResult.TreeNodes()[1].Label());
	EXPECT_EQ(0u, cppResult.Timings().NativeCommitUs());
	{
		std::vector<bool> symbolSeen(cppResult.Symbols().size(), false);
		for( std::size_t nodeIndex = 0; nodeIndex < cppResult.TreeNodes().size(); ++nodeIndex ) {
			const auto& node = cppResult.TreeNodes()[nodeIndex];
			EXPECT_TRUE(node.ParentNodeIndex() < static_cast<int>(nodeIndex));
			if( node.SymbolIndex() >= 0 ) {
				ASSERT_LT(static_cast<std::size_t>(node.SymbolIndex()), symbolSeen.size());
				EXPECT_FALSE(symbolSeen[static_cast<std::size_t>(node.SymbolIndex())]);
				symbolSeen[static_cast<std::size_t>(node.SymbolIndex())] = true;
			}
		}
		for( const bool seen : symbolSeen ) EXPECT_TRUE(seen);
	}

	OutlineDocumentSnapshot javaSnapshot({
		.documentVersion = { 75, 1 },
		.filePath = L"fixture.java",
		.javaDefinitionPosition = L"<definition>",
		.appendText = { { FL_OBJ_FUNCTION, L" function" } }
	});
	ASSERT_TRUE(javaSnapshot.AppendLine(L"class Sample {\r\n"));
	ASSERT_TRUE(javaSnapshot.AppendLine(L"\r\n"));
	ASSERT_TRUE(javaSnapshot.AppendLine(L"\r\n"));
	ASSERT_TRUE(javaSnapshot.AppendLine(L"    void Method() {}\r\n"));
	ASSERT_TRUE(javaSnapshot.AppendLine(L"}"));
	const auto javaResult = OutlineParserWorker::ParseSnapshot(
		javaSnapshot, OUTLINE_JAVA, OUTLINE_JAVA, std::make_shared<std::atomic_bool>(false));
	ASSERT_EQ(2u, javaResult.Symbols().size());
	EXPECT_EQ(1, javaResult.Symbols()[0].LogicalLine());
	EXPECT_EQ(1, javaResult.Symbols()[0].LogicalColumn());
	EXPECT_EQ(L"Sample::<definition>", javaResult.Symbols()[0].Name());
	EXPECT_EQ(FL_OBJ_DEFINITION, javaResult.Symbols()[0].Info());
	EXPECT_EQ(0, javaResult.Symbols()[0].Depth());
	EXPECT_EQ(4, javaResult.Symbols()[1].LogicalLine());
	EXPECT_EQ(1, javaResult.Symbols()[1].LogicalColumn());
	EXPECT_EQ(L"Sample::Method", javaResult.Symbols()[1].Name());
	EXPECT_EQ(FL_OBJ_FUNCTION, javaResult.Symbols()[1].Info());
	EXPECT_EQ(0, javaResult.Symbols()[1].Depth());
	EXPECT_EQ(L" function", javaResult.AppendText().at(FL_OBJ_FUNCTION));
		ASSERT_EQ(3u, javaResult.TreeNodes().size());
		EXPECT_TRUE(javaResult.TreeNodes()[0].IsDummy());
		EXPECT_EQ(L"Sample", javaResult.TreeNodes()[0].Label());
		EXPECT_EQ(0, javaResult.TreeNodes()[1].SymbolIndex());
		EXPECT_EQ(0, javaResult.TreeNodes()[1].ParentNodeIndex());
		EXPECT_EQ(L"<definition>", javaResult.TreeNodes()[1].Label());
		EXPECT_EQ(1, javaResult.TreeNodes()[2].SymbolIndex());
		EXPECT_EQ(0, javaResult.TreeNodes()[2].ParentNodeIndex());
		EXPECT_EQ(L"Method function", javaResult.TreeNodes()[2].Label());
		for( std::size_t nodeIndex = 0; nodeIndex < javaResult.TreeNodes().size(); ++nodeIndex ) {
			EXPECT_TRUE(javaResult.TreeNodes()[nodeIndex].ParentNodeIndex() < static_cast<int>(nodeIndex));
	}
}

TEST(OutlineDocumentSnapshot, RejectsMalformedRangesAndPreservesEmptyLineBoundaries)
{
	const OutlineDocumentSnapshot::Metadata source{ .documentVersion = { 81, 1 } };
	OutlineDocumentSnapshot snapshot(source);
	ASSERT_TRUE(snapshot.ReserveLines(4));
	ASSERT_TRUE(snapshot.AppendLine(L"first\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L""));
	ASSERT_TRUE(snapshot.AppendLine(L""));
	ASSERT_TRUE(snapshot.AppendLine(L"last"));
	ASSERT_TRUE(snapshot.IsValid());
	ASSERT_EQ(4, snapshot.LineCount());
	const auto first = snapshot.Line(0);
	const auto blank = snapshot.Line(1);
	const auto next = snapshot.Line(2);
	ASSERT_TRUE(first && blank && next);
	EXPECT_EQ(L"first\r\n", *first);
	EXPECT_TRUE(blank->empty());
	EXPECT_TRUE(next->empty());
	EXPECT_EQ(first->data() + first->size() + 1, blank->data());
	EXPECT_EQ(blank->data() + 1, next->data());
	EXPECT_FALSE(snapshot.Line(4));

	const OutlineDocumentSnapshot outOfRange(source, std::wstring(1, L'\0'), { { 1, 0 } });
	EXPECT_FALSE(outOfRange.IsValid());
	EXPECT_FALSE(outOfRange.Line(0));
	const OutlineDocumentSnapshot missingSeparator(source, L"last", { { 0, 4 } });
	EXPECT_FALSE(missingSeparator.IsValid());
	EXPECT_FALSE(missingSeparator.Line(0));
	const OutlineDocumentSnapshot wrongSeparator(source, L"last!", { { 0, 4 } });
	EXPECT_FALSE(wrongSeparator.IsValid());
	EXPECT_FALSE(wrongSeparator.Line(0));
	const OutlineDocumentSnapshot tooLong(source, std::wstring(1, L'\0'), {
		{ 0, static_cast<std::size_t>((std::numeric_limits<int>::max)()) + 1u }
	});
	EXPECT_FALSE(tooLong.IsValid());
	EXPECT_FALSE(tooLong.Line(0));
	EXPECT_THROW(
		(void)OutlineParserWorker::ParseSnapshot(
			tooLong, OUTLINE_CPP, OUTLINE_CPP, std::make_shared<std::atomic_bool>(false)),
		std::invalid_argument);

	const OutlineDocumentSnapshot empty({ .documentVersion = { 82, 1 } });
	EXPECT_TRUE(empty.IsValid());
	EXPECT_EQ(0, empty.LineCount());
	const auto emptyResult = OutlineParserWorker::ParseSnapshot(
		empty, OUTLINE_JAVA, OUTLINE_JAVA, std::make_shared<std::atomic_bool>(false));
	EXPECT_TRUE(emptyResult.Symbols().empty());
}

} // namespace
} // namespace workbench::outline
