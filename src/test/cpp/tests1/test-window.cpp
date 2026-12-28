/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "window/WindowProjectionGate.h"
#include "window/CWnd.h"
#include <utility>
#include <functional>
#include <limits>
#include <array>
#include <cwchar>
#include <commctrl.h>
#include <thread>
#include "workbench/MessageDeadline.h"
#include "util/os.h"
#include "util/window.h"

#include "dlg/ModalDialogCloser.hpp"
#include "remote/presentation/RemoteGrepDialog.h"
#include "env/CAppNodeManager.h"
#include "recent/CRecentFile.h"
#include "recent/CRecentFolder.h"
#include "env/EditNodeFixture.h"
#include "env/CCodeChecker.h"
#include "env/ShareDataTestSuite.hpp"
#include "window/EditorTestSuite.hpp"
#include "uiparts/CWaitCursor.h"
#include "view/colors/CColorStrategy.h"
#include "view/colors/CColor_Comment.h"
#include "view/colors/CColor_Heredoc.h"
#include "view/colors/CColor_Quote.h"
#include "view/colors/CColor_Numeric.h"
#include "view/colors/CColor_KeywordSet.h"
#include "env/CKeyWordSetMgr.h"

#include "charset/CCodePage.h"
#include "dlg/CDlgCancel.h"
#include "dlg/CDlgCompare.h"
#include "dlg/CDlgCtrlCode.h"
#include "dlg/CDlgDiff.h"
#include "dlg/CDlgExec.h"
#include "dlg/CDlgFavorite.h"
#include "dlg/CDlgFileUpdateQuery.h"
#include "dlg/CDlgInput1.h"
#include "dlg/CDlgPluginOption.h"
#include "dlg/CDlgPrintSetting.h"
#include "dlg/CDlgProfileMgr.h"
#include "dlg/CDlgTagJumpList.h"
#include "env/CSortedTagJumpList.h"
#include "dlg/CDlgTagsMake.h"
#include "dlg/CDlgWinSize.h"
#include "dlg/CDlgWindowList.h"
#include "macro/CKeyMacroMgr.h"
#include "macro/CMacroFactory.h"
#include "macro/CWSHManager.h"
#include "outline/CDlgFileTree.h"
#include "typeprop/CDlgKeywordSelect.h"
#include "typeprop/CDlgSameColor.h"
#include "typeprop/CDlgTypeAscertain.h"
#include "typeprop/CDlgTypeList.h"

#include "_main/CAppMode.h"
#include "_main/CCommandLine.h"
#include "_main/CControlTray.h"
#include "plugin/CJackManager.h"
#include "plugin/CPluginManager.h"
#include "prop/CPropCommon.h"
#include "apiwrap/StdControl.h"
#include "typeprop/CPropTypes.h"
#include <sakura/shareddata/SharedDataCapabilities.h>

#include <bit>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <type_traits>

#include "config/system_constants.h"
#include "config/app_constants.h"
#include "env/CommonSetting.h"
#include "agent/CAutoSaveAgent.h"

#include "tests1_rc.h"

using namespace std::literals::string_literals;
using namespace std::literals::string_view_literals;

void extract_zip_resource(WORD id, const std::optional<std::filesystem::path>& optOutDir);

namespace {

class MouseWheelForwardTestState final {
public:
	explicit MouseWheelForwardTestState(CEditWnd& editor) noexcept : m_editor(editor) {}

	LRESULT OnWheel(cxx::WindowMessage::Handle parent, cxx::WindowMessage::Word keys,
		cxx::WindowMessage::Long point)
	{
		m_lastWheel.hwnd = parent;
		m_lastWheel.wParam = keys;
		m_lastWheel.lParam = point;
		// A regressed forwarding guard must fail the count assertion without
		// recursively exhausting the stack in DefWindowProc.
		if (++m_returns > 8) return 0;
		return m_editor.DispatchEvent(parent, WM_MOUSEWHEEL, keys, point);
	}

	void ExpectReturn(cxx::WindowMessage::Handle parent, cxx::WindowMessage::Word keys,
		cxx::WindowMessage::Long point) const
	{
		ASSERT_EQ(1, m_returns);
		EXPECT_EQ(parent, m_lastWheel.hwnd);
		EXPECT_EQ(keys, m_lastWheel.wParam);
		EXPECT_EQ(point, m_lastWheel.lParam);
	}

private:
	CEditWnd& m_editor;
	MSG m_lastWheel{};
	int m_returns = 0;
};

class ScopedEditWindowAttachment final {
public:
	ScopedEditWindowAttachment(CEditWnd& editWindow, cxx::WindowMessage::Handle parent)
		: m_editWindow(editWindow), m_previous(editWindow.GetHwnd())
	{
		m_editWindow.AttachMainWindowEarly(parent);
	}

	~ScopedEditWindowAttachment()
	{
		m_editWindow.AttachMainWindowEarly(m_previous);
	}

	ScopedEditWindowAttachment(const ScopedEditWindowAttachment&) = delete;
	ScopedEditWindowAttachment& operator=(const ScopedEditWindowAttachment&) = delete;

private:
	CEditWnd& m_editWindow;
	const cxx::WindowMessage::Handle m_previous;
};

class ScopedTabWindow final {
public:
	ScopedTabWindow(CTabWnd& tabs, cxx::WindowMessage::Handle parent)
		: m_tabs(tabs)
	{
		m_tabs.Open(::GetModuleHandleW(nullptr), parent);
	}

	~ScopedTabWindow() { m_tabs.Close(); }
	ScopedTabWindow(const ScopedTabWindow&) = delete;
	ScopedTabWindow& operator=(const ScopedTabWindow&) = delete;

private:
	CTabWnd& m_tabs;
};

constexpr wchar_t kMouseWheelForwardTestParentClass[] = L"SakuraMouseWheelForwardTestParent";
constexpr wchar_t kMouseWheelForwardTestChildClass[] = L"SakuraMouseWheelForwardTestChild";

LRESULT CALLBACK MouseWheelForwardTestParentProc(
	cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		if (!create || !create->lpCreateParams) return FALSE;
		::SetLastError(ERROR_SUCCESS);
		if (!::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams))
			&& ::GetLastError() != ERROR_SUCCESS) return FALSE;
	}
	auto* state = reinterpret_cast<MouseWheelForwardTestState*>(
		::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (message == WM_MOUSEWHEEL && state) return state->OnWheel(window, wParam, lParam);
	if (message == WM_NCDESTROY) ::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
	return ::DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK MouseWheelForwardTestChildProc(
	cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	// This child deliberately declines the wheel, reproducing the
	// DefWindowProc propagation path that used to re-enter the frame.
	return ::DefWindowProcW(window, message, wParam, lParam);
}

cxx::WindowMessage::Handle CreateMouseWheelForwardTestParent(MouseWheelForwardTestState& state)
{
	const HINSTANCE instance = ::GetModuleHandleW(nullptr);
	static const bool registered = [] {
		WNDCLASSW windowClass{};
		windowClass.lpfnWndProc = MouseWheelForwardTestParentProc;
		windowClass.hInstance = ::GetModuleHandleW(nullptr);
		windowClass.lpszClassName = kMouseWheelForwardTestParentClass;
		const ATOM result = ::RegisterClassW(&windowClass);
		return result != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
	}();
	if (!registered) return nullptr;
	return ::CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
		kMouseWheelForwardTestParentClass, L"", WS_POPUP, 40, 40, 120, 120,
		nullptr, nullptr, instance, &state);
}

cxx::WindowMessage::Handle CreateMouseWheelForwardTestChild(
	cxx::WindowMessage::Handle parent, int x = 0, int y = 0, int width = 120, int height = 120)
{
	const HINSTANCE instance = ::GetModuleHandleW(nullptr);
	static const bool registered = [] {
		WNDCLASSW windowClass{};
		windowClass.lpfnWndProc = MouseWheelForwardTestChildProc;
		windowClass.hInstance = ::GetModuleHandleW(nullptr);
		windowClass.lpszClassName = kMouseWheelForwardTestChildClass;
		const ATOM result = ::RegisterClassW(&windowClass);
		return result != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
	}();
	if (!registered) return nullptr;
	return ::CreateWindowExW(0, kMouseWheelForwardTestChildClass, L"", WS_CHILD | WS_VISIBLE,
		x, y, width, height, parent, nullptr, instance, nullptr);
}

LRESULT CALLBACK CountFontChanges(cxx::WindowMessage::Handle window, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param, UINT_PTR id, DWORD_PTR data)
{
	if (message == WM_SETFONT) ++*reinterpret_cast<int*>(data);
	if (message == WM_NCDESTROY) ::RemoveWindowSubclass(window, CountFontChanges, id);
	return ::DefSubclassProc(window, message, word, param);
}

TEST(WindowMessage, ChildIdentifiersPreserveSignedBitsAcrossCreation)
{
	using Window = cxx::ResourceHolder<&::DestroyWindow>;
	Window root{ ::CreateWindowExW(0, WC_STATICW, L"", WS_POPUP,
		0, 0, 10, 10, nullptr, nullptr, G_AppInstance(), nullptr) };
	ASSERT_TRUE(root);
	for (const auto id : { 0, IDOK, IDCANCEL, 0xffff, -1, -2,
		(std::numeric_limits<int>::min)(), (std::numeric_limits<int>::max)() }) {
		SCOPED_TRACE(id);
		const auto encoded = cxx::WindowMessage::ChildId(id);
		EXPECT_EQ(static_cast<cxx::WindowMessage::Word>(id), cxx::WindowMessage::ToWord(encoded));
		Window child{ ::CreateWindowExW(0, WC_STATICW, L"", WS_CHILD,
			0, 0, 10, 10, root.get(), encoded, G_AppInstance(), nullptr) };
		ASSERT_TRUE(child);
		EXPECT_EQ(id, ::GetDlgCtrlID(child.get()));
		EXPECT_EQ(static_cast<LONG_PTR>(id), ::GetWindowLongPtrW(child.get(), GWLP_ID));
	}
}

TEST(WindowFont, VisitsEachDescendantExactlyOnce)
{
	int calls[3]{};
	using Window = cxx::ResourceHolder<&::DestroyWindow>;
	const auto create = [](cxx::WindowMessage::Handle parent) {
		return ::CreateWindowExW(0, WC_STATICW, L"", parent ? WS_CHILD : WS_POPUP,
			0, 0, 10, 10, parent, nullptr, G_AppInstance(), nullptr);
	};
	Window root{ create(nullptr) };
	ASSERT_TRUE(root);
	Window child{ create(root.get()) };
	ASSERT_TRUE(child);
	Window grandchild{ create(child.get()) };
	ASSERT_TRUE(grandchild);
	const auto windows = std::array{ root.get(), child.get(), grandchild.get() };
	for (std::size_t i = 0; i < windows.size(); ++i) {
		ASSERT_TRUE(::SetWindowSubclass(windows[i], CountFontChanges, 1, reinterpret_cast<DWORD_PTR>(&calls[i])));
	}
	const auto font = UpdateDialogFont(root.get(), TRUE);
	ASSERT_NE(nullptr, font);
	for (std::size_t i = 0; i < windows.size(); ++i) {
		EXPECT_EQ(1, calls[i]);
		EXPECT_EQ(font, cxx::WindowMessage::Send<HFONT>(windows[i], WM_GETFONT));
	}
}

class WindowBindingProbe final : public CWnd {
public:
	static constexpr auto ClassName = L"SakuraTestCWndBinding";

	bool Register()
	{
		return RegisterWC(::GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, nullptr, ClassName)
			|| ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
	}

	cxx::WindowMessage::Handle Open(std::function<bool()> onCreate = {})
	{
		m_boundBeforeCreate = false;
		m_onCreate = std::move(onCreate);
		return Create(nullptr, 0, ClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr);
	}

	// Use the native entry point for deliberate rejection so the test does not
	// present CWnd::Create's interactive failure dialog.
	cxx::WindowMessage::Handle RejectNativeCreation()
	{
		m_boundBeforeCreate = false;
		m_onCreate = [] { return false; };
		return ::CreateWindowExW(0, ClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
			::GetModuleHandleW(nullptr), static_cast<CWnd*>(this));
	}

	[[nodiscard]] bool BoundBeforeCreate() const noexcept { return m_boundBeforeCreate; }

	LRESULT DispatchEvent(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long param) override
	{
		if (message == WM_NCCREATE) {
			m_boundBeforeCreate = GetHwnd() == window
				&& ::GetWindowLongPtrW(window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(this);
			auto callback = std::move(m_onCreate);
			if (callback && !callback()) return FALSE;
		}
		return CWnd::DispatchEvent(window, message, word, param);
	}

private:
	bool m_boundBeforeCreate = false;
	std::function<bool()> m_onCreate;
};

TEST(WindowBinding, NestedAndConcurrentCreationRejectAndExternalDestructionIsolateOwners)
{
	WindowBindingProbe outer;
	WindowBindingProbe nested;
	ASSERT_TRUE(outer.Register());
	ASSERT_TRUE(nested.Register());
	bool workerBound = false;
	bool recursiveRejected = false;
	bool nestedBound = false;
	const auto window = outer.Open([&] {
		const auto first = outer.GetHwnd();
		recursiveRejected = !outer.Create(nullptr, 0, WindowBindingProbe::ClassName, L"",
			WS_POPUP, 0, 0, 1, 1, nullptr) && first == outer.GetHwnd();
		std::jthread worker([&] {
			WindowBindingProbe other;
			workerBound = other.Register() && other.Open() && other.BoundBeforeCreate();
			other.DestroyWindow();
			workerBound = workerBound && other.GetHwnd() == nullptr;
		});
		nestedBound = nested.Open() != nullptr && first == outer.GetHwnd();
		return true;
	});
	ASSERT_NE(nullptr, window);
	EXPECT_TRUE(outer.BoundBeforeCreate());
	EXPECT_TRUE(nestedBound);
	EXPECT_TRUE(nested.BoundBeforeCreate());
	EXPECT_TRUE(workerBound);
	EXPECT_TRUE(recursiveRejected);
	ASSERT_TRUE(::DestroyWindow(window));
	EXPECT_EQ(nullptr, outer.GetHwnd());
	EXPECT_TRUE(::IsWindow(nested.GetHwnd()));
	nested.DestroyWindow();

	// WM_NCCREATE may reject the window before WM_CREATE. A subsequent attempt
	// must receive the new binding even when no WM_NCDESTROY followed rejection.
	EXPECT_EQ(nullptr, outer.RejectNativeCreation());
	EXPECT_TRUE(outer.BoundBeforeCreate());
	EXPECT_EQ(nullptr, outer.GetHwnd());
	ASSERT_NE(nullptr, outer.Open());
	EXPECT_TRUE(outer.BoundBeforeCreate());
	outer.DestroyWindow();
	outer.DestroyWindow();
	EXPECT_EQ(nullptr, outer.GetHwnd());
	EXPECT_TRUE(::UnregisterClassW(WindowBindingProbe::ClassName, ::GetModuleHandleW(nullptr)));
}

TEST(WindowProjectionGate, CoalescesWorkerChangesUntilTakenAndDisconnectIsFinal)
{
	cxx::ResourceHolder<&::DestroyWindow> target{ ::CreateWindowExW(
		0, WC_STATICW, L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, G_AppInstance(), nullptr) };
	ASSERT_TRUE(target);
	constexpr UINT changed = WM_APP + 47;
	WindowProjectionGate gate(target.get(), changed);
	const auto takeMessage = [&] {
		MSG event{};
		return ::PeekMessageW(&event, target.get(), changed, changed, PM_REMOVE) != FALSE;
	};
	std::thread worker([&] {
		gate.Notify();
		gate.Notify(true);
		gate.Notify();
	});
	worker.join();
	EXPECT_TRUE(takeMessage());
	EXPECT_FALSE(takeMessage());
	EXPECT_EQ(WindowProjectionGate::Pending::RevealOutput, gate.Take());
	gate.Notify();
	EXPECT_TRUE(takeMessage());
	EXPECT_EQ(WindowProjectionGate::Pending::Refresh, gate.Take());
	gate.Disconnect();
	gate.Disconnect();
	gate.Notify(true);
	EXPECT_FALSE(gate.Connected());
	EXPECT_EQ(WindowProjectionGate::Pending::Disconnected, gate.Take());
	EXPECT_FALSE(takeMessage());
}

} // namespace

namespace window {

struct TrayWndTest : public ::testing::Test, public env::ShareDataTestSuite, public window::UiaTestSuite {
	using CControlTrayHolder = std::unique_ptr<CControlTray>;

	static inline std::unique_ptr<CCommandLine> pCommandLine = nullptr;

	static inline CControlTrayHolder pcTrayWnd = nullptr;

	// Ordinary dispatch tests exercise the no-window path. Only the popup
	// tests temporarily attach a real parent, which must never escape them.
	void SetUp() override
	{
		ASSERT_NE(nullptr, pcTrayWnd);
		ASSERT_EQ(nullptr, pcTrayWnd->GetTrayHwnd());
	}

	//! Both popup menus need a real parent. Restore the fixture's original
	//! handles before destroying the temporary one, even on test failure.
	void ExerciseTrayMenu(std::wstring_view label, UINT down, UINT up) const
	{
		const auto instance = G_AppInstance();
		cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(
			0, WC_STATIC, L"test", 0, 1, 1, 1, 1, nullptr, nullptr, instance, nullptr) };
		ASSERT_TRUE(parent);
		struct Restore final {
			explicit Restore(CControlTray& control)
				: tray(control), instance(control.m_hInstance), window(control.GetTrayHwnd()) {}
			Restore(const Restore&) = delete;
			Restore& operator=(const Restore&) = delete;
			CControlTray& tray;
			const HINSTANCE instance;
			const cxx::WindowMessage::Handle window;
			~Restore()
			{
				tray.m_hWnd = window;
				tray.m_hInstance = instance;
			}
		} restore{ *pcTrayWnd };
		pcTrayWnd->m_hInstance = instance;
		pcTrayWnd->m_hWnd = parent.get();
		auto selector = StartPopupMenuSelector(label);
		pcTrayWnd->DispatchEvent(parent.get(), MYWM_NOTIFYICON, 0, down);
		pcTrayWnd->DispatchEvent(parent.get(), MYWM_NOTIFYICON, 0, up);
		EXPECT_FALSE(pcTrayWnd->m_bUseTrayMenu);
	}

	/*!
	 * テストスイートの開始前に1回だけ呼ばれる関数
	 */
	static void SetUpTestSuite()
	{
		// コマンドラインオブジェクトを用意する
		pCommandLine = std::make_unique<CCommandLine>();
		pCommandLine->ParseCommandLine(L"-PROF=", false);

		SetUpUia();

		SetUpShareData();

		// トレイウィンドウをインスタンス化する
		pcTrayWnd = std::make_unique<CControlTray>(*pcShareData);

		pcTrayWnd->m_hIcons.Create(G_AppInstance());

		pcTrayWnd->m_cMenuDrawer.Create(CSelectLang::getLangRsrcInstance(), pcTrayWnd->m_hIcons);

		//プロパティ管理
		pcTrayWnd->m_pcPropertyManager = std::make_unique<CPropertyManager>();
		pcTrayWnd->m_pcPropertyManager->Create(
			pcTrayWnd->GetTrayHwnd(),
			&pcTrayWnd->m_hIcons,
			&pcTrayWnd->m_cMenuDrawer
		);
	}

	/*!
	 * テストスイートの終了後に1回だけ呼ばれる関数
	 */
	static void TearDownTestSuite()
	{
		// トレイウィンドウのインスタンスを破棄する
		pcTrayWnd = nullptr;

		TearDownShareData();

		TearDownUia();

		pCommandLine = nullptr;
	}

	/*!
	 * テストが実行された直後に毎回呼ばれる関数
	 */
	void TearDown() override {
		if (pcTrayWnd) EXPECT_EQ(nullptr, pcTrayWnd->GetTrayHwnd());
		// キューに溜まったメッセージは全部捨てる
		MSG msg{};
		while (::PeekMessageW(&msg, nullptr, 0L, 0L, PM_REMOVE)) ;
	}
};

TEST_F(TrayWndTest, OpenNewEditor101)
{
	// 開いているファイルの数を上限値に設定する
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), MAX_EDITWINDOWS);

	SLoadInfo sLoadInfo{};
	EXPECT_THAT(CControlTray::OpenNewEditor(nullptr, nullptr, sLoadInfo), IsFalse());

	// 設定を元に戻す
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), 0);
}

TEST_F(TrayWndTest, OpenNewEditor102)
{
	// 開いているファイルの数を上限値に設定する
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), MAX_EDITWINDOWS);

	EditInfo fi{};
	EXPECT_THAT(CControlTray::OpenNewEditor2(nullptr, nullptr, &fi, false), IsFalse());

	// 設定を元に戻す
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), 0);
}

TEST_F(TrayWndTest, OnCreate101)
{
	EXPECT_EQ(-1, pcTrayWnd->DispatchEvent(nullptr, WM_CREATE, 0L, 0L));
}

TEST_F(TrayWndTest, OnDestroy101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_DESTROY, 0L, 0L), IsFalse());
}

TEST_F(TrayWndTest, OnClose101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_CLOSE, 0L, 0L), IsFalse());
}

TEST_F(TrayWndTest, OnQueryEndSession101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_QUERYENDSESSION, 0L, 0L), IsTrue());
}

TEST_F(TrayWndTest, OnEndSession101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_ENDSESSION, FALSE, 0L), IsFalse());
}

TEST_F(TrayWndTest, OnHelp101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_HELP, 0L, 0L), IsTrue());

	HELPINFO hi{};
	hi.iContextType = HELPINFO_WINDOW;
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_HELP, 0L, cxx::WindowMessage::ToLong(&hi)), IsTrue());
}

TEST_F(TrayWndTest, OnCommand101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_COMMAND, 0L, 0L), IsFalse());
}

TEST_F(TrayWndTest, OnTimer101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_TIMER, 2 /* IDT_EDITCHECK */, 0L), IsFalse());

	// A recovery request repairs the list without scheduling tray shutdown.
	auto& shared = pcShareData->GetDllShareDataPtr()->WindowNodes();
	const auto saved = std::make_unique<SShare_Nodes>(shared);
	EditNodeFixture::SetCount(shared, MAX_EDITWINDOWS + 1);
	EXPECT_EQ(0, pcTrayWnd->DispatchEvent(nullptr, MYWM_RECOVER_APPNODE, 0, 0));
	EXPECT_EQ(MAX_EDITWINDOWS + 1, shared.Count());
	EditNodeFixture::SetCount(shared, MAX_EDITWINDOWS);
	for (int i = 0; i < MAX_EDITWINDOWS; ++i) EditNodeFixture::Set(shared, i, EditNode{});
	EXPECT_EQ(1, pcTrayWnd->DispatchEvent(nullptr, MYWM_RECOVER_APPNODE, 0, 0));
	EXPECT_EQ(0, shared.Count());
	shared = *saved;
	MSG message{};
	EXPECT_FALSE(::PeekMessageW(&message, nullptr, MYWM_DELETE_ME, MYWM_DELETE_ME, PM_REMOVE));

	// Use message-only windows so class checks and actual posted notifications
	// are exercised without starting editors or sending messages to another app.
	WNDCLASSW wc{};
	wc.lpfnWndProc = ::DefWindowProcW;
	wc.hInstance = ::GetModuleHandleW(nullptr);
	wc.lpszClassName = GSTR_EDITWINDOWNAME;
	ASSERT_NE(0, ::RegisterClassW(&wc));
	struct UnregisterEditorClass final {
		~UnregisterEditorClass() { ::UnregisterClassW(GSTR_EDITWINDOWNAME, ::GetModuleHandleW(nullptr)); }
	} registration;
	const auto makeWindow = [&] {
		return cxx::ResourceHolder<&::DestroyWindow>{ ::CreateWindowExW(0, wc.lpszClassName,
			L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr) };
	};
	const auto first = makeWindow();
	const auto second = makeWindow();
	const auto third = makeWindow();
	ASSERT_TRUE(first && second && third);
	auto nodes = std::make_unique<SShare_Nodes>();
	const auto append = [&](cxx::WindowMessage::Handle window, int group, int index) {
		EditNodeFixture::Append(*nodes, EditNodeFixture::Node(window, group, index));
	};
	const auto wrongClass = ::GetDesktopWindow();
	append(first.get(), 2, 12);
	append(wrongClass, 2, 2);
	append(nullptr, 0, 7);
	append(second.get(), 1, 15);
	append(third.get(), 2, 9);
	append(nullptr, 3, 77);
	ASSERT_EQ(3, CAppNodeManager::RemoveInvalidEditWindows(*nodes));
	ASSERT_EQ(3, nodes->Count());
	EXPECT_EQ(first.get(), EditNodeFixture::Slot(*nodes, 0).GetHwnd());
	EXPECT_EQ(second.get(), EditNodeFixture::Slot(*nodes, 1).GetHwnd());
	EXPECT_EQ(third.get(), EditNodeFixture::Slot(*nodes, 2).GetHwnd());
	EXPECT_EQ(15, EditNodeFixture::Slot(*nodes, 1).Index());
	EXPECT_EQ(9, EditNodeFixture::Slot(*nodes, 2).Index());
	for (int i = 3; i < 6; ++i) {
		EXPECT_EQ(nullptr, EditNodeFixture::Slot(*nodes, i).GetHwnd());
		EXPECT_EQ(0, EditNodeFixture::Slot(*nodes, i).Index());
	}
	EXPECT_EQ(0, CAppNodeManager::RemoveInvalidEditWindows(*nodes));
	const auto expectNotice = [&](cxx::WindowMessage::Handle target, cxx::WindowMessage::Handle removed) {
		ASSERT_TRUE(::PeekMessageW(&message, nullptr, MYWM_TAB_WINDOW_NOTIFY, MYWM_TAB_WINDOW_NOTIFY, PM_REMOVE));
		EXPECT_EQ(target, message.hwnd);
		EXPECT_EQ(TWNT_DEL, message.wParam);
		EXPECT_EQ(cxx::WindowMessage::ToLong(removed), message.lParam);
	};
	expectNotice(first.get(), wrongClass);
	expectNotice(third.get(), wrongClass);
	expectNotice(first.get(), nullptr);
	expectNotice(third.get(), nullptr);
	expectNotice(second.get(), nullptr);
	EXPECT_FALSE(::PeekMessageW(&message, nullptr, MYWM_TAB_WINDOW_NOTIFY, MYWM_TAB_WINDOW_NOTIFY, PM_REMOVE));

	// Group lookups borrow slots from the repaired array, not the temporary
	// recovery snapshot. A closing editor still has a slot but can be excluded.
	shared = *nodes;
	CAppNodeGroupHandle group(2);
	EXPECT_EQ(3, CAppNodeGroupHandle(0).GetEditorWindowsNum());
	EXPECT_EQ(2, group.GetEditorWindowsNum());
	EXPECT_EQ(shared.At(0), group.GetEditNodeAt(0));
	EXPECT_EQ(shared.At(2), group.GetEditNodeAt(1));
	EXPECT_EQ(nullptr, group.GetEditNodeAt(2));
	EXPECT_EQ(nullptr, group.GetEditNodeAt(-1));
	const auto open = EditNodeFixture::Slot(shared, 2);
	auto closing = open;
	closing.MarkClosing();
	EditNodeFixture::Set(shared, 2, closing);
	EXPECT_EQ(1, group.GetEditorWindowsNum());
	EXPECT_EQ(2, group.GetEditorWindowsNum(false));
	EditNodeFixture::Set(shared, 2, open);

	auto& manager = *CAppNodeManager::getInstance();
	EXPECT_EQ(1, manager.GetNoNameNumber(first.get()));
	EXPECT_EQ(2, manager.GetNoNameNumber(second.get()));
	auto* const tab = group.GetEditNodeAt(0);
	ASSERT_NE(nullptr, tab);
	EXPECT_TRUE(tab->UpdateTabDetails(L"saved", L"saved.txt", false));
	EXPECT_FALSE(tab->UpdateTabDetails(L"saved", L"saved.txt", true));
	EXPECT_TRUE(tab->IsGrep());
	EXPECT_STREQ(L"saved", tab->TabCaption());
	EXPECT_STREQ(L"saved.txt", tab->FilePath());
	EXPECT_EQ(2, manager.GetNoNameNumber(second.get()));
	EXPECT_EQ(1, manager.GetNoNameNumber(third.get()));
	EXPECT_EQ(-1, manager.GetNoNameNumber(wrongClass));
	shared = *saved;
}

TEST_F(TrayWndTest, OnMenuChar101)
{
	pcTrayWnd->DispatchEvent(nullptr, WM_MENUCHAR, 0L, 0L);
}

TEST_F(TrayWndTest, OnExitMenuLoop101)
{
	pcTrayWnd->DispatchEvent(nullptr, WM_EXITMENULOOP, 0L, 0L);
}

TEST_F(TrayWndTest, OnHotKey101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, WM_HOTKEY, 0L, 0L), IsFalse());
}

TEST_F(TrayWndTest, OnTaskbarReCreated101)
{
	const UINT uMsgTaskbarCreated = ::RegisterWindowMessageW(L"TaskbarCreated");

	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, uMsgTaskbarCreated, 0L, 0L), IsFalse());
}

TEST_F(TrayWndTest, OnGetTypeSetting001)
{
	// 受け取りバッファに値を設定
	pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().SetIndex(-1);

	int index = 0;
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_GET_TYPESETTING, index, 0), IsTrue());

	// 結果確認
	EXPECT_THAT(pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().Index(), Eq(index));
}

TEST_F(TrayWndTest, OnGetTypeSetting102)
{
	// 取得の空振り(上限値オーバー)
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_GET_TYPESETTING, pcShareData->GetDllShareDataPtr()->TypeCount(), 0), IsFalse());
}

TEST_F(TrayWndTest, OnAddTypeSetting001)
{
	// テキストの前に追加
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_ADD_TYPESETTING, 1, 0), IsTrue());
}

TEST_F(TrayWndTest, OnAddTypeSetting002)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_GET_TYPESETTING, 1, 0), IsTrue());

	auto typeName = std::format(L"設定{}", 2);
	if (typeName != pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().Name()) {
		// 受け渡しバッファに値を設定
		pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().SetName(typeName.c_str());

		EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_SET_TYPESETTING, 1, 0), IsTrue());
	}

	// 重複する名前を追加
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_ADD_TYPESETTING, 1, 0), IsTrue());

	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_GET_TYPESETTING, 1, 0), IsTrue());

	typeName = std::format(L"設定{}", 3);
	EXPECT_THAT(pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().Name(), StrEq(typeName));
}

TEST_F(TrayWndTest, OnAddTypeSetting101)
{
	// 追加の空振り(基本の前には入れない)
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_ADD_TYPESETTING, 0, 0), IsFalse());
}

TEST_F(TrayWndTest, OnAddTypeSetting102)
{
	// 追加の空振り(上限値オーバー、「指定したインデックスの前」なので他と上限が違う)
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_ADD_TYPESETTING, pcShareData->GetDllShareDataPtr()->TypeCount() + 1, 0), IsFalse());
}

TEST_F(TrayWndTest, OnAddTypeSetting103)
{
	// 元の数をバックアップして最大数にする
	auto sharedData = legacy::shareddata::RequireSharedDataCapabilities();
	const auto defaultCount = sharedData.Settings().Snapshot().TypeCount();
	sharedData.SettingsWriter().SetTypeCount(int(MAX_TYPES));

	// 追加の空振り(もう追加できない)
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_ADD_TYPESETTING, int(MAX_TYPES) - 1, 0), IsFalse());

	// 数を元に戻す
	sharedData.SettingsWriter().SetTypeCount(defaultCount);
}

TEST_F(TrayWndTest, OnSetTypeSetting001)
{
	// 受け渡しバッファに値を設定
	pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().SetName(L"テスト");

	// 更新してみる
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_SET_TYPESETTING, 1, 0), IsTrue());

	// 受け取りバッファに値を設定
	pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().SetName(L"");

	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_GET_TYPESETTING, 1, 0), IsTrue());

	EXPECT_THAT(pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().Name(), StrEq(L"テスト"));
}

TEST_F(TrayWndTest, OnSetTypeSetting002)
{
	// 受け渡しバッファに値を設定
	pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().SetName(L"テスト");

	// 更新してみる
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_SET_TYPESETTING, 0, 0), IsTrue());

	// 受け取りバッファに値を設定
	pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().SetName(L"");

	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_GET_TYPESETTING, 0, 0), IsTrue());

	EXPECT_THAT(pcShareData->GetDllShareDataPtr()->Exchange().DocumentType().Name(), StrEq(L"テスト"));
}

TEST_F(TrayWndTest, OnSetTypeSetting102)
{
	// 更新の空振り(上限値オーバー)
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_SET_TYPESETTING, pcShareData->GetDllShareDataPtr()->TypeCount(), 0), IsFalse());
}

TEST_F(TrayWndTest, OnDelTypeSetting001)
{
	// 削除してみる
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_DEL_TYPESETTING, 8, 0), IsTrue());
}

TEST_F(TrayWndTest, OnDelTypeSetting101)
{
	// 削除の空振り(0は削除させない)
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_DEL_TYPESETTING, 0, 0), IsFalse());
}

TEST_F(TrayWndTest, OnDelTypeSetting102)
{
	// 削除の空振り(上限値オーバー)
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_DEL_TYPESETTING, pcShareData->GetDllShareDataPtr()->TypeCount(), 0), IsFalse());
}

TEST_F(TrayWndTest, OnChangeSetting001)
{
	// 英語にする
	::wcscpy_s(pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sWindow.m_szLanguageDll, L"sakura_lang_en_US.dll");

	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_CHANGESETTING, 0, int(PM_CHANGESETTING_ALL)), 0);

	// 日本語に戻す
	::wcscpy_s(pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sWindow.m_szLanguageDll, L"");

	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_CHANGESETTING, 0, int(PM_CHANGESETTING_ALL)), 0);
}

TEST_F(TrayWndTest, OnDeleteMe101)
{
	pcTrayWnd->m_bCreatedTrayIcon = true;

	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_DELETE_ME, 0L, 0L), IsFalse());

	pcTrayWnd->m_bCreatedTrayIcon = false;
}

TEST_F(TrayWndTest, OnHtmlHelp101)
{
	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_HTMLHELP, cxx::WindowMessage::ToWord(nullptr), 0L), IsFalse());
}

/*!
 * 開いているエディターをアクティブにする
 */
TEST_F(TrayWndTest, ActivateOpenedEditor101)
{
	// 開いているファイルの数を1にする
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), 1);

	pcTrayWnd->ExecCommand(nullptr, IDM_SELWINDOW);

	// 開いているファイルの数を0に戻す
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), 0);
}

/*!
 * Grepダイアログを表示して実行する
 */
TEST_F(TrayWndTest, DoGrep101)
{
	// 検索条件
	CSearchKeywordManager().AddToSearchKeyArr(LR"(localhost)");

	// 検索フォルダー
	CSearchKeywordManager().AddToGrepFolderArr(LR"(C:\WINDOWS\System32\Drivers)");

	// 検索ファイル
	CSearchKeywordManager().AddToGrepFileArr(LR"(*.*)");

	// 除外フォルダー
	CSearchKeywordManager().AddToExcludeFolderArr(LR"(en-US;DriverData;UMDF;udc;mde;wd;)");

	// 除外ファイル
	CSearchKeywordManager().AddToExcludeFileArr(LR"(*.sys;*.dll;*.exe;*.mui;*.nls;*.chm;*.dat;*.tmp;*.wdf)");

	// 開いているファイルの数を上限値に設定する
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), MAX_EDITWINDOWS);

	// 表示されたGrepダイアログを閉じるためのスレッドを起動する
	auto t1 = StartDialogCloser(L"Grep", [] (IUIAutomation* pUIAutomation, cxx::WindowMessage::Handle hWndDlg, std::stop_token st) {
		// 検索ボタンを押下してGrep実行する
		EmulateInvokeButton(pUIAutomation, hWndDlg, IDOK, st);	// L"検索(F)"
	});

	pcTrayWnd->ExecCommand(nullptr, F_GREP_DIALOG);

	// Grepダイアログが閉じられるのを待つ
	t1.join();

	// 設定を元に戻す
	pcShareData->GetDllShareDataPtr()->SearchHistory().m_aSearchKeys.clear();
	pcShareData->GetDllShareDataPtr()->SearchHistory().m_aGrepFolders.clear();
	pcShareData->GetDllShareDataPtr()->SearchHistory().m_aGrepFiles.clear();
	pcShareData->GetDllShareDataPtr()->SearchHistory().m_aExcludeFolders.clear();
	pcShareData->GetDllShareDataPtr()->SearchHistory().m_aExcludeFiles.clear();

	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), 0);
}

/*!
 * 編集の全終了のテスト
 */
TEST_F(TrayWndTest, ExitAllEdtors101)
{
	pcTrayWnd->ExecCommand(nullptr, F_EXITALLEDITORS);
}

/*!
 * サクラエディタの全終了のテスト
 */
TEST_F(TrayWndTest, ExitAll101)
{
	pcTrayWnd->ExecCommand(nullptr, F_EXITALL);
}

/*!
 * 開くダイアログを表示する
 */
TEST_F(TrayWndTest, OpenFile101)
{
	const auto path = GetIniFileName().replace_filename(L"dummy.txt");

	std::error_code ec;
	std::filesystem::remove(path, ec);

	{
		std::wofstream fos(path);
		fos << L"ダミーファイルです" << std::endl;
	}

	// 開いているファイルの数を上限値に設定する
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), MAX_EDITWINDOWS);

	// 表示されたファイルダイアログを閉じるためのスレッドを起動する
	auto t1 = StartEnterOpenFileName(path);

	pcTrayWnd->ExecCommand(nullptr, F_FILEOPEN);

	// ファイルダイアログが閉じられるのを待つ
	t1.join();

	// 設定を元に戻す
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), 0);

	std::filesystem::remove(path, ec);
}

/*!
 * トレイダブルクリックのテスト
 * トレイアイコンをダブルクリックすると新規エディターが開く
 */
TEST_F(TrayWndTest, OpenNewEditor103)
{
	// 開いているファイルの数を上限値に設定する
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), MAX_EDITWINDOWS);

	// トレイアイコンダブルクリックイベントを発生させる
	pcTrayWnd->DispatchEvent(nullptr, MYWM_NOTIFYICON, 0L, WM_LBUTTONDBLCLK);

	// 設定を元に戻す
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), 0);
}

/*!
 * 新規作成のテスト
 */
TEST_F(TrayWndTest, OpenNewEditor104)
{
	// 開いているファイルの数を上限値に設定する
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), MAX_EDITWINDOWS);

	pcTrayWnd->ExecCommand(nullptr, F_FILENEW);

	// 設定を元に戻す
	EditNodeFixture::SetCount(pcShareData->GetDllShareDataPtr()->WindowNodes(), 0);
}

TEST_F(TrayWndTest, TerminatingHistoryReleasesItsCapacityWithoutMutatingTheSharedList)
{
	CRecentFile view;
	CRecentFile independent;
	ASSERT_TRUE(view.IsAvailable());
	ASSERT_EQ(EditInfo::PathCapacity, view.GetTextMaxLength());
	const int count = independent.GetItemCount();

	view.Terminate();
	view.Terminate();

	EXPECT_FALSE(view.IsAvailable());
	EXPECT_EQ(0u, view.GetTextMaxLength());
	EXPECT_EQ(0, view.GetArrayCount());
	EXPECT_EQ(0, view.GetItemCount());
	EXPECT_EQ(count, independent.GetItemCount());
	EXPECT_EQ(EditInfo::PathCapacity, independent.GetTextMaxLength());
}

/*!
 * 最近使ったファイルを開くのテスト
 */
TEST_F(TrayWndTest, SelectAndOpenFilesFromMruFile101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sFile.m_bRestoreCurPosition = true;

	auto& history = pcShareData->GetDllShareDataPtr()->History();
	const auto saved = std::make_unique<SShare_History>(history);
	CRecentFile recent;
	recent.DeleteAllItem();
	EXPECT_TRUE(recent.AppendItemText(L"C:\\sample.cpp"));

	// ファイルを開くダイアログを表示する
	pcTrayWnd->ExecCommand(nullptr, IDM_SELMRU);

	// 設定を元に戻す
	history = *saved;

	pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sFile.m_bRestoreCurPosition = true;
}

/*!
 * 最近使ったファイルを開くのテスト
 */
TEST_F(TrayWndTest, SelectAndOpenFilesFromMruFile102)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sFile.m_bRestoreCurPosition = false;

	auto& history = pcShareData->GetDllShareDataPtr()->History();
	const auto saved = std::make_unique<SShare_History>(history);
	CRecentFile recent;
	recent.DeleteAllItem();
	EXPECT_TRUE(recent.AppendItemText(L"C:\\sample.cpp"));

	// ファイルを開くダイアログを表示する
	pcTrayWnd->ExecCommand(nullptr, IDM_SELMRU);

	// 設定を元に戻す
	history = *saved;

	pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sFile.m_bRestoreCurPosition = true;
}

/*!
 * 最近使ったフォルダーからファイルを選択して開くのテスト
 */
TEST_F(TrayWndTest, SelectAndOpenFilesFromMruFolder101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	auto& history = pcShareData->GetDllShareDataPtr()->History();
	const auto saved = std::make_unique<SShare_History>(history);
	CRecentFolder recent;
	recent.DeleteAllItem();
	EXPECT_TRUE(recent.AppendItemText(L"C:\\"));

	// ファイルを開くダイアログを表示する
	pcTrayWnd->ExecCommand(nullptr, IDM_SELOPENFOLDER);

	history = *saved;
}

/*!
 * すべて上書き保存のテスト
 */
TEST_F(TrayWndTest, SaveAllFiles101)
{
	pcTrayWnd->ExecCommand(nullptr, F_FILESAVEALL);
}

/*!
 * バージョン情報ダイアログを表示する
 */
TEST_F(TrayWndTest, ShowDlgAbout001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	pcTrayWnd->ExecCommand(nullptr, F_ABOUT);
}

/*!
 * 履歴とお気に入りの管理ダイアログを表示する
 */
TEST_F(TrayWndTest, ShowDlgFavorite001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	pcTrayWnd->ExecCommand(nullptr, F_FAVORITE);
}

/*!
 * ウィンドウ一覧ダイアログを表示する
 */
TEST_F(TrayWndTest, ShowDlgWinList101)
{
	// 表示されたウィンドウ一覧ダイアログを閉じるためのスレッドを起動する
	auto t1 = StartDialogCloser(LS(F_WINDOW_LIST_SUBMENU));

	EXPECT_THAT(pcTrayWnd->DispatchEvent(nullptr, MYWM_DLGWINLIST, 0L, 0L), IsFalse());
}

/*!
 * タイプ別設定一覧ダイアログの表示テスト
 */
TEST_F(TrayWndTest, ShowDlgTypeList101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	// タイプ別設定一覧ダイアログを表示する
	pcTrayWnd->ExecCommand(nullptr, F_TYPE_LIST);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(TrayWndTest, ShowPropCommon001)
{
	// プラグイン設定フォルダー
	const auto pluginPath = GetIniFileName().remove_filename().append(L"plugins");

	// プラグイン定義を展開する
	extract_zip_resource(IDR_ZIPRES1, pluginPath);

	constexpr int pluginId = 1;

	auto& sPlugin = pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sPlugin;
	sPlugin.m_bEnablePlugin = true;

	auto& pluginRec = sPlugin.m_PluginTable[pluginId];
	pluginRec.m_nCmdNum = pluginId;
	::wcscpy_s(pluginRec.m_szId, L"TestWshPlugin");
	::wcscpy_s(pluginRec.m_szName, L"test-plugin");

	// ジャック初期化
	CJackManager::getInstance();

	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t1 = StartDialogCloser(LS(STR_PROPCOMMON));

	// 共通設定プロパティーシートを表示する
	pcTrayWnd->ExecCommand(nullptr, F_OPTION);

	std::error_code ec;
	std::filesystem::remove_all(pluginPath, ec);
}

/*!
 * タイプ別設定プロパティーシートの表示テスト
 */
TEST_F(TrayWndTest, ShowPropType001)
{
	// 表示されたタイプ別設定一覧を閉じるためのスレッドを起動する
	auto t1 = StartDialogCloser(L"タイプ別設定一覧");

	// 表示されたタイプ別設定を閉じるためのスレッドを起動する
	auto t2 = StartDialogCloser(LS(STR_PROPTYPE), [] (IUIAutomation* pUIAutomation, cxx::WindowMessage::Handle hWndDlg, std::stop_token st) {
		// キャンセルボタンを押下して閉じる
		EmulateInvokeButton(pUIAutomation, hWndDlg, IDCANCEL, st);
	});

	// タイプ別設定一覧ダイアログを表示する
	pcTrayWnd->ExecCommand(nullptr, F_TYPE_LIST);

	t2.join();
	t1.join();
}

/*!
 * トレイメニューのテスト
 *
 * 左クリックメニューからコマンドを実行する
 * 実行するコマンドは何でもよいので履歴とお気に入りの管理ダイアログを出しておく
 */
TEST_F(TrayWndTest, ShowTrayMenu001)
{
	// 表示された履歴とお気に入りの管理ダイアログを閉じる
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	ExerciseTrayMenu(L"履歴の管理(M)...", WM_LBUTTONDOWN, WM_LBUTTONUP);
}

/*!
 * トレイコンテキストメニューのテスト
 *
 * 右クリックメニューからコマンドを実行する
 * 実行するコマンドは何でもよいのでバージョン情報ダイアログを出しておく
 */
TEST_F(TrayWndTest, ShowContextMenu001)
{
	// 表示されたバージョン情報ダイアログを閉じる
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	ExerciseTrayMenu(L"バージョン情報(A)", WM_RBUTTONDOWN, WM_RBUTTONUP);
}

struct EditWndTest : public ::testing::Test, public window::EditorTestSuite, public window::UiaTestSuite {
	static constexpr HINSTANCE unusedArg1 = nullptr;

	static inline std::unique_ptr<CCommandLine> pCommandLine = nullptr;

	/*!
	 * テストスイートの開始前に1回だけ呼ばれる関数
	 */
	static void SetUpTestSuite()
	{
		// コマンドラインオブジェクトを用意する
		pCommandLine = std::make_unique<CCommandLine>();
		pCommandLine->ParseCommandLine(L"-PROF=", false);

		SetUpUia();

		SetUpEditor();

		CKeyMacroMgr::declare();
		CWSHMacroManager::declare();
	}

	/*!
	 * テストスイートの終了後に1回だけ呼ばれる関数
	 */
	static void TearDownTestSuite()
	{
		CMacroFactory::getInstance()->Unregister(CWSHMacroManager::Creator);
		CMacroFactory::getInstance()->Unregister(CKeyMacroMgr::Creator);

		TearDownEditor();

		TearDownUia();

		pCommandLine = nullptr;
	}

protected:
	std::unique_ptr<CMacroManagerBase> mgr;

	/*!
	 * テストが実行された直前に毎回呼ばれる関数
	 */
	void SetUp() override
	{
		ASSERT_NE(nullptr, pcEditWnd);
		ASSERT_NE(nullptr, pcEditDoc);
		ASSERT_EQ(nullptr, pcEditWnd->GetHwnd());
		mgr = CMacroFactory::getInstance()->Create(L"mac");
		ASSERT_NE(nullptr, mgr);
	}

	/*!
	 * テストが実行された直後に毎回呼ばれる関数
	 */
	void TearDown() override
	{
		// 強制的に「編集なし」にする
		if (pcEditWnd) EXPECT_EQ(nullptr, pcEditWnd->GetHwnd());
		if (pcEditDoc) pcEditDoc->m_cDocEditor.SetModified(false, false);

		// 強制的に「Grepモード」を解除する
		CEditApp::getInstance()->GetGrepAgent()->ResetGrepMode();

		// キューに溜まったメッセージは全部捨てる
		MSG msg{};
		while (::PeekMessageW(&msg, nullptr, 0L, 0L, PM_REMOVE)) ;

		mgr = nullptr;
	}

	/*!
	 * 共通設定プロパティーシートを表示する
	 */
	void ShowPropCommon(const std::optional<PropComSheetOrder>& optPageNum = std::nullopt) const
	{
		// シート番号の指定がある場合
		if (optPageNum.has_value()) {
			CEditApp::getInstance()->OpenPropertySheet(static_cast<int>(optPageNum.value()));
		}
		// シート番号の指定がない場合
		else {
			EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"OptionCommon()"), IsTrue());
			EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
		}
	}

	/*!
	 * タイプ別設定プロパティーシートを表示する
	 */
	void ShowPropType(const std::optional<PropTypeSheetOrder>& optPageNum = std::nullopt, const std::optional<CTypeConfig>& optDocType = std::nullopt) const
	{
		// シート番号の指定がある場合
		if (optPageNum.has_value()) {
			CEditApp::getInstance()->OpenPropertySheetTypes(static_cast<int>(optPageNum.value()), optDocType.value_or(GetDocument()->m_cDocType.GetDocumentType()));
		}
		// シート番号の指定がない場合
		else {
			EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"OptionType()"), IsTrue());
			EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
		}
	}

	//! A property page is a borrowed child of the current sheet. The UIA
	//! worker owns both the bounded wait and closing the modal dialog, even
	//! when a page-specific assertion returns early.
	[[nodiscard]] UiaWorker StartPropertyPageAction(std::wstring_view title, WindowAction action) const
	{
		return StartDialogCloser(title, [action = std::move(action)](
			IUIAutomation* automation, cxx::WindowMessage::Handle sheet, std::stop_token stop) {
			DWORD process = 0;
			const auto thread = ::GetWindowThreadProcessId(sheet, &process);
			ASSERT_NE(0u, thread);
			ASSERT_EQ(::GetCurrentProcessId(), process);
			::tests1::MessageDeadline deadline(1000);
			while (!stop.stop_requested() && deadline.Pending()) {
				DWORD_PTR reply = 0;
				if (::SendMessageTimeoutW(sheet, PSM_GETCURRENTPAGEHWND, 0, 0,
						SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 100, &reply)) {
					const auto page = cxx::WindowMessage::Sender(reply);
					if (page && ::IsChild(sheet, page)) {
						action(automation, page, stop);
						EmulateInvokeButton(automation, sheet, IDOK, stop);
						return;
					}
				}
				// Never take a message from the dialog owner's queue.
				if (!deadline.Wait(10, 0, 0)) break;
			}
			if (::GetWindowThreadProcessId(sheet, nullptr) == thread) {
				EXPECT_TRUE(::PostMessageW(sheet, WM_CLOSE, 0, 0));
			}
			ADD_FAILURE() << "No active page belonging to the settings dialog";
		});
	}

	[[nodiscard]] UiaWorker StartSettingsTransfer(std::wstring_view title, const std::filesystem::path& exportPath) const
	{
		return StartPropertyPageAction(title,
			[exportPath](IUIAutomation* pUIAutomation, cxx::WindowMessage::Handle hWndPage, std::stop_token st) {
				EmulateInvokeButton(pUIAutomation, hWndPage, L"エクスポート(X)...", st);
				EmulateEnterSaveFileName(pUIAutomation, exportPath, st);

				EmulateInvokeButton(pUIAutomation, hWndPage, L"インポート(I)...", st);
				EmulateEnterOpenFileName(pUIAutomation, exportPath, st);
			});
	}
};

TEST_F(EditWndTest, ColorScanBindsViewAndPositionAndResetsPreviousStrategy)
{
	static_assert(!std::is_default_constructible_v<SColorStrategyInfo>);
	static_assert(!std::is_copy_constructible_v<SColorStrategyInfo>);
	static_assert(!std::is_constructible_v<SColorStrategyInfo, CEditView&, DispPos&&>);

	auto& view = pcEditWnd->GetActiveView();
	DispPos position(8, 16);
	position.InitDrawPos(POINT{ 12, 32 });
	position.ForwardDrawCol(CLayoutXInt(5));
	SColorStrategyInfo scan(view, position);
	EXPECT_EQ(&view, &scan.View());
	EXPECT_EQ(&position, &scan.Position());
	scan.SaveLineStart();
	EXPECT_EQ(12, scan.LineStartX());
	EXPECT_EQ(52, position.GetDrawPos().x);
	scan.Position().ForwardDrawCol(CLayoutXInt(1));
	EXPECT_EQ(60, position.GetDrawPos().x);
	EXPECT_EQ(12, scan.LineStartX());

	CColorStrategyPool::getInstance()->NotifyOnStartScanLogic();
	scan.RestoreStrategy(COLORIDX_SEARCH, nullptr);
	CColor3Setting colors;
	scan.DoChangeColor(&colors);
	EXPECT_EQ(COLORIDX_SEARCH, colors.Foreground());
	EXPECT_EQ(COLORIDX_SEARCH, colors.WithoutSelection());
	scan.RestoreStrategy(COLORIDX_TEXT, nullptr);
	scan.DoChangeColor(&colors);
	EXPECT_EQ(COLORIDX_TEXT, colors.Foreground());
	EXPECT_EQ(COLORIDX_TEXT, colors.WithoutSelection());
	EXPECT_EQ(COLORIDX_TEXT, colors.Background());
}

TEST(KeyWordSet, InvalidNativeRowsNeverWrapOrMoveTheFollowingSet)
{
	auto keywords = std::make_unique<CKeyWordSetMgr>();
	ASSERT_TRUE(keywords->AddKeyWordSet(L"one", true));
	ASSERT_TRUE(keywords->AddKeyWordSet(L"two", true));
	ASSERT_EQ(0, keywords->AddKeyWord(0, L"alpha"));
	ASSERT_EQ(0, keywords->AddKeyWord(1, L"beta"));
	EXPECT_EQ(1, keywords->AddKeyWord(-1, L"invalid"));
	const auto invalid = [&](std::ptrdiff_t row) {
		EXPECT_EQ(nullptr, keywords->GetKeyWord(0, row));
		EXPECT_EQ(nullptr, keywords->UpdateKeyWord(0, row, L"changed"));
		EXPECT_EQ(2, keywords->DelKeyWord(0, row));
	};
	invalid(-1);
	invalid(1);
	if constexpr (sizeof(std::ptrdiff_t) > sizeof(int)) invalid(static_cast<std::ptrdiff_t>(1ULL << 32));
	EXPECT_STREQ(L"alpha", keywords->GetKeyWord(0, 0));
	EXPECT_STREQ(L"edited", keywords->UpdateKeyWord(0, 0, L"edited"));
	EXPECT_EQ(0, keywords->DelKeyWord(0, 0));
	EXPECT_EQ(nullptr, keywords->GetKeyWord(0, 0));
	EXPECT_STREQ(L"beta", keywords->GetKeyWord(1, 0));
}

TEST_F(EditWndTest, KeywordHighlightUsesItsBoundSetAndLongestCompleteMatch)
{
	auto keywords = std::make_unique<CKeyWordSetMgr>();
	ASSERT_TRUE(keywords->AddKeyWordSet(L"owned", true));
	ASSERT_EQ(0, keywords->AddKeyWord(0, L"alpha"));
	auto type = std::make_unique<STypeConfig>();
	std::array<int, MAX_KEYWORDSET_PER_TYPE> sets{};
	sets.fill(-1);
	sets[1] = 0;
	type->SetKeywordSets(sets);
	type->SetColorEnabled(COLORIDX_KEYWORD2, true);
	CColor_KeywordSet strategy(*keywords);
	strategy.Update(*type, false);
	const CStringRef input(L"alpha beta!", 11);
	ASSERT_TRUE(strategy.BeginColor(input, 0));
	EXPECT_EQ(COLORIDX_KEYWORD2, strategy.GetStrategyColor());
	EXPECT_TRUE(strategy.EndColor(input, 5));

	// The type did not change. The same mapping now has a longer keyword.
	ASSERT_EQ(0, keywords->AddKeyWord(0, L"alpha beta"));
	ASSERT_TRUE(strategy.BeginColor(input, 0));
	EXPECT_FALSE(strategy.EndColor(input, 5));
	EXPECT_TRUE(strategy.EndColor(input, 10));
	const CStringRef shortMatch(L"alpha other!", 12);
	ASSERT_TRUE(strategy.BeginColor(shortMatch, 0));
	EXPECT_TRUE(strategy.EndColor(shortMatch, 5));
	EXPECT_FALSE(strategy.BeginColor(input, 1));
	EXPECT_FALSE(strategy.BeginColor(input, input.GetLength()));
	sets[1] = MAX_SETNUM;
	type->SetKeywordSets(sets);
	EXPECT_FALSE(strategy.BeginColor(input, 0));
}

TEST(NumericColor, SuffixTerminatesExactlyOneUnitAfterAnEligibleNumber)
{
	CColor_Numeric strategy;
	const auto expectLength = [&strategy](const wchar_t* text, int expected) {
		const CStringRef input(text, std::wcslen(text));
		ASSERT_TRUE(strategy.BeginColor(input, 0));
		EXPECT_FALSE(strategy.EndColor(input, expected - 1));
		EXPECT_TRUE(strategy.EndColor(input, expected));
		EXPECT_FALSE(strategy.BeginColor(input, input.GetLength()));
		EXPECT_FALSE(strategy.BeginColor(input, -1));
	};
	expectLength(L"0x1L!", 4);
	expectLength(L"012l!", 4);
	expectLength(L"0.3F!", 4);
	expectLength(L"0E1L!", 4);
	expectLength(L"0l!", 2);
	expectLength(L"1.2L!", 3);
	expectLength(L"-1F!", 3);
	expectLength(L".5f!", 3);
	expectLength(L"0", 1);
	expectLength(L"1e", 1);
	expectLength(L"1e+", 1);
	// A CStringRef need not end with a NUL. A following digit belongs to
	// the next span, even when both spans use the same underlying buffer.
	const CStringRef singleZero(L"01", 1);
	ASSERT_TRUE(strategy.BeginColor(singleZero, 0));
	EXPECT_TRUE(strategy.EndColor(singleZero, 1));
}

TEST_F(EditWndTest, ColorStrategiesFollowOneLineEndPolicy)
{
	auto type = std::make_unique<STypeConfig>();
	type->SetStringRules(STRING_LITERAL_CPP, true, true, HEREDOC_PHP);
	CColor_LineComment comment;
	CColor_DoubleQuote quote;
	CColor_Heredoc heredoc;
	for (const bool extended : { false, true, false }) {
		SCOPED_TRACE(extended);
		comment.Update(*type, extended);
		quote.Update(*type, extended);
		heredoc.Update(*type, extended);

		EXPECT_EQ(extended, comment.EndColor(CStringRef(L"x\u0085", 2), 1));
		EXPECT_TRUE(comment.EndColor(CStringRef(L"x\n", 2), 1));
		const CStringRef unterminated(L"\"x\u2028", 3);
		ASSERT_TRUE(quote.BeginColor(unterminated, 0));
		EXPECT_EQ(extended, quote.EndColor(unterminated, 2));
		const CStringRef continued(L"\"\\\u2028", 3);
		ASSERT_TRUE(quote.BeginColor(continued, 0));
		EXPECT_FALSE(quote.EndColor(continued, 2));
		EXPECT_EQ(extended, heredoc.BeginColor(CStringRef(L"<<<ID\u2029", 6), 0));
		ASSERT_TRUE(heredoc.BeginColor(CStringRef(L"<<<ID\r\n", 7), 0));
		for (const auto terminator : { CStringRef(L"ID;\u0085", 4), CStringRef(L"ID\u2028", 3) }) {
			heredoc.InitStrategyStatus();
			EXPECT_FALSE(heredoc.EndColor(terminator, 0));
			EXPECT_EQ(extended, heredoc.EndColor(terminator, 2));
		}
	}
}

TEST_F(EditWndTest, ViewsBorrowTheOwningFramesFontsBeforeCreation)
{
	const auto& pane = pcEditWnd->GetActiveView();
	const auto& miniMap = pcEditWnd->GetMiniMap();
	ASSERT_EQ(nullptr, pane.GetHwnd());
	ASSERT_EQ(nullptr, miniMap.GetHwnd());

	const auto* const regular = pcEditWnd->GetViewFont(false);
	const auto* const overview = pcEditWnd->GetViewFont(true);
	ASSERT_NE(nullptr, regular);
	ASSERT_NE(nullptr, overview);
	EXPECT_NE(regular, overview);
	EXPECT_EQ(regular, &pane.GetFontset());
	// CMiniMapView acquires its dedicated font only in Create(..., true).
	EXPECT_EQ(regular, &miniMap.GetFontset());
}

TEST_F(EditWndTest, SearchHighlightUsesTheViewsCompiledPattern)
{
	auto view = std::make_unique<CEditView>(*pcEditWnd);
	const CStringRef text(L"dog cat", 7);
	CLogicInt start(-1);
	CLogicInt end(-1);

	EXPECT_EQ(0, view->MatchSearchHighlight(text, CLogicInt(1), start, end));
	EXPECT_EQ(CLogicInt(1), start);
	view->m_sCurSearchOption = SSearchOption(false, true, false);
	view->m_strCurSearchKey = L"cat";
	ASSERT_TRUE(view->CompileCurrentSearchPattern());
	view->m_strCurSearchKey.assign(128, L'x');
	EXPECT_STREQ(L"cat", view->CurrentSearchPattern().GetKey());
	EXPECT_EQ(1, view->MatchSearchHighlight(text, CLogicInt(0), start, end));
	EXPECT_EQ(CLogicInt(4), start);
	EXPECT_EQ(CLogicInt(7), end);

	view->m_sCurSearchOption = SSearchOption(true, true, false);
	view->m_strCurSearchKey = L"[a-z]+";
	ASSERT_TRUE(view->CompileCurrentSearchPattern());
	ASSERT_EQ(1, view->MatchSearchHighlight(text, CLogicInt(0), start, end));
	EXPECT_EQ(CLogicInt(0), start);
	EXPECT_EQ(CLogicInt(3), end);
	ASSERT_EQ(1, view->MatchSearchHighlight(text, end, start, end));
	EXPECT_EQ(CLogicInt(4), start);
	EXPECT_EQ(CLogicInt(7), end);

	view->m_strCurSearchKey = L"[a-z";
	EXPECT_FALSE(view->CompileCurrentSearchPattern());
	EXPECT_EQ(nullptr, view->CurrentSearchPattern().GetKey());
	EXPECT_EQ(0, view->MatchSearchHighlight(text, CLogicInt(0), start, end));

	view->m_sCurSearchOption = SSearchOption(false, true, true);
	view->m_strCurSearchKey = L"dog cat";
	ASSERT_TRUE(view->CompileCurrentSearchPattern());
	view->m_strCurSearchKey = L"cat";
	EXPECT_EQ(2, view->MatchSearchHighlight(text, CLogicInt(4), start, end));
	EXPECT_EQ(CLogicInt(4), start);
	EXPECT_EQ(CLogicInt(7), end);
	EXPECT_EQ(0, view->MatchSearchHighlight(text, CLogicInt(5), start, end));
}

TEST_F(EditWndTest, AppModeCopiesAndBoundsTheGrepCaption)
{
	auto& mode = *CAppMode::getInstance();
	const std::wstring original = mode.GetGrepKey();
	std::wstring source(SFilePathLong::BUFFER_COUNT + 8, L'x');
	mode.SetGrepKey(source);
	source.front() = L'y';
	EXPECT_EQ(std::wstring(SFilePathLong::BUFFER_COUNT - 1, L'x'), mode.GetGrepKey());
	mode.SetGrepKey(L"");
	EXPECT_STREQ(L"", mode.GetGrepKey());
	mode.SetGrepKey(original);
}

TEST_F(EditWndTest, AppModeReleasesOnlyItsOwnDebugWindow)
{
	using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;
	WindowHolder window{ ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
		nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(window);
	ScopedEditWindowAttachment attachment(*pcEditWnd, window.get());
	auto& mode = *CAppMode::getInstance();
	ASSERT_FALSE(mode.IsDebugMode());
	const auto shared = legacy::shareddata::OpenSharedDataCapabilities(*pcEditWnd->GetShareData());
	const auto previous = shared.WindowEndpoints().Snapshot().DebugWindow();
	const auto wasView = mode.IsViewMode();
	const auto owner = cxx::WindowMessage::ToWord(window.get());
	shared.WindowEndpointWriter().SetDebugWindow(0);
	mode.SetViewMode(true);
	mode.SetDebugModeON();
	EXPECT_TRUE(mode.IsDebugMode());
	EXPECT_FALSE(mode.IsViewMode());
	EXPECT_EQ(owner, shared.WindowEndpoints().Snapshot().DebugWindow());

	const auto other = cxx::WindowMessage::ToWord(::GetDesktopWindow());
	shared.WindowEndpointWriter().SetDebugWindow(other);
	mode.SetDebugModeOFF();
	EXPECT_EQ(other, shared.WindowEndpoints().Snapshot().DebugWindow());
	EXPECT_TRUE(mode.IsDebugMode());
	shared.WindowEndpointWriter().SetDebugWindow(owner);
	mode.SetDebugModeOFF();
	EXPECT_EQ(0u, shared.WindowEndpoints().Snapshot().DebugWindow());
	EXPECT_FALSE(mode.IsDebugMode());

	shared.WindowEndpointWriter().SetDebugWindow(previous);
	mode.SetViewMode(wasView);
}

TEST_F(EditWndTest, WindowSizeCommandsUseTheReceivingViewFrame)
{
	using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;
	const auto makeWindow = [] {
		return ::CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"",
			WS_OVERLAPPEDWINDOW, 40, 40, 160, 120, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	};
	WindowHolder first{ makeWindow() };
	WindowHolder second{ makeWindow() };
	ASSERT_TRUE(first);
	ASSERT_TRUE(second);
	::ShowWindow(first.get(), SW_SHOWNOACTIVATE);
	::ShowWindow(second.get(), SW_SHOWNOACTIVATE);

	auto& view = pcEditWnd->GetActiveView();
	ScopedEditWindowAttachment original(*pcEditWnd, first.get());
	ASSERT_TRUE(mgr->LoadKeyMacroStr(unusedArg1, L"WinMinimize()"));
	ASSERT_TRUE(mgr->ExecKeyMacro(&view, 0));
	EXPECT_TRUE(::IsIconic(first.get()));
	EXPECT_FALSE(::IsIconic(second.get()));

	{
		ScopedEditWindowAttachment replacement(*pcEditWnd, second.get());
		ASSERT_TRUE(mgr->ExecKeyMacro(&view, 0));
		EXPECT_TRUE(::IsIconic(second.get()));
		ASSERT_TRUE(mgr->LoadKeyMacroStr(unusedArg1, L"WinRestore()"));
		ASSERT_TRUE(mgr->ExecKeyMacro(&view, 0));
		EXPECT_FALSE(::IsIconic(second.get()));
		EXPECT_TRUE(::IsIconic(first.get()));
	}
	ASSERT_TRUE(mgr->ExecKeyMacro(&view, 0));
	EXPECT_FALSE(::IsIconic(first.get()));

	// No view child HWND exists in this fixture. Closing still targets the
	// frame, never an unaddressed thread message or the temporary window.
	ASSERT_TRUE(mgr->LoadKeyMacroStr(unusedArg1, L"WinClose()"));
	ASSERT_TRUE(mgr->ExecKeyMacro(&view, 0));
	MSG pending{};
	ASSERT_TRUE(::PeekMessageW(&pending, first.get(), MYWM_CLOSE, MYWM_CLOSE, PM_REMOVE));
	EXPECT_EQ(first.get(), pending.hwnd);
	EXPECT_FALSE(::PeekMessageW(&pending, second.get(), MYWM_CLOSE, MYWM_CLOSE, PM_REMOVE));
}

TEST_F(EditWndTest, MouseWheelForwardingStopsWhenChildPropagatesToFrame)
{
	MouseWheelForwardTestState state(*pcEditWnd);
	using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;
	WindowHolder parent{ CreateMouseWheelForwardTestParent(state) };
	ASSERT_TRUE(parent);

	ScopedEditWindowAttachment attachment(*pcEditWnd, parent.get());
	ASSERT_EQ(parent.get(), pcEditWnd->GetHwnd());
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	::UpdateWindow(parent.get());

	WindowHolder child{ CreateMouseWheelForwardTestChild(parent.get()) };
	ASSERT_TRUE(child);

	RECT childRect{};
	ASSERT_TRUE(::GetWindowRect(child.get(), &childRect));
	const POINT screen{
		(childRect.left + childRect.right) / 2,
		(childRect.top + childRect.bottom) / 2,
	};
	ASSERT_EQ(child.get(), ::WindowFromPoint(screen));

	const auto point = MAKELPARAM(
		static_cast<WORD>(screen.x), static_cast<WORD>(screen.y));
	EXPECT_EQ(0L, pcEditWnd->DispatchEvent(
		parent.get(), WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), point));
	state.ExpectReturn(parent.get(), MAKEWPARAM(0, WHEEL_DELTA), point);
}

TEST_F(EditWndTest, HoveredScrollTargetKeepsTabStripWheelPath)
{
	MouseWheelForwardTestState state(*pcEditWnd);
	using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;
	WindowHolder parent{ CreateMouseWheelForwardTestParent(state) };
	ASSERT_TRUE(parent);

	ScopedEditWindowAttachment attachment(*pcEditWnd, parent.get());
	ASSERT_EQ(parent.get(), pcEditWnd->GetHwnd());
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	::UpdateWindow(parent.get());

	ASSERT_EQ(nullptr, pcEditWnd->m_cTabWnd.GetHwnd());
	ScopedTabWindow tabs(pcEditWnd->m_cTabWnd, parent.get());
	const auto tabRoot = pcEditWnd->m_cTabWnd.GetHwnd();
	const auto tabControl = pcEditWnd->m_cTabWnd.TabControl();
	ASSERT_NE(nullptr, tabRoot);
	ASSERT_NE(nullptr, tabControl);
	ASSERT_TRUE(::SetWindowPos(tabRoot, nullptr, 0, 0, 120, 32, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW));
	ASSERT_TRUE(::SetWindowPos(tabControl, nullptr, 10, 5, 80, 20, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW));
	WindowHolder tabDescendant{ CreateMouseWheelForwardTestChild(tabControl, 0, 0, 60, 14) };
	ASSERT_TRUE(tabDescendant);

	RECT rootRect{};
	ASSERT_TRUE(::GetWindowRect(tabRoot, &rootRect));
	const POINT rootScreen{ rootRect.right - 5, rootRect.bottom - 5 };
	ASSERT_EQ(tabRoot, ::WindowFromPoint(rootScreen));
	EXPECT_EQ(nullptr, pcEditWnd->HoveredScrollTarget(rootScreen));

	RECT descendantRect{};
	ASSERT_TRUE(::GetWindowRect(tabDescendant.get(), &descendantRect));
	const POINT descendantScreen{
		(descendantRect.left + descendantRect.right) / 2,
		(descendantRect.top + descendantRect.bottom) / 2,
	};
	ASSERT_EQ(tabDescendant.get(), ::WindowFromPoint(descendantScreen));
	EXPECT_EQ(nullptr, pcEditWnd->HoveredScrollTarget(descendantScreen));
}

TEST_F(EditWndTest, LogicalEditorTabsSelectAndCloseOpaqueCoreInputs)
{
	using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;
	WindowHolder parent{ ::CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
		40, 40, 480, 60, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(parent);
	std::vector<std::string> selected;
	std::vector<std::string> closed;
	ASSERT_FALSE(pcEditWnd->m_cTabWnd.HasEditorProjection());
	ASSERT_EQ(nullptr, pcEditWnd->m_cTabWnd.GetHwnd());
	ScopedTabWindow tabs(pcEditWnd->m_cTabWnd, parent.get());
	const auto tabControl = pcEditWnd->m_cTabWnd.TabControl();
	ASSERT_NE(nullptr, tabControl);
	::ShowWindow(pcEditWnd->m_cTabWnd.GetHwnd(), SW_SHOWNOACTIVATE);
	ASSERT_TRUE(pcEditWnd->m_cTabWnd.SetEditorProjection({
		{ "legacy.editor.1", L"notes.txt", L"C:\\work\\notes.txt" },
		{ "senp.readonly.1", L"Issue #296", L"Issue #296" },
	}, std::string("senp.readonly.1"),
		[&](const std::string_view id) { selected.emplace_back(id); },
		[&](const std::string_view id) { closed.emplace_back(id); }));
	EXPECT_EQ(2, TabCtrl_GetItemCount(tabControl));
	EXPECT_EQ(1, TabCtrl_GetCurSel(tabControl));

	// The working copy stays dirty under a readonly tab. Its decoration
	// must never activate the hidden input or rebuild the native tab list.
	// Windows does not retain invalid regions under a hidden parent.
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	ASSERT_TRUE(::IsWindowVisible(tabControl));
	::ValidateRect(tabControl, nullptr);
	pcEditWnd->m_cTabWnd.SetProjectedDirtyInput("legacy.editor.1");
	EXPECT_TRUE(::GetUpdateRect(tabControl, nullptr, FALSE));
	::ValidateRect(tabControl, nullptr);
	pcEditWnd->m_cTabWnd.SetProjectedDirtyInput("legacy.editor.1");
	EXPECT_FALSE(::GetUpdateRect(tabControl, nullptr, FALSE));
	pcEditWnd->m_cTabWnd.SetProjectedDirtyInput({});
	EXPECT_TRUE(::GetUpdateRect(tabControl, nullptr, FALSE));
	EXPECT_EQ(1, TabCtrl_GetCurSel(tabControl));
	EXPECT_TRUE(selected.empty() && closed.empty());

	RECT first{};
	ASSERT_TRUE(TabCtrl_GetItemRect(tabControl, 0, &first));
	const auto firstCenter = MAKELPARAM((first.left + first.right) / 2, (first.top + first.bottom) / 2);
	EXPECT_EQ(0L, ::SendMessageW(tabControl, WM_LBUTTONDOWN, 0, firstCenter));
	EXPECT_EQ(0L, ::SendMessageW(tabControl, WM_LBUTTONUP, 0, firstCenter));
	ASSERT_EQ(1u, selected.size());
	EXPECT_EQ("legacy.editor.1", selected.front());

	RECT second{};
	ASSERT_TRUE(TabCtrl_GetItemRect(tabControl, 1, &second));
	const auto secondCenter = MAKELPARAM((second.left + second.right) / 2, (second.top + second.bottom) / 2);
	EXPECT_EQ(0L, ::SendMessageW(tabControl, WM_MBUTTONUP, 0, secondCenter));
	ASSERT_EQ(1u, closed.size());
	EXPECT_EQ("senp.readonly.1", closed.front());
	pcEditWnd->m_cTabWnd.ClearEditorProjection();
	EXPECT_FALSE(pcEditWnd->m_cTabWnd.HasEditorProjection());
}

TEST_F(EditWndTest, TabCaptureAndCallbacksStayWithThePressedInput)
{
	using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;
	WindowHolder parent{ ::CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
		40, 40, 480, 60, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(parent);
	auto& tabs = pcEditWnd->m_cTabWnd;
	ASSERT_EQ(nullptr, tabs.GetHwnd());
	std::vector<std::string> selected;
	std::vector<std::string> closed;
	ScopedTabWindow scope(tabs, parent.get());
	const auto control = tabs.TabControl();
	ASSERT_NE(nullptr, control);
	auto project = [&](std::string id) {
		return tabs.SetEditorProjection({ { id, L"notes.txt", L"notes" } }, id,
			[&](std::string_view input) { selected.emplace_back(input); },
			[&](std::string_view input) { closed.emplace_back(input); });
	};
	ASSERT_TRUE(project("first"));
	RECT item{};
	ASSERT_TRUE(TabCtrl_GetItemRect(control, 0, &item));
	const auto center = MAKELPARAM((item.left + item.right) / 2, (item.top + item.bottom) / 2);
	::SendMessageW(control, WM_LBUTTONDOWN, 0, center);
	ASSERT_TRUE(project("replacement"));
	::SendMessageW(control, WM_LBUTTONUP, 0, center);
	EXPECT_TRUE(selected.empty());
	EXPECT_NE(control, ::GetCapture());

	// Replace the projection from inside the command. Its argument and
	// callable must survive the replacement even when the command fails.
	ASSERT_TRUE(tabs.SetEditorProjection({ { "original", L"notes.txt", L"notes" } }, "original",
		[&](std::string_view input) {
			EXPECT_NE(control, ::GetCapture());
			EXPECT_TRUE(project("after"));
			selected.emplace_back(input);
			throw std::runtime_error("selection did not commit");
		},
		[&](std::string_view input) { closed.emplace_back(input); }));
	::SendMessageW(control, WM_LBUTTONDOWN, 0, center);
	::SendMessageW(control, WM_LBUTTONUP, 0, center);
	::SendMessageW(control, WM_LBUTTONUP, 0, center);
	EXPECT_EQ(std::vector<std::string>({ "original" }), selected);
	EXPECT_TRUE(closed.empty());
	::SendMessageW(control, WM_MBUTTONUP, 0, center);
	EXPECT_EQ(std::vector<std::string>({ "after" }), closed);

	ASSERT_TRUE(::DestroyWindow(control));
	EXPECT_EQ(nullptr, tabs.TabControl());
	tabs.Close();
	EXPECT_FALSE(tabs.HasEditorProjection());
	EXPECT_EQ(nullptr, tabs.GetHwnd());
}

TEST(WheelInput, CommandsPreserveAxisDirectionAndSignedNativeDistance)
{
	const auto check = [](EFunctionCode command, bool horizontal, int direction) {
		const auto motion = CEditView::WheelInput::FromCommand(command, 0);
		EXPECT_EQ(command, motion.command);
		EXPECT_EQ(horizontal, motion.horizontal);
		EXPECT_EQ(direction * WHEEL_DELTA, motion.delta);
		EXPECT_EQ(direction * 15, CEditView::WheelInput::FromCommand(command, 15).delta);
		EXPECT_EQ(direction * -40, CEditView::WheelInput::FromCommand(command, -40).delta);
		EXPECT_EQ(0, CEditView::WheelInput::FromCommand(command, 0x10000).delta);
	};
	check(F_WHEELUP, false, 1);
	check(F_WHEELDOWN, false, -1);
	check(F_WHEELLEFT, true, -1);
	check(F_WHEELRIGHT, true, 1);
	check(F_WHEELPAGEUP, false, 1);
	check(F_WHEELPAGEDOWN, false, -1);
	check(F_WHEELPAGELEFT, true, -1);
	check(F_WHEELPAGERIGHT, true, 1);
}

TEST(MonitorWorkRect, MissingMonitorClearsEitherRequestedOutput)
{
	RECT work{ 1, 2, 3, 4 };
	RECT screen{ 5, 6, 7, 8 };
	const RECT empty{};
	EXPECT_FALSE(GetMonitorWorkRect(static_cast<HMONITOR>(nullptr), &work, nullptr));
	EXPECT_TRUE(::EqualRect(&empty, &work));
	EXPECT_EQ(5, screen.left);
	EXPECT_FALSE(GetMonitorWorkRect(static_cast<HMONITOR>(nullptr), nullptr, &screen));
	EXPECT_TRUE(::EqualRect(&empty, &screen));
}

TEST(WaitCursor, NestedWaitBorrowsCaptureAndDoesNotReleaseAnotherOwner)
{
	cxx::ResourceHolder<&::DestroyWindow> first{ ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
		0, 0, 1, 1, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	cxx::ResourceHolder<&::DestroyWindow> second{ ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
		0, 0, 1, 1, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(first);
	ASSERT_TRUE(second);
	{
		CWaitCursor outer(first.get());
		EXPECT_EQ(first.get(), ::GetCapture());
		{
			CWaitCursor inner(first.get());
			EXPECT_EQ(first.get(), ::GetCapture());
		}
		EXPECT_EQ(first.get(), ::GetCapture());
		::SetCapture(second.get());
	}
	EXPECT_EQ(second.get(), ::GetCapture());
	::ReleaseCapture();
}

TEST_F(EditWndTest, FailedReadReleasesProgressAndRestartsAtTheSamePercent)
{
	cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
		40, 40, 640, 80, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(parent);
	ScopedEditWindowAttachment attachment(*pcEditWnd, parent.get());
	auto& bar = pcEditWnd->m_cStatusBar;
	ASSERT_EQ(nullptr, bar.GetStatusHwnd());
	bar.CreateStatusBar();
	const auto control = bar.GetProgressHwnd();
	ASSERT_NE(nullptr, control);
	const auto shown = [control] { return (::GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0; };
	const auto position = [control] { return cxx::WindowMessage::Send<int>(control, PBM_GETPOS); };
	SLoadInfo load;
	CProgressSubject reader;
	pcVisualProgress->OnBeforeLoad(&load);
	EXPECT_THROW(pcEditDoc->RunWithProgress(reader, [&] {
		reader.NotifyProgress(35);
		EXPECT_EQ(35, position());
		EXPECT_TRUE(shown());
		throw CFlowInterruption{};
	}), CFlowInterruption);
	EXPECT_EQ(ELoadFinalizationStatus::Succeeded, pcVisualProgress->OnFinalLoad(LOADED_INTERRUPT));
	EXPECT_EQ(0, position());
	EXPECT_FALSE(shown());
	EXPECT_NE(parent.get(), ::GetCapture());
	pcVisualProgress->OnBeforeLoad(&load);
	pcVisualProgress->OnProgress(35);
	EXPECT_EQ(35, position());
	pcVisualProgress->OnAfterLoad(load);
	EXPECT_FALSE(shown());

	const SSaveInfo save;
	pcVisualProgress->OnBeforeSave(save);
	pcVisualProgress->OnProgress(57);
	EXPECT_EQ(ELoadFinalizationStatus::Succeeded, pcVisualProgress->OnFinalLoad(LOADED_OK));
	EXPECT_EQ(57, position());
	EXPECT_TRUE(shown());
	pcVisualProgress->OnFinalSave(SAVED_FAILURE);
	EXPECT_FALSE(shown());
	bar.DestroyStatusBar();
}

TEST_F(EditWndTest, EditProgressIsScopedAndFinishesOnce)
{
	cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
		40, 40, 640, 80, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(parent);
	ScopedEditWindowAttachment attachment(*pcEditWnd, parent.get());
	auto& bar = pcEditWnd->m_cStatusBar;
	ASSERT_EQ(nullptr, bar.GetStatusHwnd());
	bar.CreateStatusBar();
	const auto control = bar.GetProgressHwnd();
	ASSERT_NE(nullptr, control);
	const auto shown = [control] { return (::GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0; };
	const auto position = [control] { return cxx::WindowMessage::Send<int>(control, PBM_GETPOS); };
	auto& view = pcEditWnd->GetActiveView();
	{
		CEditView::EditProgress progress(view, true);
		EXPECT_TRUE(shown());
		progress.Update(1, 4);
		EXPECT_EQ(25, position());
		progress.Update(1, 0);
		EXPECT_EQ(25, position());
		CEditView::EditProgress disabled(view, false);
		disabled.Update(1, 1);
		disabled.Finish();
		EXPECT_EQ(25, position());
		EXPECT_TRUE(shown());
		progress.Finish();
		EXPECT_FALSE(shown());
		progress.Update(4, 4);
		EXPECT_EQ(25, position());
		// A later edit can use the same control before this object leaves scope.
		::ShowWindow(control, SW_SHOW);
	}
	EXPECT_TRUE(shown());
	{
		CEditView::EditProgress progress(view, true);
		EXPECT_EQ(0, position());
		progress.Update(4, 4);
		EXPECT_EQ(100, position());
	}
	EXPECT_FALSE(shown());
	bar.DestroyStatusBar();
}

TEST_F(EditWndTest, StatusBarCommandsSurviveRepaintAndNativeTeardown)
{
	cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
		40, 40, 640, 80, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(parent);
	ScopedEditWindowAttachment attachment(*pcEditWnd, parent.get());
	cxx::ResourceHolder<&::DeleteObject, HBITMAP> bitmap{ ::CreateBitmap(640, 80, 1, 32, nullptr) };
	cxx::ResourceHolder<&::DeleteDC> dc{ ::CreateCompatibleDC(nullptr) };
	ASSERT_TRUE(bitmap && dc);
	ASSERT_NE(nullptr, ::SelectObject(dc.get(), bitmap.get()));
	const auto color = RGB(12, 23, 34);
	::SetTextColor(dc.get(), color);
	::SetBkMode(dc.get(), OPAQUE);
	std::vector<std::string> commands;
	std::string arguments;
	CMainStatusBar bar(*pcEditWnd);
	bar.CreateStatusBar();
	const auto window = bar.GetStatusHwnd();
	ASSERT_NE(nullptr, window);
	::SendMessageW(window, WM_SIZE, 0, 0);
	RECT bounds{};
	ASSERT_TRUE(::GetClientRect(window, &bounds));
	ASSERT_GT(bounds.bottom, 2);
	const auto paint = [&] {
		::SendMessageW(window, WM_PRINTCLIENT, cxx::WindowMessage::ToWord(dc.get()), PRF_CLIENT);
	};
	workbench::statusbar::StatusbarViewModel visibility;
	ASSERT_TRUE(visibility.SetHidden("status.host", true));
	bar.SetStatusbarViewSnapshot(visibility.Snapshot());
	CMainStatusBar::ProblemsStatusbarState problems;
	problems.ShowVisibilityWarning(L"Show problems");
	bar.SetProblemsStatus(std::move(problems));
	bar.SetWorkbenchCommandCallback([&](std::string_view command, std::string_view json) {
		bar.SetWorkbenchCommandCallback({});
		bar.SetProblemsStatus({});
		paint();
		paint();
		commands.emplace_back(command);
		arguments = json;
		throw std::runtime_error("command failed");
	});
	paint();
	EXPECT_EQ(color, ::GetTextColor(dc.get()));
	EXPECT_EQ(OPAQUE, ::GetBkMode(dc.get()));
	const auto point = MAKELPARAM(1, bounds.bottom / 2);
	::SendMessageW(window, WM_LBUTTONUP, 0, point);
	::SendMessageW(window, WM_LBUTTONUP, 0, point);
	EXPECT_EQ(std::vector<std::string>({ "workbench.action.openSettings" }), commands);
	EXPECT_EQ(R"(["@id:problems.visibility"])", arguments);

	ASSERT_TRUE(::DestroyWindow(window));
	EXPECT_EQ(nullptr, bar.GetStatusHwnd());
	EXPECT_EQ(nullptr, bar.GetProgressHwnd());
	bar.SetStatusbarViewSnapshot({});
	bar.CreateStatusBar();
	ASSERT_NE(nullptr, bar.GetStatusHwnd());
	bar.DestroyStatusBar();
	EXPECT_EQ(nullptr, bar.GetStatusHwnd());
	EXPECT_EQ(nullptr, bar.GetProgressHwnd());
}

TEST_F(EditWndTest, OnCreate101)
{
	EXPECT_EQ(-1, pcEditWnd->DispatchEvent(nullptr, WM_CREATE, 0L, 0L));
}

TEST_F(EditWndTest, OnDestroy101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_DESTROY, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnMove101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_MOVE, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnSize101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_SIZE, SIZE_RESTORED, 0L), IsFalse());
}

TEST_F(EditWndTest, OnSetFocus101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_SETFOCUS, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnEnable101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_ENABLE, TRUE, 0L), IsFalse());
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_ENABLE, FALSE, 0L), IsFalse());
}

TEST_F(EditWndTest, OnSetText101)
{
	pcEditWnd->DispatchEvent(nullptr, WM_SETTEXT, 0L, cxx::WindowMessage::ToLong(L"title-from-test"));
}

TEST_F(EditWndTest, OnClose101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_CLOSE, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnQueryEndSession101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_QUERYENDSESSION, 0L, 0L), IsTrue());
}

TEST_F(EditWndTest, OnShowWindow101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_SHOWWINDOW, FALSE, 0L), IsFalse());
}

TEST_F(EditWndTest, OnPaintIcon101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_PAINTICON, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnIconEraseBkgnd101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_ICONERASEBKGND, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnWindowPosChanged101)
{
	WINDOWPOS wp{};
	wp.flags = SWP_SHOWWINDOW;
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_WINDOWPOSCHANGED, 0L, cxx::WindowMessage::ToLong(&wp)), IsFalse());
}

TEST_F(EditWndTest, OnWindowPosChanged102)
{
	WINDOWPOS wp{};
	wp.flags = SWP_HIDEWINDOW;
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_WINDOWPOSCHANGED, 0L, cxx::WindowMessage::ToLong(&wp)), IsFalse());
}

TEST_F(EditWndTest, OnHScroll101)
{
	pcEditWnd->DispatchEvent(nullptr, WM_HSCROLL, MAKEWPARAM(SB_LINELEFT, 0), 0L);
}

TEST_F(EditWndTest, OnVScroll101)
{
	pcEditWnd->DispatchEvent(nullptr, WM_VSCROLL, MAKEWPARAM(SB_LINEUP, 0), 0L);
}

TEST_F(EditWndTest, OnMenuSelect101)
{
	pcEditWnd->DispatchEvent(nullptr, WM_MENUSELECT, 0L, 0L);
}

TEST_F(EditWndTest, OnNotify101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_NOTIFY, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnHelp101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_HELP, 0L, 0L), IsTrue());

	HELPINFO hi{};
	hi.iContextType = HELPINFO_WINDOW;
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_HELP, 0L, cxx::WindowMessage::ToLong(&hi)), IsTrue());
}

TEST_F(EditWndTest, OnCommand101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_COMMAND, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnCommand102)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	auto& history = pcEditWnd->GetShareData()->History();
	const auto saved = std::make_unique<SShare_History>(history);
	CRecentFolder recent;
	recent.DeleteAllItem();
	EXPECT_TRUE(recent.AppendItemText(L"C:\\"));

	// ファイルを開くダイアログを表示する
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_COMMAND, MAKEWPARAM(IDM_SELOPENFOLDER, 0), 0L), IsFalse());

	history = *saved;
}

TEST_F(EditWndTest, OnSysCommand101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_SYSCOMMAND, SC_CLOSE, 0L), IsFalse());
}

TEST_F(EditWndTest, OnTimer101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_TIMER, 2 /* IDT_EDITCHECK */, 0L), IsFalse());
}

TEST_F(EditWndTest, OnExitMenuLoop101)
{
	pcEditWnd->DispatchEvent(nullptr, WM_EXITMENULOOP, 0L, 0L);
}

TEST_F(EditWndTest, OnInitMenuPopup101)
{
	EXPECT_EQ(0, pcEditWnd->DispatchEvent(nullptr, WM_INITMENUPOPUP, 0L, 0L));
}

TEST_F(EditWndTest, OnDropFiles101)
{
	EXPECT_EQ(0, pcEditWnd->DispatchEvent(nullptr, WM_DROPFILES, 0L, 0L));
}

TEST_F(EditWndTest, OnThemeChanged101)
{
	EXPECT_EQ(0, pcEditWnd->DispatchEvent(nullptr, WM_THEMECHANGED, 0L, 0L));
}

TEST_F(EditWndTest, OnMenuChar101)
{
	pcEditWnd->DispatchEvent(nullptr, WM_MENUCHAR, 0L, 0L);
}

TEST_F(EditWndTest, OnCopy101)
{
	pcEditWnd->DispatchEvent(nullptr, WM_COPY, 0L, 0L);
}

TEST_F(EditWndTest, OnPaste101)
{
	pcEditWnd->DispatchEvent(nullptr, WM_PASTE, 0L, 0L);
}

TEST_F(EditWndTest, OnMyWmGetLineData101)
{
	auto& lines = GetDocument()->m_cDocLineMgr;
	const auto index = cxx::WindowMessage::ToWord(static_cast<int>(lines.GetLineCount()));
	const auto read = [&](cxx::WindowMessage::Word number, cxx::WindowMessage::Long offset) {
		return pcEditWnd->DispatchEvent(nullptr, MYWM_GETLINEDATA, number, offset);
	};
	auto* buffer = pcEditWnd->GetShareData()->Exchange().GetWorkBuffer<EDIT_CHAR>();
	ASSERT_NE(nullptr, buffer);
	buffer[0] = L'!';
	EXPECT_EQ(-2, read(index + 1, 0));
	EXPECT_EQ(-2, read(cxx::WindowMessage::ToWord(-1), 0));
	EXPECT_EQ(-3, read(index, -1));
	EXPECT_EQ(-3, read(index, 1));
	EXPECT_EQ(0, read(index, 0));
	EXPECT_EQ(L'!', buffer[0]);

	auto* line = lines.AddNewLine();
	ASSERT_NE(nullptr, line);
	line->SetDocLineString(L"a\0b\r\n", 5, false);
	EXPECT_EQ(4, read(index, 1));
	EXPECT_EQ(std::wstring_view(L"\0b\r\n", 4), std::wstring_view(buffer, 4));
	EXPECT_EQ(-3, read(index, 6));
	EXPECT_EQ(0, read(index, 5));
	lines.DeleteLine(line);
	EXPECT_EQ(0, read(index, 0));
	EXPECT_EQ(-3, read(index, 4));
	EXPECT_EQ(std::wstring_view(L"\0b\r\n", 4), std::wstring_view(buffer, 4));
}

TEST_F(EditWndTest, OnMyWmUipiCheck101)
{
	constexpr cxx::WindowMessage::Long expected = 0x1234;
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, MYWM_UIPI_CHECK, 0L, expected), Eq(expected));
}

TEST_F(EditWndTest, OnMyWmAllowActivate101)
{
	pcEditWnd->DispatchEvent(nullptr, MYWM_ALLOWACTIVATE, 0L, 0L);
}

TEST_F(EditWndTest, OnMyWmChangeSetting101)
{
	EXPECT_EQ(0, pcEditWnd->DispatchEvent(nullptr, MYWM_CHANGESETTING, 0L, int(PM_CHANGESETTING_ALL)));
}

TEST_F(EditWndTest, OnMyWmSaveEditState101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, MYWM_SAVEEDITSTATE, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnMyWmSetActivePane101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, MYWM_SETACTIVEPANE, cxx::WindowMessage::ToWord(-1), 0L), IsFalse());
}

TEST(LayoutViewPosition, PixelOffsetRetainsItsOriginalCharacterWidthAcrossFontChanges)
{
	CLogicPointEx saved;
	EXPECT_EQ(0, saved.ScaledPixelOffset(CLayoutInt(16)));
	saved.SetPixelOffset(CLayoutInt(3), CLayoutInt(8));
	EXPECT_EQ(6, saved.ScaledPixelOffset(CLayoutInt(16)));
	EXPECT_EQ(3, saved.ScaledPixelOffset(CLayoutInt(8)));
	saved.ClearPixelOffset();
	EXPECT_EQ(0, saved.ScaledPixelOffset(CLayoutInt(16)));
	saved.SetPixelOffset(CLayoutInt(4), CLayoutInt(0));
	EXPECT_EQ(0, saved.ScaledPixelOffset(CLayoutInt(8)));
}

TEST(CaretScrollHistory, EachViewOwnsItsThrottleAcrossTickWrapAndDragChanges)
{
	CaretScrollHistory first;
	CaretScrollHistory second;
	DWORD start = 0xfffffff0u;
	EXPECT_EQ(CLayoutInt(2), first.Admit(CLayoutInt(2), false, start));
	EXPECT_EQ(CLayoutInt(0), first.Admit(CLayoutInt(2), true, start + 30u));
	EXPECT_EQ(CLayoutInt(2), second.Admit(CLayoutInt(2), false, start + 30u));
	EXPECT_EQ(CLayoutInt(2), first.Admit(CLayoutInt(2), true, start + 31u));
	EXPECT_EQ(CLayoutInt(0), first.Admit(CLayoutInt(-1), true, start + 111u));
	EXPECT_EQ(CLayoutInt(-1), first.Admit(CLayoutInt(-1), true, start + 112u));
}

TEST_F(EditWndTest, ShortLinesAndSplitViewsKeepThePreferredCaretColumn)
{
	auto& view = pcEditWnd->GetActiveView();
	CCaret source(&view, pcEditWnd->GetDocument());
	CCaret destination(&view, pcEditWnd->GetDocument());
	source.SetCaretLayoutPos(CLayoutPoint(17, 0));
	source.RememberCurrentColumn();
	source.SetCaretLayoutPos(CLayoutPoint(3, 1));
	source.CopyCaretStatus(&destination);
	EXPECT_EQ(CLayoutPoint(3, 1), destination.GetCaretLayoutPos());
	EXPECT_EQ(CLayoutInt(17), destination.PreferredColumn());
	destination.RememberCurrentColumn();
	EXPECT_EQ(CLayoutInt(3), destination.PreferredColumn());
	EXPECT_EQ(CLayoutInt(17), source.PreferredColumn());

	auto& selection = view.GetSelectionInfo();
	selection.RememberMousePosition(CMyPoint(25, 40));
	EXPECT_TRUE(selection.IsNearPreviousClick(CMyPoint(21, 43), 4, 3));
	EXPECT_FALSE(selection.IsNearPreviousClick(CMyPoint(21, 44), 4, 3));
}

TEST_F(EditWndTest, OnMyWmSetCaretPos101)
{
	pcEditWnd->GetShareData()->Exchange().Caret() = CLogicPoint(0, 0);
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, MYWM_SETCARETPOS, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnMyWmGetCaretPos101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, MYWM_GETCARETPOS, 0L, 0L), IsFalse());
}

TEST_F(EditWndTest, OnMyWmGetLineCount101)
{
	const auto lineCount = pcEditWnd->DispatchEvent(nullptr, MYWM_GETLINECOUNT, 0L, 0L);
	EXPECT_THAT(lineCount, Ge(0));
}

TEST_F(EditWndTest, OnMyWmAddStringLenW101)
{
	auto* pWork = pcEditWnd->GetShareData()->Exchange().GetWorkBuffer<EDIT_CHAR>();
	::wcscpy_s(pWork, 4, L"abc");
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, MYWM_ADDSTRINGLEN_W, 3, 0L), IsFalse());
}

TEST_F(EditWndTest, OnLButtonDown101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 20)), IsFalse());
}

TEST_F(EditWndTest, OnMouseWheel101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(10, 20)), IsFalse());
}

TEST_F(EditWndTest, OnLButtonUp101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_LBUTTONUP, 0L, MAKELPARAM(10, 20)), IsFalse());
}

TEST_F(EditWndTest, OnNCLButtonDown101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_NCLBUTTONDOWN, 0L, MAKELPARAM(10, 20)), IsFalse());
}

TEST_F(EditWndTest, OnNCLButtonUp101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_NCLBUTTONUP, 0L, MAKELPARAM(10, 20)), IsFalse());
}

TEST_F(EditWndTest, OnLButtonDblClk101)
{
	EXPECT_THAT(pcEditWnd->DispatchEvent(nullptr, WM_LBUTTONDBLCLK, 0L, MAKELPARAM(10, 20)), IsFalse());
}

namespace {

// Always exercise a backslash followed by 't' and a quote, regardless of
// checkout location. Only the two files owned by this fixture are removed.
struct MacroDocumentFiles final {
	const std::filesystem::path directory = std::filesystem::temp_directory_path()
		/ (L"test-editor's-files-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(::GetTickCount64()));
	const std::filesystem::path target = directory / L"backup-agent-target.txt";
	const std::filesystem::path backup = directory / L"backup-agent-target.bak";

	MacroDocumentFiles()
	{
		if (!std::filesystem::create_directory(directory)) throw std::runtime_error("Macro test directory already exists");
	}

	~MacroDocumentFiles()
	{
		std::error_code error;
		for (const auto& path : { target, backup, directory }) {
			std::filesystem::remove(path, error);
			EXPECT_FALSE(error) << error.message();
		}
	}

	std::wstring OpenMacro() const
	{
		std::wostringstream command;
		command << L"FileOpen(" << std::quoted(target.native(), L'\'') << L", 99, 0, '無題1')";
		return command.str();
	}
};

} // namespace

TEST(AutoSaveTimer, CompletionPreservesDisablingDuringSaveAndRejectsReentry)
{
	DWORD now = 0xfffffff0u;
	CPassiveTimer timer([&now] { return now; });
	CommonSetting_Backup settings{};
	settings.EnableAutoBackup(true);
	settings.SetAutoBackupInterval(0);
	timer.Configure(settings);
	++now;
	timer.RunIfDue([] { FAIL() << "The minimum interval is one minute"; });

	int runs = 0;
	now += 59999;
	timer.RunIfDue([&] {
		++runs;
		now += 60000;
		timer.RunIfDue([&] { ++runs; });
		settings.EnableAutoBackup(false);
		timer.Configure(settings);
	});
	EXPECT_EQ(1, runs);
	now += 60000;
	timer.RunIfDue([&] { ++runs; });
	EXPECT_EQ(1, runs);
}

TEST(AutoSaveTimer, ExceptionRestartsIntervalFromCompletionWithoutLosingTheNextSave)
{
	DWORD now = 0;
	CPassiveTimer timer([&now] { return now; });
	CommonSetting_Backup settings{};
	settings.EnableAutoBackup(true);
	settings.SetAutoBackupInterval(1);
	timer.Configure(settings);
	now += 60000;
	EXPECT_THROW(timer.RunIfDue([&] {
		now += 60000;
		throw std::runtime_error("save failed");
	}), std::runtime_error);

	int runs = 0;
	now += 59999;
	timer.Configure(settings);
	timer.RunIfDue([&] { ++runs; });
	EXPECT_EQ(0, runs);
	++now;
	timer.RunIfDue([&] { ++runs; });
	EXPECT_EQ(1, runs);
}

/*!
 * 上書き保存時バックアップのテスト
 */
TEST_F(EditWndTest, FileSaveWithBackupAgent001)
{
	auto& sBackup = pcEditWnd->GetShareData()->EditCommonSettings().m_sBackup;
	const CommonSetting_Backup backupOld = sBackup;

	const MacroDocumentFiles files;
	CCurrentDirectoryBackupPoint workingDirectory;
	const auto& targetPath = files.target;
	const auto& backupPath = files.backup;

	{
		std::wofstream fos(targetPath);
		fos << L"line1" << std::endl;
	}

	sBackup.m_bBackUp = true;
	sBackup.m_bBackUpDialog = false;
	sBackup.SetBackupType(1);
	sBackup.m_bBackUpFolder = false;
	sBackup.m_bBackUpPathAdvanced = false;
	sBackup.m_bBackUpDustBox = false;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, files.OpenMacro().c_str()), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
	EXPECT_STREQ(targetPath.c_str(), pcEditDoc->m_cDocFile.GetFilePath());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"Replace('line1', 'line1x')"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"FileSave()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	EXPECT_THAT(fexist(backupPath), IsTrue());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"FileClose()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	sBackup.m_bBackUpFolder = true;
	sBackup.m_szBackUpFolder = L"%COMDESKTOP%";

	SFilePath newPath;
	EXPECT_TRUE(CBackupAgent::FormatBackUpPath(newPath, std::size(newPath), backupPath.c_str(), sBackup));
	EXPECT_THAT(newPath, StrEq(LR"(C:\Users\Public\Desktop\backup-agent-target.bak)"));

	sBackup = backupOld;
}

/*!
 * CEditDoc::GetDataObjectのテスト
 */
TEST_F(EditWndTest, GetDocDataObject001)
{
	const MacroDocumentFiles files;
	CCurrentDirectoryBackupPoint workingDirectory;
	const auto& targetPath = files.target;

	cxx::com_pointer<IDataObject> pDataObject;
	EXPECT_HRESULT_SUCCEEDED(GetDocument()->GetDataObject(&pDataObject));
	EXPECT_THAT(pDataObject, IsNull());

	{
		std::wofstream fos(targetPath);
		fos << L"line1" << std::endl;
	}

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, files.OpenMacro().c_str()), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
	EXPECT_STREQ(targetPath.c_str(), pcEditDoc->m_cDocFile.GetFilePath());

	ASSERT_HRESULT_SUCCEEDED(GetDocument()->GetDataObject(&pDataObject));
	ASSERT_THAT(pDataObject, NotNull());

	const auto cfFormat = static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(CFSTR_FILENAMEW));

	FORMATETC format = { cfFormat, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	STGMEDIUM medium = {};
	EXPECT_THAT(pDataObject->GetData(&format, &medium), S_OK);
	EXPECT_THAT(medium.tymed, TYMED_HGLOBAL);

	ASSERT_THAT(medium.hGlobal, NotNull());

	cxx::GlobalWString memory{ medium.hGlobal };
	EXPECT_THAT(memory.wstring(), StrEq(targetPath.native()));

	// 独自仕様のチェック
	format.cfFormat = CF_UNICODETEXT;
	
	EXPECT_THAT(pDataObject->GetData(&format, &medium), S_OK);
	EXPECT_THAT(medium.tymed, TYMED_HGLOBAL);

	ASSERT_THAT(medium.hGlobal, NotNull());
	memory = cxx::GlobalWString{ medium.hGlobal };

	EXPECT_THAT(memory.wstring(), StrEq(targetPath.native()));

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"FileClose()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

TEST_F(EditWndTest, DialogBindsBeforeInitializationAndDefersEarlyTimers)
{
	class Probe final : public CDialog {
	public:
		BOOL OnInitDialog() override
		{
			EXPECT_NE(nullptr, GetHwnd());
			EXPECT_EQ(cxx::WindowMessage::ToLong(static_cast<CDialog*>(this)), ::GetWindowLongPtrW(GetHwnd(), DWLP_USER));
			::SendMessageW(GetHwnd(), WM_TIMER, 811, 0);
			return CDialog::OnInitDialog();
		}
		BOOL OnTimer(UINT_PTR id) override
		{
			m_timer = id;
			return TRUE;
		}
		[[nodiscard]] UINT_PTR Timer() const noexcept { return m_timer; }
	private:
		UINT_PTR m_timer = 0;
	};
	Probe dialog;
	const auto window = dialog.DoModeless(unusedArg1, pcEditWnd->GetHwnd(), IDD_OPERATIONRUNNING, SW_HIDE);
	ASSERT_NE(nullptr, window);
	EXPECT_EQ(window, dialog.GetHwnd());
	EXPECT_EQ(cxx::WindowMessage::ToLong(&dialog), ::GetWindowLongPtrW(window, DWLP_USER));
	EXPECT_EQ(0u, dialog.Timer());
	constexpr auto timer = static_cast<UINT_PTR>(-2);
	::SendMessageW(window, WM_TIMER, timer, 0);
	EXPECT_EQ(timer, dialog.Timer());

	EXPECT_TRUE(::DestroyWindow(window));
	EXPECT_EQ(nullptr, dialog.GetHwnd());
	ASSERT_NE(nullptr, dialog.DoModeless(unusedArg1, pcEditWnd->GetHwnd(), IDD_OPERATIONRUNNING, SW_HIDE));
	dialog.CloseDialog(IDCANCEL);
	EXPECT_EQ(nullptr, dialog.GetHwnd());
}

TEST_F(EditWndTest, DialogReleasesModelessViewOnFailureAndClose)
{
	class Probe final : public CModelessViewDialog {
	public:
		using CModelessViewDialog::BoundView;
		using CModelessViewDialog::ShowForView;
	};
	Probe dialog;
	auto& view = pcEditWnd->GetActiveView();
	CEditView detached(*pcEditWnd);
	dialog.ChangeView(detached);
	EXPECT_EQ(nullptr, dialog.BoundView());
	EXPECT_EQ(nullptr, dialog.ShowForView(unusedArg1, nullptr, IDD_OPERATIONRUNNING, SW_HIDE));
	dialog.ChangeView(view);
	ASSERT_EQ(&view, dialog.BoundView());
	EXPECT_EQ(nullptr, dialog.ShowForView(unusedArg1, nullptr, 0xffff, SW_HIDE));
	EXPECT_EQ(nullptr, dialog.BoundView());
	dialog.ChangeView(view);
	ASSERT_NE(nullptr, dialog.ShowForView(unusedArg1, nullptr, IDD_OPERATIONRUNNING, SW_HIDE));
	EXPECT_EQ(&view, dialog.BoundView());
	dialog.ChangeView(detached);
	EXPECT_EQ(nullptr, dialog.BoundView());
	dialog.ChangeView(view);
	dialog.CloseDialog(IDCANCEL);
	EXPECT_EQ(nullptr, dialog.BoundView());
}

TEST_F(EditWndTest, DialogCompletionKeysRequireTheOriginalAttachedView)
{
	CHokanMgr completion;
	auto& view = pcEditWnd->GetActiveView();
	CEditView detached(*pcEditWnd);
	const auto parent = pcEditWnd->GetHwnd();
	EXPECT_EQ(nullptr, completion.DoModeless(unusedArg1, parent, detached));
	EXPECT_EQ(-2, completion.KeyProc(VK_DOWN, 0));
	const auto window = completion.DoModeless(unusedArg1, parent, view);
	ASSERT_NE(nullptr, window);
	EXPECT_EQ(nullptr, completion.DoModeless(unusedArg1, parent, detached));
	EXPECT_EQ(window, completion.GetHwnd());
	EXPECT_EQ(-1, completion.KeyProc(VK_DOWN, 0));
	completion.ChangeView(detached);
	EXPECT_EQ(-2, completion.KeyProc(VK_DOWN, 0));
	EXPECT_FALSE(completion.DispatchEvent(window, WM_IME_SETCONTEXT, 0, 0));
	completion.ChangeView(view);
	EXPECT_EQ(-1, completion.KeyProc(VK_DOWN, 0));
	completion.CloseDialog(IDCANCEL);
	EXPECT_EQ(-2, completion.KeyProc(VK_DOWN, 0));
}

TEST_F(EditWndTest, DialogRejectsCommandsFromAnotherParentOrControlId)
{
	class Probe final : public CDialog {
	public:
		BOOL OnEnChange(ControlSource control) override { return control.id == 2194; }
	};
	Probe dialog;
	CDialog other;
	const auto host = dialog.DoModeless(unusedArg1, nullptr, IDD_OPERATIONRUNNING, SW_HIDE);
	const auto unrelated = other.DoModeless(unusedArg1, nullptr, IDD_OPERATIONRUNNING, SW_HIDE);
	ASSERT_NE(nullptr, host);
	ASSERT_NE(nullptr, unrelated);
	const auto createEdit = [](auto parent, int id) {
		return ::CreateWindowExW(0, L"EDIT", L"", WS_CHILD, 0, 0, 1, 1, parent,
			std::bit_cast<HMENU>(cxx::WindowMessage::ToWord(id)), ::GetModuleHandleW(nullptr), nullptr);
	};
	const auto own = createEdit(host, 2194);
	const auto wrongId = createEdit(host, 2195);
	const auto foreign = createEdit(unrelated, 2194);
	ASSERT_NE(nullptr, own);
	ASSERT_NE(nullptr, wrongId);
	ASSERT_NE(nullptr, foreign);
	const auto notify = [&](auto sender) {
		return dialog.DispatchEvent(host, WM_COMMAND, MAKEWPARAM(2194, EN_CHANGE),
			cxx::WindowMessage::ToLong(sender));
	};
	EXPECT_TRUE(notify(own));
	EXPECT_FALSE(notify(wrongId));
	EXPECT_FALSE(notify(foreign));
	EXPECT_FALSE(notify(nullptr));
}

TEST_F(EditWndTest, DialogRecreatesExternallyDestroyedSizeGrip)
{
	class Probe final : public CDialog {
	public:
		Probe() : CDialog(true) {}
		using CDialog::CreateSizeBox;
	};
	Probe dialog;
	const auto host = dialog.DoModeless(unusedArg1, nullptr, IDD_OPERATIONRUNNING, SW_HIDE);
	ASSERT_NE(nullptr, host);
	dialog.CreateSizeBox();
	const auto child = ::FindWindowExW(host, nullptr, WC_SCROLLBARW, nullptr);
	ASSERT_NE(nullptr, child);
	dialog.CreateSizeBox();
	EXPECT_EQ(nullptr, ::FindWindowExW(host, child, WC_SCROLLBARW, nullptr));
	ASSERT_TRUE(::DestroyWindow(child));
	dialog.CreateSizeBox();
	const auto replacement = ::FindWindowExW(host, nullptr, WC_SCROLLBARW, nullptr);
	ASSERT_NE(nullptr, replacement);
	dialog.CloseDialog(IDCANCEL);
	EXPECT_FALSE(::IsWindow(replacement));
}

TEST_F(EditWndTest, DialogRestoresWorkspaceOriginWithoutChangingOversizedBounds)
{
	class Probe final : public CDialog {
	public:
		RECT Place(RECT bounds)
		{
			RestoreSavedBounds(bounds);
			// 左にあるモニタに左・上のタスクバー相当の余白を設ける。
			FitToWorkspace({ -1000, -100, 0, 700 }, { -960, -80, 0, 700 });
			SaveBounds(bounds);
			return bounds;
		}
	};
	Probe dialog;
	const auto wide = dialog.Place({ -800, 50, 400, 250 });
	EXPECT_EQ(-1000, wide.left);
	EXPECT_EQ(50, wide.top);
	EXPECT_EQ(1200, wide.right - wide.left);
	EXPECT_EQ(200, wide.bottom - wide.top);
	const auto edge = dialog.Place({ -100, 600, 200, 800 });
	EXPECT_EQ(-42, edge.right);
	EXPECT_EQ(678, edge.bottom);
	const auto inside = dialog.Place({ -950, -95, -700, -50 });
	EXPECT_EQ(-950, inside.left);
	EXPECT_EQ(-95, inside.top);
}

TEST_F(EditWndTest, DialogDecodesActivationAndSignedMenuCoordinates)
{
	class Probe final : public CDialog {
	public:
		BOOL OnActivate(bool active) override { return active; }
		BOOL OnContextMenu(cxx::WindowMessage::Handle source, POINT screen) override
		{
			return source == ::GetDesktopWindow() && screen.x == -240 && screen.y == -10;
		}
	};
	Probe dialog;
	EXPECT_TRUE(dialog.DispatchEvent(nullptr, WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, 1), 0));
	EXPECT_TRUE(dialog.DispatchEvent(nullptr, WM_ACTIVATE, MAKEWPARAM(WA_CLICKACTIVE, 0), 0));
	EXPECT_FALSE(dialog.DispatchEvent(nullptr, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 1), 0));
	EXPECT_TRUE(dialog.DispatchEvent(nullptr, WM_CONTEXTMENU,
		cxx::WindowMessage::ToWord(::GetDesktopWindow()), MAKELPARAM(-240, -10)));
}

TEST_F(EditWndTest, DialogBorrowsDrawingAndTrackingRecordsOnlyForTheirMessages)
{
	class Probe final : public CDialog {
	public:
		BOOL OnDrawItem(const DRAWITEMSTRUCT& item) override { return item.CtlID == 41; }
		BOOL OnMinMaxInfo(MINMAXINFO& limits) override
		{
			return LimitResize(limits, { 100, 80 }, { 2, 3 });
		}
		BOOL OnNotify(NMHDR* info) override { return info && info->idFrom == 41; }
	};
	Probe dialog;
	for (const auto message : { WM_DRAWITEM, WM_NOTIFY, WM_GETMINMAXINFO, WM_HELP }) {
		EXPECT_FALSE(dialog.DispatchEvent(nullptr, message, 0, 0));
	}
	DRAWITEMSTRUCT item{};
	item.CtlID = 41;
	EXPECT_TRUE(dialog.DispatchEvent(nullptr, WM_DRAWITEM, 41, cxx::WindowMessage::ToLong(&item)));
	NMHDR header{};
	header.idFrom = 41;
	EXPECT_TRUE(dialog.DispatchEvent(nullptr, WM_NOTIFY, 41, cxx::WindowMessage::ToLong(&header)));
	MINMAXINFO limits{};
	EXPECT_FALSE(dialog.DispatchEvent(nullptr, WM_GETMINMAXINFO, 0, cxx::WindowMessage::ToLong(&limits)));
	EXPECT_EQ(100, limits.ptMinTrackSize.x);
	EXPECT_EQ(80, limits.ptMinTrackSize.y);
	EXPECT_EQ(200, limits.ptMaxTrackSize.x);
	EXPECT_EQ(240, limits.ptMaxTrackSize.y);
}

/*!
 * キャンセルダイアログの表示テスト
 */
TEST_F(EditWndTest, DeferredCancelDialogClosesAfterEdit)
{
	struct Dialog final : CDlgCancel {
		explicit Dialog(int& destroyed) : count(destroyed) {}
		~Dialog() override { ++count; }
	private:
		int& count;
	};
	int destroyed = 0;
	CDlgCancel::CloseAfterEdit(std::make_unique<Dialog>(destroyed));
	EXPECT_EQ(1, destroyed);

	auto dialog = std::make_unique<Dialog>(destroyed);
	const auto window = dialog->DoModeless(unusedArg1, pcEditWnd->GetHwnd(), IDD_OPERATIONRUNNING);
	ASSERT_NE(nullptr, window);
	CDlgCancel::CloseAfterEdit(std::move(dialog));
	EXPECT_TRUE(::IsWindow(window));
	EXPECT_EQ(1, destroyed);
	MSG message{};
	ASSERT_TRUE(::PeekMessageW(&message, window, WM_CLOSE, WM_CLOSE, PM_REMOVE));
	::DispatchMessageW(&message);
	EXPECT_FALSE(::IsWindow(window));
	EXPECT_EQ(2, destroyed);
}

TEST_F(EditWndTest, ShowDlgCancel001)
{
	CDlgCancel cDlgCancel;

	const auto hWnd = pcEditWnd->GetHwnd();

	const auto first = cDlgCancel.DoModeless(unusedArg1, hWnd, IDD_GREPRUNNING);
	ASSERT_NE(nullptr, first);
	EXPECT_FALSE(cDlgCancel.IsCanceled());
	dialog::ModalDialogCloser::CloseDialogByCancel(first);
	EXPECT_TRUE(cDlgCancel.IsCanceled());
	EXPECT_TRUE(::IsWindow(first));
	EXPECT_EQ(nullptr, cDlgCancel.DoModeless(unusedArg1, hWnd, IDD_GREPRUNNING));
	EXPECT_TRUE(cDlgCancel.IsCanceled());
	cDlgCancel.CloseDialog(0);
	ASSERT_NE(nullptr, cDlgCancel.DoModeless(unusedArg1, hWnd, IDD_GREPRUNNING));
	EXPECT_FALSE(cDlgCancel.IsCanceled());
	cDlgCancel.CloseDialog(0);
}

/*!
 * 検索ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgFind001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	pcEditWnd->m_cDlgFind.DoModeless(unusedArg1, pcEditWnd->GetHwnd(), pcEditWnd->GetActiveView());
	pcEditWnd->m_cDlgFind.CloseDialog(0);
}

/*!
 * 検索ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgFind101)
{
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"SearchDialog()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	pcEditWnd->m_cDlgFind.CloseDialog(0);
}

/*!
 * アウトライン解析ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgFuncList001)
{
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"Outline(0)"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"Outline(1)"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	pcEditWnd->m_cDlgFuncList.CloseDialog(0);
	EXPECT_EQ(nullptr, pcEditWnd->m_cDlgFuncList.GetHwnd());
	EXPECT_FALSE(pcEditWnd->m_cDlgFuncList.HasCurrentWorkbenchModel());
}

/*!
 * 置換ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgReplace001)
{
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ReplaceDialog()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	pcEditWnd->m_cDlgReplace.CloseDialog(0);
}

/*!
 * バージョン情報ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgAbout101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer([this] (auto hWndDlg) {
		std::vector<INPUT> inputs{};
		RECT rc{};
		WCHAR text[2048]{};

		EXPECT_NE(::GetDlgItem(hWndDlg, IDC_STATIC_ABOUT_NAME), nullptr);
		::GetDlgItemTextW(hWndDlg, IDC_STATIC_ABOUT_NAME, text, int(std::size(text)));
		EXPECT_EQ(std::wstring_view(text), GetAppName());

		::GetDlgItemTextW(hWndDlg, IDC_STATIC_ABOUT_VERSION, text, int(std::size(text)));
		EXPECT_NE(std::wstring_view(text).find(L"  |  "), std::wstring_view::npos);
		EXPECT_EQ(std::wstring_view(text).find(L"開発版"), std::wstring_view::npos);

		::GetDlgItemTextW(hWndDlg, IDC_EDIT_ABOUT, text, int(std::size(text)));
		EXPECT_NE(std::wstring_view(text).find(L"Sakura Editor NEXT"), std::wstring_view::npos);
		::GetDlgItemTextW(hWndDlg, IDC_EDIT_VER, text, int(std::size(text)));
		EXPECT_NE(std::wstring_view(text).find(L"Compiler:"), std::wstring_view::npos);
#ifdef _DEBUG
		EXPECT_NE(std::wstring_view(text).find(L" WPD WIN"), std::wstring_view::npos);
#else
		EXPECT_NE(std::wstring_view(text).find(L" WPR WIN"), std::wstring_view::npos);
#endif
		EXPECT_NE(std::wstring_view(text).find(L"Modified:"), std::wstring_view::npos);
		EXPECT_NE(::GetDlgItem(hWndDlg, IDC_STATIC_ABOUT_BUILD_HEADING), nullptr);
		EXPECT_NE(::GetDlgItem(hWndDlg, IDC_STATIC_ABOUT_LINKS_HEADING), nullptr);
		EXPECT_NE(::GetDlgItem(hWndDlg, IDC_STATIC_ABOUT_COPYRIGHT), nullptr);
		::GetDlgItemTextW(hWndDlg, IDC_STATIC_ABOUT_COPYRIGHT, text, int(std::size(text)));
		EXPECT_NE(std::wstring_view(text).find(L"Norio Nakatani"), std::wstring_view::npos);
		EXPECT_NE(::GetDlgItem(hWndDlg, IDC_STATIC_ABOUT_FORK_COPYRIGHT), nullptr);
		::GetDlgItemTextW(hWndDlg, IDC_STATIC_ABOUT_FORK_COPYRIGHT, text, int(std::size(text)));
		EXPECT_EQ(std::wstring_view(text), L"Copyright (C) 2026 Tsuyoshi Otake");
		auto lastLink = ::GetDlgItem(hWndDlg, IDC_STATIC_URL_CAPTION);
		for (const int id : {IDC_STATIC_GIT_CAPTION, IDC_STATIC_URL_CI_BUILD_CAPTION, IDC_STATIC_URL_GITHUB_CAPTION}) {
			if (const auto candidate = ::GetDlgItem(hWndDlg, id); candidate != nullptr) lastLink = candidate;
		}
		RECT lastLinkRect{};
		RECT authorRect{};
		RECT allowedGap{0, 0, 0, 12};
		const bool hasGeometry = ::GetWindowRect(lastLink, &lastLinkRect)
			&& ::GetWindowRect(::GetDlgItem(hWndDlg, IDC_STATIC_ABOUT_AUTHOR), &authorRect)
			&& ::MapDialogRect(hWndDlg, &allowedGap);
		EXPECT_TRUE(hasGeometry);
		if (hasGeometry) EXPECT_LE(authorRect.top - lastLinkRect.bottom, allowedGap.bottom);
		const auto projectLink = ::GetDlgItem(hWndDlg, IDC_STATIC_URL_UR);
		EXPECT_EQ(::GetNextDlgTabItem(hWndDlg, ::GetDlgItem(hWndDlg, IDOK), FALSE), projectLink);
		if (projectLink) {
			// The link must coexist with the control's existing user-data slot.
			const auto previous = ::SetWindowLongPtrW(projectLink, GWLP_USERDATA, 42);
			WCHAR original[512]{};
			::GetWindowTextW(projectLink, original, static_cast<int>(std::size(original)));
			RECT shortLink{}, longLink{};
			EXPECT_TRUE(::SetWindowTextW(projectLink, L"short"));
			EXPECT_TRUE(::GetWindowRect(projectLink, &shortLink));
			EXPECT_TRUE(::SetWindowTextW(projectLink, L"a longer URL label"));
			EXPECT_TRUE(::GetWindowRect(projectLink, &longLink));
			EXPECT_LT(shortLink.right - shortLink.left, longLink.right - longLink.left);
			EXPECT_TRUE(::SetWindowTextW(projectLink, original));
			EXPECT_EQ(42, ::GetWindowLongPtrW(projectLink, GWLP_USERDATA));
			::SetWindowLongPtrW(projectLink, GWLP_USERDATA, previous);
		}
		auto lastTabLink = projectLink;
		for (const int id : {IDC_STATIC_URL_GIT, IDC_STATIC_URL_CI_BUILD,
			IDC_STATIC_URL_GITHUB_COMMIT, IDC_STATIC_URL_GITHUB_PR}) {
			if (const auto candidate = ::GetDlgItem(hWndDlg, id); candidate != nullptr) lastTabLink = candidate;
		}
		EXPECT_EQ(::GetNextDlgTabItem(hWndDlg, lastTabLink, FALSE), ::GetDlgItem(hWndDlg, IDC_BUTTON_COPY));

		EXPECT_THAT(::GetWindowRect(::GetDlgItem(hWndDlg, IDC_STATIC_URL_UR), &rc), IsTrue());
		inputs.emplace_back(MakeMouseInputMove((rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2));

		EXPECT_THAT(::GetWindowRect(::GetDlgItem(hWndDlg, IDC_STATIC_URL_GIT), &rc), IsTrue());
		inputs.emplace_back(MakeMouseInputMove((rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2));

		EXPECT_THAT(SendInput(inputs), Eq(std::size(inputs)));

		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"About()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * ファイル比較ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgCompare001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	CDlgCompare cDlgCompare;
	const auto hWnd = pcEditWnd->GetHwnd();
	cxx::WindowMessage::Handle hWndCompareWnd = nullptr;
	cDlgCompare.DoModal(unusedArg1, hWnd, L"", hWndCompareWnd);
}

/*!
 * ファイル比較ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgCompareRejectsUnboundListRow)
{
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle owner) {
		const auto list = ::GetDlgItem(owner, IDC_LIST_FILES);
		const auto row = cxx::WindowMessage::Send<int>(list, LB_ADDSTRING, 0, L"Other window");
		EXPECT_GE(row, 0);
		cxx::WindowMessage::Send(list, LB_SETITEMDATA, row, owner);
		cxx::WindowMessage::Send(list, LB_SETCURSEL, row);
		cxx::WindowMessage::Send(owner, WM_COMMAND, IDOK);
	});
	CDlgCompare dialog;
	const auto owner = pcEditWnd->GetHwnd();
	auto selected = owner;
	EXPECT_FALSE(dialog.DoModal(unusedArg1, owner, L"", selected));
	EXPECT_EQ(owner, selected);
}

TEST_F(EditWndTest, ShowDlgCompare101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	CDlgCompare cDlgCompare;
	const auto hWnd = pcEditWnd->GetHwnd();
	cxx::WindowMessage::Handle hWndCompareWnd = nullptr;
	cDlgCompare.DoModal(unusedArg1, hWnd, L"", hWndCompareWnd);
}

/*!
 * コントロールコード入力ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgCtrlCode001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	using target = CDlgCtrlCode;
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"CtrlCodeDialog()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * コントロールコード入力ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgCtrlCodeResolvesAlternateKeyAfterRowRemoval)
{
	CDlgCtrlCode target;
	dialog::ModalDialogCloser closer([&target](cxx::WindowMessage::Handle window) {
		const auto list = ::GetDlgItem(window, IDC_LIST_CTRLCODE);
		EXPECT_TRUE(ListView_DeleteItem(list, 0));
		NMLVKEYDOWN key{};
		key.hdr = { list, IDC_LIST_CTRLCODE, LVN_KEYDOWN };
		key.wVKey = 0x00df;
		// WM_NOTIFY returns the dialog's message result, not the modal
		// result. Do not issue a second EndDialog after the key was accepted.
		cxx::WindowMessage::Send(window, WM_NOTIFY, key.hdr.idFrom, &key);
		if (target.GetCharCode() != 0x001f) {
			cxx::WindowMessage::Send(window, WM_COMMAND, IDCANCEL);
		}
	});
	EXPECT_EQ(TRUE, target.DoModal(unusedArg1, pcEditWnd->GetHwnd()));
	EXPECT_EQ(0x001f, target.GetCharCode());
}

TEST_F(EditWndTest, ShowDlgCtrlCode101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"CtrlCodeDialog()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * Diff差分ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgDiff001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	using target = CDlgDiff;
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"DiffDialog()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * Diff差分ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgDiffExternalPathHasNoWindowOrStaleEncoding)
{
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle owner) {
		::CheckDlgButton(owner, IDC_RADIO_DIFF_DST1, BST_CHECKED);
		::CheckDlgButton(owner, IDC_RADIO_DIFF_DST2, BST_UNCHECKED);
		::SetDlgItemTextW(owner, IDC_EDIT_DIFF_DST, L"other.txt");
		cxx::WindowMessage::Send(owner, WM_COMMAND, IDOK);
	});
	CDlgDiff dialog;
	ASSERT_EQ(TRUE, dialog.DoModal(unusedArg1, pcEditWnd->GetHwnd(), L"source.txt"));
	EXPECT_STREQ(L"other.txt", dialog.Destination().Path());
	EXPECT_EQ(nullptr, dialog.DestinationWindow());
	EXPECT_EQ(CODE_ERROR, dialog.Destination().Encoding());
	EXPECT_FALSE(dialog.Destination().IsModified());
}

TEST_F(EditWndTest, ShowDlgDiff101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"DiffDialog()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * 外部コマンド実行ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgExec001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		// プログラムを起動させに行く。
		::SetDlgItemTextW(hWndDlg, IDC_COMBO_m_szCommand, L"ctags.exe --version");
		::CheckDlgButtonBool(hWndDlg, IDC_CHECK_GETSTDOUT, true);
		::CheckDlgButtonBool(hWndDlg, IDC_RADIO_EDITWINDOW, true);
		::CheckDlgButtonBool(hWndDlg, IDC_CHECK_CUR_DIR, true);
		::SetDlgItemTextW(hWndDlg, IDC_COMBO_CUR_DIR, GetExeFileName().parent_path().c_str());

		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	using target = CDlgExec;
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ExecCommandDialog()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * 外部コマンド実行ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgExec101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ExecCommandDialog()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * 履歴とお気に入りの管理ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgFavorite001)
{
	bool inspected = false;
	dialog::ModalDialogCloser closer([&inspected] (auto hWndDlg) {
		constexpr int lists[] = {
			IDC_LIST_FAVORITE_FILE, IDC_LIST_FAVORITE_FOLDER, IDC_LIST_FAVORITE_EXCEPTMRU,
			IDC_LIST_FAVORITE_SEARCH, IDC_LIST_FAVORITE_REPLACE, IDC_LIST_FAVORITE_GREP_FILE,
			IDC_LIST_FAVORITE_GREP_FOLDER, IDC_LIST_FAVORITE_CMD, IDC_LIST_FAVORITE_CUR_DIR,
		};
		const auto tabs = ::GetDlgItem(hWndDlg, IDC_TAB_FAVORITE);
		EXPECT_EQ(int(std::size(lists)), TabCtrl_GetItemCount(tabs));
		EXPECT_EQ(0, TabCtrl_GetCurSel(tabs));
		for (int index = 0; index < int(std::size(lists)); ++index) {
			if (index != 0) {
				TabCtrl_SetCurSel(tabs, index);
				NMHDR changed{ tabs, IDC_TAB_FAVORITE, TCN_SELCHANGE };
				::SendMessageW(hWndDlg, WM_NOTIFY, IDC_TAB_FAVORITE, cxx::WindowMessage::ToLong(&changed));
			}
			for (int item = 0; item < int(std::size(lists)); ++item) {
				const auto list = ::GetDlgItem(hWndDlg, lists[item]);
				EXPECT_NE(nullptr, list);
				EXPECT_EQ(item == index, (::GetWindowLongPtrW(list, GWL_STYLE) & WS_VISIBLE) != 0);
			}
			const auto list = ::GetDlgItem(hWndDlg, lists[index]);
			EXPECT_EQ(index < 2, (ListView_GetExtendedListViewStyle(list) & LVS_EX_CHECKBOXES) != 0);
			NMHDR repeated{ tabs, IDC_TAB_FAVORITE, TCN_SELCHANGE };
			cxx::WindowMessage::Send(hWndDlg, WM_NOTIFY, repeated.idFrom, &repeated);
			EXPECT_NE(0, ::GetWindowLongPtrW(list, GWL_STYLE) & WS_VISIBLE);
			NMLISTVIEW click{};
			click.hdr = { list, static_cast<UINT_PTR>(lists[index]), LVN_COLUMNCLICK };
			click.iSubItem = 1;
			LVCOLUMNW header{};
			WCHAR text[200]{};
			header.mask = LVCF_TEXT;
			header.pszText = text;
			header.cchTextMax = static_cast<int>(std::size(text));
			for (const auto marker : { L'▼', L'▲' }) {
				cxx::WindowMessage::Send(hWndDlg, WM_NOTIFY, click.hdr.idFrom, &click);
				EXPECT_TRUE(ListView_GetColumn(list, 1, &header));
				const std::wstring_view title(text);
				EXPECT_TRUE(title.ends_with(marker));
			}
		}
		inspected = true;
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"OptionFavorite()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
	EXPECT_TRUE(inspected);
}

/*!
 * 履歴とお気に入りの管理ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgFavorite101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"OptionFavorite()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * ファイルツリーダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgFileTree001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	CDlgFileTree cDlgFileTree;
	const auto hWnd = pcEditWnd->GetHwnd();
	auto& cDlgFuncList = pcEditWnd->m_cDlgFuncList;
	EXPECT_EQ(TRUE, cDlgFileTree.DoModal(unusedArg1, hWnd, cDlgFuncList));
}

/*!
 * ファイルツリーダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgFileTree101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	CDlgFileTree cDlgFileTree;
	const auto hWnd = pcEditWnd->GetHwnd();
	auto& cDlgFuncList = pcEditWnd->m_cDlgFuncList;
	EXPECT_EQ(FALSE, cDlgFileTree.DoModal(unusedArg1, hWnd, cDlgFuncList));
}

TEST_F(EditWndTest, DialogFileTreeReusesOnlyDeletedNodesAndRejectsInvalidIndices)
{
	bool exercised = false;
	dialog::ModalDialogCloser closer([&](cxx::WindowMessage::Handle host) {
		const auto tree = ::GetDlgItem(host, IDC_TREE_FL);
		if (!tree) {
			dialog::ModalDialogCloser::CloseDialogByCancel(host);
			return;
		}
		const auto click = [&](int id) {
			cxx::WindowMessage::Send(host, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), ::GetDlgItem(host, id));
		};
		const auto append = [&](const wchar_t* label) {
			::CheckDlgButton(host, IDC_RADIO_GREP, BST_UNCHECKED);
			::CheckDlgButton(host, IDC_RADIO_FOLDER, BST_UNCHECKED);
			::CheckDlgButton(host, IDC_RADIO_FILE, BST_CHECKED);
			::SetDlgItemTextW(host, IDC_EDIT_LABEL, label);
			click(IDC_BUTTON_ADD);
			return TreeView_GetSelection(tree);
		};
		TreeView_DeleteAllItems(tree);
		const auto removed = append(L"removed");
		const auto retained = append(L"retained");
		if (removed && retained && removed != retained && TreeView_DeleteItem(tree, removed)) {
			const auto added = append(L"added");
			EXPECT_TRUE(TreeView_SelectItem(tree, retained));
			WCHAR label[32]{};
			::GetDlgItemTextW(host, IDC_EDIT_LABEL, label, static_cast<int>(std::size(label)));
			EXPECT_STREQ(L"retained", label);
			TVITEMW invalid{};
			invalid.hItem = retained;
			invalid.mask = TVIF_PARAM;
			invalid.lParam = -1;
			EXPECT_TRUE(TreeView_SetItem(tree, &invalid));
			::SetDlgItemTextW(host, IDC_EDIT_LABEL, L"invalid");
			click(IDC_BUTTON_UPDATE);
			EXPECT_TRUE(TreeView_SelectItem(tree, added));
			::GetDlgItemTextW(host, IDC_EDIT_LABEL, label, static_cast<int>(std::size(label)));
			EXPECT_STREQ(L"added", label);
			exercised = true;
		}
		dialog::ModalDialogCloser::CloseDialogByCancel(host);
	});
	CDlgFileTree tree;
	EXPECT_EQ(FALSE, tree.DoModal(unusedArg1, pcEditWnd->GetHwnd(), pcEditWnd->m_cDlgFuncList));
	EXPECT_TRUE(exercised);
}

/*!
 * 更新通知及び確認ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgFileUpdateQuery101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	CDlgFileUpdateQuery cDlgFileUpdateQuery(L"", false);
	const auto hWnd = pcEditWnd->GetHwnd();
	cDlgFileUpdateQuery.DoModal(unusedArg1, hWnd, IDD_FILEUPDATEQUERY);
}

TEST_F(EditWndTest, RemoteGrepKeepsTheLocalHistoriesAndUsesOnlyTheVisibleLinuxScope)
{
	const remote::RemoteConnectionOptions owner{ remote::RemoteKind::Wsl, L"Linux", L"/home/user/Repo" };
	const auto& history = pcEditWnd->GetShareData()->SearchHistory();
	const auto searches = history.m_aSearchKeys.size();
	const auto replacements = history.m_aReplaceKeys.size();
	const auto folders = history.m_aGrepFolders.size();
	const auto files = history.m_aGrepFiles.size();
	bool opened = false;
	bool warning = false;
	dialog::ModalDialogCloser closer([&](cxx::WindowMessage::Handle host) {
		if (!::GetDlgItem(host, IDC_COMBO_FOLDER)) {
			warning = true;
			cxx::WindowMessage::Send(host, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED));
			return;
		}
		opened = true;
		for (const int id : { IDC_COMBO_TEXT, IDC_COMBO_TEXT2, IDC_COMBO_FOLDER, IDC_COMBO_FILE }) {
			EXPECT_EQ(0, ApiWrap::Combo_GetCount(::GetDlgItem(host, id)));
		}
		for (const int id : { IDC_CHK_FROMTHISTEXT, IDC_BUTTON_FOLDER, IDC_BUTTON_CURRENTFOLDER,
				IDC_CHK_PASTE, IDC_CHK_BACKUP, IDC_CHECK_CP }) {
			EXPECT_FALSE(apiwrap::IsDlgItemEnabled(host, id));
		}
		const auto folder = apiwrap::GetDlgItemTextW(host, IDC_COMBO_FOLDER);
		const auto text = apiwrap::GetDlgItemTextW(host, IDC_COMBO_TEXT);
		const auto replacement = apiwrap::GetDlgItemTextW(host, IDC_COMBO_TEXT2);
		EXPECT_EQ(owner.workspace, folder.Text());
		EXPECT_EQ(L"selected", text.Text());
		EXPECT_TRUE(replacement.Text().empty());
		const auto combo = ::GetDlgItem(host, IDC_COMBO_CHARSET);
		EXPECT_EQ(5, ApiWrap::Combo_GetCount(combo));
		EXPECT_EQ(CODE_AUTODETECT, CCodePage::SelectedEncoding(combo));
		EXPECT_TRUE(apiwrap::SetDlgItemTextW(host, IDC_COMBO_FOLDER, L"src"));
		EXPECT_TRUE(apiwrap::SetDlgItemTextW(host, IDC_COMBO_FILE, L"*.txt"));
		EXPECT_TRUE(apiwrap::SetDlgItemTextW(host, IDC_COMBO_TEXT2, L"$1"));
		apiwrap::CheckDlgButton(host, IDC_CHK_WORD);
		apiwrap::CheckDlgButton(host, IDC_CHK_REGULAREXP);
		cxx::WindowMessage::Send(host, WM_COMMAND, MAKEWPARAM(IDC_CHK_REGULAREXP, BN_CLICKED),
			::GetDlgItem(host, IDC_CHK_REGULAREXP));
		EXPECT_FALSE(apiwrap::IsDlgButtonChecked(host, IDC_CHK_WORD));
		EXPECT_FALSE(apiwrap::IsDlgItemEnabled(host, IDC_CHK_WORD));
		cxx::WindowMessage::Send(host, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED));
		if (warning) dialog::ModalDialogCloser::CloseDialogByCancel(host);
	});
	const auto query = remote::window::PromptRemoteGrep(pcEditWnd->GetHwnd(), owner, L"WSL: Linux", L"selected", true);
	EXPECT_TRUE(opened);
	EXPECT_FALSE(warning);
	ASSERT_TRUE(query);
	workbench::search::SearchQuery expected;
	expected.SetText(L"selected");
	expected.SetReplaceText(L"$1");
	expected.SetUseRegex(true);
	expected.SetFileScope(L"src", { L"*.txt" }, {}, {}, true);
	EXPECT_EQ(expected, *query);
	EXPECT_EQ(searches, history.m_aSearchKeys.size());
	EXPECT_EQ(replacements, history.m_aReplaceKeys.size());
	EXPECT_EQ(folders, history.m_aGrepFolders.size());
	EXPECT_EQ(files, history.m_aGrepFiles.size());
	EXPECT_EQ(CEditWnd::GrepTarget::Local, pcEditWnd->CurrentGrepTarget());
}

TEST_F(EditWndTest, RemoteGrepCancelNeverCommitsTheDraft)
{
	const remote::RemoteConnectionOptions owner{ remote::RemoteKind::Ssh, L"remote", L"/repo" };
	bool opened = false;
	dialog::ModalDialogCloser closer([&](cxx::WindowMessage::Handle host) {
		opened = ::GetDlgItem(host, IDC_COMBO_TEXT) && !::GetDlgItem(host, IDC_COMBO_TEXT2);
		dialog::ModalDialogCloser::CloseDialogByCancel(host);
	});
	EXPECT_FALSE(remote::window::PromptRemoteGrep(pcEditWnd->GetHwnd(), owner, L"SSH: remote", L"query", false));
	EXPECT_TRUE(opened);
}

/*!
 * Grepダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgGrep001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDCANCEL, BN_CLICKED), 0);
	});

	using target = CDlgGrep;
	pcEditWnd->GetActiveView().GetCommander().HandleCommand(F_GREP_DIALOG, true, 0, 0, 0, 0);
}

/*!
 * Grepダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgGrep101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	pcEditWnd->GetActiveView().GetCommander().HandleCommand(F_GREP_DIALOG, true, 0, 0, 0, 0);
}

/*!
 * Grep置換ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgGrepReplace001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDCANCEL, BN_CLICKED), 0);
	});

	using target = CDlgGrepReplace;
	pcEditWnd->GetActiveView().GetCommander().HandleCommand(F_GREP_REPLACE_DLG, true, 0, 0, 0, 0);
}

/*!
 * Grep置換ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgGrepReplace101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	pcEditWnd->GetActiveView().GetCommander().HandleCommand(F_GREP_REPLACE_DLG, true, 0, 0, 0, 0);
}

/*!
 * 1行入力ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgInputBox001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		// 不明なボタンIDで処理中断
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDC_EDIT_INPUT1, BN_CLICKED), cxx::WindowMessage::ToLong(::GetDlgItem(hWndDlg, IDC_EDIT_INPUT1)));

		// 文字数超過で処理中断
		::SetDlgItemTextW(hWndDlg, IDC_EDIT_INPUT1, L"test");
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);

		// 適切な入力なら取り込む
		::SetDlgItemTextW(hWndDlg, IDC_EDIT_INPUT1, L"tes");
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	std::wstring buffer{ L"TES" };

	CDlgInput1 dlg{};
	EXPECT_THAT(dlg.DoModal(unusedArg1, pcEditWnd->GetHwnd(), L"title", L"message", std::size(buffer), std::data(buffer)), IsTrue());

	EXPECT_THAT(buffer, StrEq(L"tes"));
}

TEST_F(EditWndTest, DialogCloserCanRetireDuringActivationAndBeReplaced)
{
	using Closer = dialog::ModalDialogCloser;
	EXPECT_THROW(Closer{Closer::Action{}}, std::invalid_argument);
	CDlgInput1 prompt;
	WCHAR text[] = L"old";
	int calls = 0;
	std::unique_ptr<Closer> closer;
	closer = std::make_unique<Closer>([&](auto host) {
		closer.reset();
		++calls;
		Closer::CloseDialogByCancel(host);
	});
	EXPECT_FALSE(prompt.DoModal(unusedArg1, pcEditWnd->GetHwnd(), L"first", L"prompt", 3, text));
	ASSERT_EQ(1, calls);
	ASSERT_FALSE(closer);
	Closer next([&](auto host) {
		++calls;
		Closer::CloseDialogByCancel(host);
	});
	EXPECT_FALSE(prompt.DoModal(unusedArg1, pcEditWnd->GetHwnd(), L"second", L"prompt", 3, text));
	EXPECT_EQ(2, calls);
}

TEST_F(EditWndTest, DialogInputRejectsInvalidCapacityAndPreservesCanceledText)
{
	CDlgInput1 prompt;
	WCHAR text[] = L"old";
	const auto parent = pcEditWnd->GetHwnd();
	int activations = 0;
	dialog::ModalDialogCloser closer([&](cxx::WindowMessage::Handle host) {
		++activations;
		if (activations == 1) {
			EXPECT_FALSE(prompt.DoModal(unusedArg1, parent, L"inner", L"prompt", 3, text));
			::SetDlgItemTextW(host, IDC_EDIT_INPUT1, L"new");
		}
		dialog::ModalDialogCloser::CloseDialogByCancel(host);
	});
	EXPECT_FALSE(prompt.DoModal(unusedArg1, parent, L"title", L"prompt", 3, nullptr));
	EXPECT_FALSE(prompt.DoModal(unusedArg1, parent, L"title", L"prompt", static_cast<std::size_t>(-1), text));
	EXPECT_FALSE(prompt.DoModal(unusedArg1, parent, L"title", L"prompt", 2, text));
	EXPECT_EQ(0, activations);
	EXPECT_FALSE(prompt.DoModal(unusedArg1, parent, L"title", L"prompt", 3, text));
	EXPECT_EQ(1, activations);
	EXPECT_STREQ(L"old", text);
}

/*!
 * 1行入力ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgInputBox101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	// マクロ関数を呼ぶためにWSHマクロマネージャーを使う
	mgr = std::make_unique<CWSHMacroManager>(L"JScript");

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"InputBox('test1', 'test2', 0)"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

TEST_F(EditWndTest, CodeCheckerListensToItsDocument)
{
	static_assert(!std::is_default_constructible_v<CCodeChecker>);
	CCodeChecker* checker = nullptr;
	for (int index = 0; index < pcEditDoc->GetListenerCount(); ++index) {
		if (auto* const candidate = dynamic_cast<CCodeChecker*>(pcEditDoc->GetListener(index))) {
			ASSERT_EQ(nullptr, checker);
			checker = candidate;
		}
	}
	ASSERT_NE(nullptr, checker);
	EXPECT_EQ(pcEditDoc, checker->GetListeningDoc());

	auto& lines = pcEditDoc->m_cDocLineMgr;
	auto* const line = lines.AddNewLine();
	ASSERT_NE(nullptr, line);
	line->SetDocLineString(L"a\u2603\r\n", 4, false);
	SSaveInfo save;
	save.SelectFormat(CODE_UTF8, false, CEol(EEolType::cr_and_lf));
	EXPECT_EQ(CALLBACK_CONTINUE, checker->OnCheckSave(&save));
	EXPECT_EQ(EEolType::cr_and_lf, save.LineEnding().GetType());
	lines.DeleteLine(line);
}

TEST_F(EditWndTest, JumpOnlyAcceptsItsFramePane)
{
	auto& view = pcEditWnd->GetActiveView();
	auto& jump = pcEditWnd->m_cDlgJump;
	const auto previousLine = jump.m_nLineNum;
	const auto commands = pcEditDoc->m_nCommandExecNum;
	int opened = 0;
	dialog::ModalDialogCloser closer([&](cxx::WindowMessage::Handle hWndDlg) {
		if (++opened != 1) {
			dialog::ModalDialogCloser::CloseDialogByCancel(hWndDlg);
			return;
		}
		EXPECT_FALSE(jump.DoModal(G_AppInstance(), view)); // Re-entry must not replace the active target.
		const auto button = ::GetDlgItem(hWndDlg, IDC_BUTTON_JUMP);
		if (!button || !::SetDlgItemInt(hWndDlg, IDC_EDIT_LINENUM, 1, FALSE)) {
			dialog::ModalDialogCloser::CloseDialogByCancel(hWndDlg);
			FAIL() << "Missing jump controls";
		}
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDC_BUTTON_JUMP, BN_CLICKED),
			cxx::WindowMessage::ToLong(button));
	});

	CEditView detached(*pcEditWnd);
	EXPECT_EQ(nullptr, pcEditDoc->FindAttachedView(&detached));
	EXPECT_EQ(&view, pcEditDoc->FindAttachedView(&view));
	EXPECT_FALSE(jump.DoModal(G_AppInstance(), detached));
	CDlgJump other;
	EXPECT_FALSE(other.DoModal(G_AppInstance(), view));
	EXPECT_EQ(0, opened);
	EXPECT_EQ(1, jump.DoModal(G_AppInstance(), view));
	EXPECT_EQ(1, opened);
	EXPECT_EQ(1, jump.m_nLineNum);
	EXPECT_EQ(commands + 1, pcEditDoc->m_nCommandExecNum);

	// Closing releases the borrowed target. A new dialog can be cancelled without a second jump.
	EXPECT_FALSE(jump.DoModal(G_AppInstance(), view));
	EXPECT_EQ(2, opened);
	EXPECT_EQ(commands + 1, pcEditDoc->m_nCommandExecNum);
	jump.m_nLineNum = previousLine;
}

/*!
 * 指定行へジャンプダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgJump001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDC_BUTTON_JUMP, BN_CLICKED), cxx::WindowMessage::ToLong(::GetDlgItem(hWndDlg, IDC_BUTTON_JUMP )));
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDCANCEL, BN_CLICKED), 0);
	});

	pcEditWnd->GetActiveView().GetCommander().HandleCommand(F_JUMP_DIALOG, true, 0, 0, 0, 0);
}

/*!
 * 指定行へジャンプダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgJump101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	pcEditWnd->GetActiveView().GetCommander().HandleCommand(F_JUMP_DIALOG, true, 0, 0, 0, 0);
}

/*!
 * 強調キーワード選択ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgKeywordSelect001)
{
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle owner) {
		cxx::WindowMessage::Send(::GetDlgItem(owner, IDC_COMBO1), CB_SETCURSEL, 0);
		cxx::WindowMessage::Send(owner, WM_COMMAND, IDOK);
	});
	CDlgKeywordSelect dialog;
	std::array<int, KEYWORD_SELECT_NUM> sets{};
	EXPECT_TRUE(dialog.DoModal(unusedArg1, pcEditWnd->GetHwnd(), sets));
	EXPECT_EQ(-1, sets.front());
}

TEST_F(EditWndTest, ShowDlgKeywordSelect101)
{
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle owner) {
		cxx::WindowMessage::Send(::GetDlgItem(owner, IDC_COMBO1), CB_SETCURSEL, 0);
		cxx::WindowMessage::Send(owner, WM_COMMAND, IDCANCEL);
	});
	CDlgKeywordSelect dialog;
	std::array<int, KEYWORD_SELECT_NUM> sets{};
	sets.fill(1);
	const auto before = sets;
	EXPECT_FALSE(dialog.DoModal(unusedArg1, pcEditWnd->GetHwnd(), sets));
	EXPECT_EQ(before, sets);
}

TEST_F(EditWndTest, FileOpenCancellationIsDistinctFromLegacyDispatchSuccess)
{
	dialog::ModalDialogCloser closer;
	auto& commander = pcEditWnd->GetActiveView().GetCommander();
	auto outcome = CViewCommander::FileOpenResult::Succeeded;
	EXPECT_EQ(TRUE, commander.HandleCommand(F_FILEOPEN, true, 0, 0, 0, 0, &outcome));
	EXPECT_EQ(CViewCommander::FileOpenResult::Cancelled, outcome);
}

TEST_F(EditWndTest, FileOpenRejectsAnOverlongExplicitPathBeforeLoading)
{
	auto& commander = pcEditWnd->GetActiveView().GetCommander();
	const std::wstring path(_MAX_PATH, L'x');
	auto outcome = CViewCommander::FileOpenResult::Succeeded;
	EXPECT_EQ(TRUE, commander.HandleCommand(F_FILEOPEN, true, cxx::WindowMessage::ToLong(path.c_str()), 0, 0, 0, &outcome));
	EXPECT_EQ(CViewCommander::FileOpenResult::Failed, outcome);
}

TEST_F(EditWndTest, FileOpenInterruptedLoadRequiresActivationOrAcceptedHandoff)
{
	// Simulate the three interruptions at the document boundary without
	// creating another editor process or committing a document to this one.
	struct InterruptLoad final : CDocListener {
		enum class Result { Failed, Activated, Delegated };
		void Next(Result value) noexcept { m_next = value; }
		int finalized{};
		ECallbackResult OnCheckLoad(SLoadInfo* load) override
		{
			const auto result = std::exchange(m_next, Result::Failed);
			load->bOpened = result == Result::Activated;
			load->bDelegated = result == Result::Delegated;
			return CALLBACK_INTERRUPT;
		}
		ELoadFinalizationStatus OnFinalLoad(ELoadResult result) override
		{
			EXPECT_EQ(LOADED_INTERRUPT, result);
			++finalized;
			return ELoadFinalizationStatus::Succeeded;
		}
	private:
		Result m_next = Result::Failed;
	};
	pcEditDoc->InitDoc();
	ASSERT_TRUE(pcEditDoc->IsAcceptLoad());
	InterruptLoad interrupt;
	// This fixture has no native window to invalidate during finalization.
	auto& view = pcEditWnd->GetActiveView();
	const bool drawing = view.SetDrawSwitch(false);
	auto& commander = view.GetCommander();
	const auto path = GetIniFileName().replace_filename(L"interrupted-file-open.txt");
	dialog::ModalDialogCloser closer;
	using Result = CViewCommander::FileOpenResult;
	EXPECT_EQ(Result::Failed, commander.Command_FILEOPEN(path.c_str()));
	interrupt.Next(InterruptLoad::Result::Activated);
	EXPECT_EQ(Result::Succeeded, commander.Command_FILEOPEN(path.c_str()));
	interrupt.Next(InterruptLoad::Result::Delegated);
	EXPECT_EQ(Result::Succeeded, commander.Command_FILEOPEN(path.c_str()));
	view.SetDrawSwitch(drawing);
	EXPECT_EQ(3, interrupt.finalized);
}

/*!
 * ファイルを開くダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgOpenFileLegacy101)
{
	// Vistaスタイルのファイルダイアログを無効にする
	pcEditWnd->GetShareData()->EditCommonSettings().m_sEdit.m_bVistaStyleFileDialog = false;

	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"FileOpen('', 99, 0, '無題1')"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	// 設定を元に戻す
	pcEditWnd->GetShareData()->EditCommonSettings().m_sEdit.m_bVistaStyleFileDialog = true;
}

/*!
 * ファイルを開くダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgOpenFile101)
{
	// Vistaスタイルのファイルダイアログを有効にする
	pcEditWnd->GetShareData()->EditCommonSettings().m_sEdit.m_bVistaStyleFileDialog = true;

	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"FileOpen('', 99, 0, '無題1')"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

TEST_F(EditWndTest, DialogPluginInstallRequiresALiveOwnerPage)
{
	CDialog page;
	const auto owner = page.DoModeless(nullptr, pcEditWnd->GetHwnd(), IDD_GREP, SW_HIDE);
	ASSERT_NE(nullptr, owner);
	page.CloseDialog(0);
	ASSERT_FALSE(::IsWindow(owner));

	auto& common = pcEditWnd->GetShareData()->EditCommonSettings();
	auto* const plugins = CPluginManager::getInstance();
	bool prompted = false;
	dialog::ModalDialogCloser closer([&](auto host) {
		prompted = true;
		dialog::ModalDialogCloser::CloseDialogByCancel(host);
	});
	EXPECT_FALSE(plugins->InstZipPlugin(common, owner, L"missing.zip"));
	EXPECT_FALSE(plugins->SearchNewPlugin(common, owner));
	EXPECT_FALSE(prompted);
}

/*!
 * プラグイン設定ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgPluginOption001)
{
	// プラグイン設定フォルダー
	const auto pluginPath = GetIniFileName().remove_filename().append(L"plugins");

	// プラグイン定義を展開する
	extract_zip_resource(IDR_ZIPRES1, pluginPath);

	constexpr int pluginId = 1;

	auto& settings = pcEditWnd->GetShareData()->EditCommonSettings();
	auto& sPlugin = settings.m_sPlugin;
	sPlugin.m_bEnablePlugin = true;

	auto& pluginRec = sPlugin.m_PluginTable[pluginId];
	pluginRec.m_nCmdNum = pluginId;
	::wcscpy_s(pluginRec.m_szId, L"TestWshPlugin");
	::wcscpy_s(pluginRec.m_szName, L"test-plugin");

	// ジャック初期化
	CJackManager::getInstance();

	// プラグイン読み込み
	const auto localDir = pluginPath / L"test-plugin" / L"local";
	std::filesystem::create_directories(localDir);
	{
		std::ofstream localized(localDir / L"plugin_zz_ZZ.def");
		localized << "[Plugin]\nName=Localized test plugin\n";
		EXPECT_TRUE(localized.good());
	}
	auto& language = settings.m_sWindow.m_szLanguageDll;
	const std::wstring originalLanguage(language);
	::wcscpy_s(language, L"sakura_lang_zz_ZZ.dll");
	auto* manager = CPluginManager::getInstance();
	const bool loaded = manager->LoadAllPlugin();
	::wcscpy_s(language, originalLanguage.c_str());
	EXPECT_TRUE(loaded);
	EXPECT_EQ(PLS_LOADED, pluginRec.m_state);
	if (const auto* plugin = manager->GetPlugin(pluginId)) {
		EXPECT_EQ(L"zz_ZZ", plugin->m_sLangName);
		EXPECT_EQ(L"Localized test plugin", plugin->m_sName);
	} else {
		ADD_FAILURE() << "the localized plugin was not loaded";
	}

	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	const auto hWnd = pcEditWnd->GetHwnd();
	const auto sheet = std::make_unique<CPropCommon>();
	CPropPlugin propPlugin(*sheet);
	CDlgPluginOption cDlgPluginOption(propPlugin);
	{
		dialog::ModalDialogCloser closer;
		EXPECT_FALSE(cDlgPluginOption.EditPluginOptions(unusedArg1, hWnd, pluginId));
		EXPECT_FALSE(cDlgPluginOption.EditPluginOptions(unusedArg1, hWnd, 0));
	}
	{
		bool unloaded = false;
		dialog::ModalDialogCloser closer([&](cxx::WindowMessage::Handle owner) {
			const auto list = ::GetDlgItem(owner, IDC_LIST_PLUGIN_OPTIONS);
			if (!list) {
				cxx::WindowMessage::Send(owner, WM_COMMAND, IDCANCEL);
				return;
			}
			manager->UnloadAllPlugin();
			unloaded = true;
			if (ListView_GetItemCount(list) > 0) {
				ListView_SetItemState(list, 0, LVIS_SELECTED, LVIS_SELECTED);
			}
			cxx::WindowMessage::Send(owner, WM_COMMAND, IDOK);
		});
		EXPECT_FALSE(cDlgPluginOption.EditPluginOptions(unusedArg1, hWnd, pluginId));
		EXPECT_TRUE(unloaded);
	}

	// プラグイン読み込み解除
	CPluginManager::getInstance()->UnloadAllPlugin();

	if (fexist(pluginPath)) {
		std::error_code ec;
		std::filesystem::remove_all(pluginPath, ec);
	}
}

/*!
 * 印刷設定ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgPrintSetting001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	CDlgPrintSetting cDlgPrintSetting;
	const auto hWnd = pcEditWnd->GetHwnd();
	int nCurrentPrintSetting = -1;
	int nLineNumberColumns = 10;
	EXPECT_TRUE(cDlgPrintSetting.DoModal(unusedArg1, hWnd, nCurrentPrintSetting, pcEditWnd->GetShareData()->PrintSettings(), nLineNumberColumns));
	EXPECT_EQ(0, nCurrentPrintSetting);
}

/*!
 * 印刷設定ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgPrintSetting101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	CDlgPrintSetting cDlgPrintSetting;
	const auto hWnd = pcEditWnd->GetHwnd();
	int nCurrentPrintSetting = -1;
	int nLineNumberColumns = 10;
	EXPECT_FALSE(cDlgPrintSetting.DoModal(unusedArg1, hWnd, nCurrentPrintSetting, pcEditWnd->GetShareData()->PrintSettings(), nLineNumberColumns));
	EXPECT_EQ(-1, nCurrentPrintSetting);
}

/*!
 * プロファイルマネージャーダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgProfileMgrRejectsRowsOutsideTheLoadedSettings)
{
	CCommandLine command;
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle owner) {
		const auto list = ::GetDlgItem(owner, IDC_LIST_PROFILE);
		const auto row = cxx::WindowMessage::Send<int>(list, LB_ADDSTRING, 0, L"foreign*");
		EXPECT_GE(row, 1);
		cxx::WindowMessage::Send(list, LB_SETCURSEL, row);
		cxx::WindowMessage::Send(owner, WM_COMMAND, IDOK);
	});
	CDlgProfileMgr profiles;
	EXPECT_FALSE(profiles.DoModal(unusedArg1, pcEditWnd->GetHwnd()));
	EXPECT_STREQ(L"", profiles.SelectedName());
}

TEST_F(EditWndTest, ShowDlgProfileMgr101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	// プロファイルマネージャーを表示するには、CCommandLineのインスタンスが必要。	👈バグです。
	CCommandLine cmd;

	pcEditWnd->GetActiveView().GetCommander().HandleCommand(F_PROFILEMGR, true, 0, 0, 0, 0);
}

/*!
 * プロパティ情報ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgProperty001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"PropertyFile()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * プロパティ情報ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgProperty101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"PropertyFile()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * 文字色／背景色統一ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgSameColor001)
{
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle owner) {
		const auto list = ::GetDlgItem(owner, IDC_LIST_COLORS);
		EXPECT_GT(cxx::WindowMessage::Send<int>(list, LB_GETCOUNT), 0);
		const auto all = ::GetDlgItem(owner, IDC_BUTTON_SELALL);
		cxx::WindowMessage::Send(owner, WM_COMMAND, MAKEWPARAM(IDC_BUTTON_SELALL, BN_CLICKED), all);
		cxx::WindowMessage::Send(owner, WM_COMMAND, IDOK);
	});
	auto draft = std::make_unique<STypeConfig>(pcEditDoc->m_cDocType.GetDocumentAttribute());
	const auto before = draft->Syntax().Colors()[COLORIDX_TEXT].Colors();
	const auto replacement = before.Text() ^ RGB(1, 2, 3);
	CDlgSameColor dialog;
	ASSERT_TRUE(dialog.DoModal(unusedArg1, pcEditWnd->GetHwnd(), SColorAttr::Channel::Text, *draft, replacement));
	const auto after = draft->Syntax().Colors()[COLORIDX_TEXT].Colors();
	EXPECT_EQ(replacement, after.Text());
	EXPECT_EQ(before.Background(), after.Background());
}

/*!
 * 文字色／背景色統一ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgSameColor101)
{
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle owner) {
		const auto list = ::GetDlgItem(owner, IDC_LIST_COLORS);
		EXPECT_GT(cxx::WindowMessage::Send<int>(list, LB_GETCOUNT), 0);
		cxx::WindowMessage::Send(list, WM_KEYUP, VK_SPACE);
		EXPECT_EQ(TRUE, cxx::WindowMessage::Send<int>(list, LB_GETITEMDATA, 0));
		cxx::WindowMessage::Send(owner, WM_COMMAND, IDCANCEL);
	});
	auto draft = std::make_unique<STypeConfig>(pcEditDoc->m_cDocType.GetDocumentAttribute());
	const auto before = draft->Syntax().Colors()[COLORIDX_TEXT].Colors();
	const auto replacement = before.Background() ^ RGB(4, 5, 6);
	CDlgSameColor dialog;
	EXPECT_FALSE(dialog.DoModal(unusedArg1, pcEditWnd->GetHwnd(), SColorAttr::Channel::Background, *draft, replacement));
	EXPECT_EQ(before.Background(), draft->Syntax().Colors()[COLORIDX_TEXT].Colors().Background());
}

/*!
 * 文字コードセット設定ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgSetCharSet001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ChgCharSet(99, 0)"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

/*!
 * 文字コードセット設定ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgSetCharSet101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ChgCharSet(99, 0)"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());
}

TEST_F(EditWndTest, DialogEncodingRequiresAValidChoiceAndKeepsCanceledValues)
{
	ECodeType code = CODE_UTF8;
	bool bom = true;
	bool exercised = false;
	dialog::ModalDialogCloser closer([&](cxx::WindowMessage::Handle host) {
		const auto combo = ::GetDlgItem(host, IDC_COMBO_CHARSET);
		const auto check = ::GetDlgItem(host, IDC_CHECK_BOM);
		if (combo && check) {
			EXPECT_EQ(CODE_UTF8, CCodePage::SelectedEncoding(combo));
			EXPECT_EQ(UINT{BST_CHECKED}, ::IsDlgButtonChecked(host, IDC_CHECK_BOM));
			EXPECT_TRUE(CCodePage::InitializeEncodingCombo(combo, CODE_SJIS, false));
			const auto select = [&] {
				cxx::WindowMessage::Send(host, WM_COMMAND, MAKEWPARAM(IDC_COMBO_CHARSET, CBN_SELCHANGE), combo);
			};
			select();
			EXPECT_FALSE(::IsWindowEnabled(check));
			EXPECT_EQ(UINT{BST_UNCHECKED}, ::IsDlgButtonChecked(host, IDC_CHECK_BOM));
			EXPECT_TRUE(CCodePage::InitializeEncodingCombo(combo, CODE_UTF8, false));
			select();
			EXPECT_TRUE(::IsWindowEnabled(check));
			EXPECT_EQ(UINT{BST_CHECKED}, ::IsDlgButtonChecked(host, IDC_CHECK_BOM));
			EXPECT_FALSE(CCodePage::InitializeEncodingCombo(combo, CODE_AUTODETECT, false));
			EXPECT_EQ(CODE_NONE, CCodePage::SelectedEncoding(combo));
			cxx::WindowMessage::Send(host, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED));
			EXPECT_EQ(host, pcEditWnd->m_cDlgSetCharSet.GetHwnd());
			EXPECT_TRUE(CCodePage::InitializeEncodingCombo(combo, CODE_AUTODETECT, true));
			EXPECT_EQ(CODE_AUTODETECT, CCodePage::SelectedEncoding(combo));
			exercised = true;
		}
		dialog::ModalDialogCloser::CloseDialogByCancel(host);
	});
	EXPECT_FALSE(pcEditWnd->m_cDlgSetCharSet.DoModal(unusedArg1, pcEditWnd->GetHwnd(), code, bom));
	EXPECT_TRUE(exercised);
	EXPECT_EQ(CODE_UTF8, code);
	EXPECT_TRUE(bom);
}

/*!
 * タグジャンプダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgTagJumpList001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	bool bDirectTagJump = false;
	CDlgTagJumpList cDlgTagJumpList(bDirectTagJump);
	const auto hWnd = pcEditWnd->GetHwnd();
	cDlgTagJumpList.DoModal(unusedArg1, hWnd);
}

TEST(SortedTagJumpList, EqualNamesKeepInputOrderAndOnlyTheLastEntryOverflows)
{
	CSortedTagJumpList list(2);
	const int base = list.AddBaseDir(L"base");
	ASSERT_TRUE(list.AddParamA("key", "first.cpp", 4, 'f', "", 2, base));
	ASSERT_TRUE(list.AddParamA("key", "second.cpp", 8, 'f', "second", 0, 0));
	ASSERT_FALSE(list.IsOverflow());
	ASSERT_TRUE(list.AddParamA("key", "third.cpp", 9, 'f', nullptr, 0, 0));
	EXPECT_TRUE(list.IsOverflow());
	EXPECT_EQ(2, list.GetCount());
	ASSERT_NE(nullptr, list.GetPtr(1));
	EXPECT_EQ(L"second.cpp", list.GetPtr(1)->filename);
	ASSERT_TRUE(list.AddParamA("aaa", "first.h", 1, 'd', "", 0, 0));
	EXPECT_EQ(L"first.cpp", list.GetPtr(1)->filename);
	EXPECT_TRUE(list.GetPtr(1)->note.empty());
	EXPECT_EQ(nullptr, list.GetPtr(-1));
	EXPECT_EQ(nullptr, list.GetPtr(2));

	WCHAR file[32] = L"previous";
	WCHAR directory[8] = L"old";
	int line = -1, depth = -1;
	EXPECT_FALSE(list.GetJumpTarget(1, file, &line, depth, std::span{directory}.first(4)));
	EXPECT_STREQ(L"previous", file);
	EXPECT_STREQ(L"old", directory);
	EXPECT_EQ(-1, line);
	EXPECT_EQ(-1, depth);
	ASSERT_TRUE(list.GetJumpTarget(1, file, &line, depth, directory));
	EXPECT_STREQ(L"first.cpp", file);
	EXPECT_STREQ(L"base", directory);
	EXPECT_EQ(4, line);
	EXPECT_EQ(2, depth);
	list.Empty();
	EXPECT_FALSE(list.IsOverflow());
	EXPECT_EQ(nullptr, list.GetPtr(0));
	EXPECT_EQ(1, list.AddBaseDir(L"new"));
}

TEST_F(EditWndTest, DialogTagJumpRejectsAPresentationRowWithoutATarget)
{
	auto& history = pcEditWnd->GetShareData()->TagJumps();
	const auto saved = std::make_unique<SShare_TagJump>(history);
	history.Reset();
	bool activated = false;
	dialog::ModalDialogCloser closer([&](auto host) {
		const auto list = ::GetDlgItem(host, IDC_LIST_TAGJUMP);
		if (list) {
			LVITEMW row{};
			row.mask = LVIF_PARAM;
			row.lParam = -1;
			EXPECT_EQ(0, ListView_InsertItem(list, &row));
			ListView_SetItemState(list, 0, LVIS_SELECTED, LVIS_SELECTED);
			::CheckDlgButton(host, IDC_CHECK_ICASE, BST_CHECKED);
			cxx::WindowMessage::Send(host, WM_COMMAND, MAKEWPARAM(IDC_CHECK_ICASE, BN_CLICKED),
				::GetDlgItem(host, IDC_CHECK_ICASE));
			activated = true;
		}
		cxx::WindowMessage::Send(host, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED));
	});
	CDlgTagJumpList list(false);
	EXPECT_FALSE(list.DoModal(unusedArg1, pcEditWnd->GetHwnd()));
	EXPECT_TRUE(activated);
	EXPECT_TRUE(history.IgnoreCase());
	EXPECT_EQ(0, history.KeywordCount());
	history = *saved;
}

/*!
 * タグジャンプダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgTagJumpList101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	bool bDirectTagJump = false;
	CDlgTagJumpList cDlgTagJumpList(bDirectTagJump);
	const auto hWnd = pcEditWnd->GetHwnd();
	cDlgTagJumpList.DoModal(unusedArg1, hWnd);
}

/*!
 * タグファイル作成ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgTagsMake001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	CDlgTagsMake cDlgTagsMake;
	const auto hWnd = pcEditWnd->GetHwnd();
	std::filesystem::path path = L"";

	cDlgTagsMake.DoModal(unusedArg1, hWnd, path.c_str());
}

/*!
 * タグファイル作成ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgTagsMake101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	CDlgTagsMake cDlgTagsMake;
	const auto hWnd = pcEditWnd->GetHwnd();
	std::filesystem::path path = L"";

	cDlgTagsMake.DoModal(unusedArg1, hWnd, path.c_str());
}

/*!
 * タイプ別設定インポート確認ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgTypeAscertain001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	CDlgTypeAscertain dialog(L"", L"Current", L"Import");
	const auto selected = dialog.DoModal(unusedArg1, pcEditWnd->GetHwnd());
	ASSERT_TRUE(selected);
	EXPECT_EQ(-1, selected->ColorType());
	EXPECT_TRUE(selected->ColorFile().empty());
	EXPECT_TRUE(selected->AddType());
}

/*!
 * タイプ別設定インポート確認ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgTypeAscertain101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	CDlgTypeAscertain dialog(L"", L"Current", L"Import");
	EXPECT_FALSE(dialog.DoModal(unusedArg1, pcEditWnd->GetHwnd()));
}

/*!
 * ファイルタイプ一覧ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgTypeList001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	int selected = -1;
	dialog::ModalDialogCloser closer([&selected](cxx::WindowMessage::Handle hWndDlg) {
		const auto list = ::GetDlgItem(hWndDlg, IDC_LIST_TYPES);
		const auto count = ::SendMessageW(list, LB_GETCOUNT, 0, 0);
		EXPECT_GT(count, 0);
		EXPECT_FALSE(::IsWindowEnabled(::GetDlgItem(hWndDlg, IDC_BUTTON_TEMPCHANGE)));
		EXPECT_FALSE(::IsWindowEnabled(::GetDlgItem(hWndDlg, IDC_BUTTON_DEL_TYPE)));
		selected = count > 1 ? 1 : 0;
		::SendMessageW(list, LB_SETCURSEL, selected, 0);
		::SendMessageW(hWndDlg, WM_COMMAND, MAKEWPARAM(IDC_LIST_TYPES, LBN_SELCHANGE),
			cxx::WindowMessage::ToLong(list));
		EXPECT_FALSE(::IsWindowEnabled(::GetDlgItem(hWndDlg, IDC_BUTTON_UP_TYPE)));
		EXPECT_EQ(selected > 0, ::IsWindowEnabled(::GetDlgItem(hWndDlg, IDC_BUTTON_DEL_TYPE)) != FALSE);
		::SendMessageW(hWndDlg, WM_ACTIVATE, WA_ACTIVE, 0);
		EXPECT_EQ(selected, ::SendMessageW(list, LB_GETCURSEL, 0, 0));
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	CDlgTypeList cDlgTypeList;
	const auto hWnd = pcEditWnd->GetHwnd();
	const auto result = cDlgTypeList.DoModal(unusedArg1, hWnd, CTypeConfig(0), false);
	ASSERT_TRUE(result);
	EXPECT_EQ(selected, result->Type().GetIndex());
	EXPECT_FALSE(result->Temporary());
}

/*!
 * ファイルタイプ一覧ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgTypeList101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	CDlgTypeList cDlgTypeList;
	const auto hWnd = pcEditWnd->GetHwnd();
	const CTypeConfig initial(0);
	EXPECT_FALSE(cDlgTypeList.DoModal(unusedArg1, hWnd, initial, true));
	EXPECT_EQ(0, initial.GetIndex());
}

/*!
 * ウインドウサイズダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgWinSize001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([] (cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
	});

	CDlgWinSize cDlgWinSize;
	const auto hWnd = pcEditWnd->GetHwnd();
	EWinSizeMode eSaveWinSize = WINSIZEMODE_DEF;
	EWinSizeMode eSaveWinPos = WINSIZEMODE_DEF;
	int nWinSizeType = 0;
	RECT rc = {};
	cDlgWinSize.DoModal(unusedArg1, hWnd, eSaveWinSize, eSaveWinPos, nWinSizeType, rc);
}

/*!
 * ウインドウサイズダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgWinSize101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	CDlgWinSize cDlgWinSize;
	const auto hWnd = pcEditWnd->GetHwnd();
	EWinSizeMode eSaveWinSize = WINSIZEMODE_DEF;
	EWinSizeMode eSaveWinPos = WINSIZEMODE_DEF;
	int nWinSizeType = 0;
	RECT rc = {};
	cDlgWinSize.DoModal(unusedArg1, hWnd, eSaveWinSize, eSaveWinPos, nWinSizeType, rc);
}

/*!
 * ウインドウ一覧ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgWindowList001)
{
	// 表示されたモーダルダイアログをOKボタンで閉じるようにする
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle hWndDlg) {
		::SendMessageW(hWndDlg, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
		::EndDialog(hWndDlg, IDOK);
	});

	CDlgWindowList cDlgWindowList;
	const auto hWnd = pcEditWnd->GetHwnd();
	cDlgWindowList.DoModal(unusedArg1, hWnd);
}

/*!
 * ウインドウ一覧ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowDlgWindowList101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer([](cxx::WindowMessage::Handle hWndDlg){
		// キャンセルボタンが存在しないので強制的に閉じる
		::EndDialog(hWndDlg, 0);
	});

	CDlgWindowList cDlgWindowList;
	const auto hWnd = pcEditWnd->GetHwnd();
	cDlgWindowList.DoModal(unusedArg1, hWnd);
}

/*!
 * 補完ダイアログの表示テスト
 */
TEST_F(EditWndTest, ShowHokanMgr001)
{
	// データなしだとスカる
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"Complete()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	// とりあえずデータを入れる
	const auto& text = L"test\n\ntes";
	pcEditWnd->GetActiveView().GetCommander().HandleCommand(F_ADDTAIL_W, false, cxx::WindowMessage::ToLong(std::data(text)), cxx::WindowMessage::ToLong(std::size(text)), 0L, 0L);

	// キャレットを強引に移動させる
	auto& cCaret = pcEditWnd->GetActiveView().GetCaret();
	cCaret.SetCaretLayoutPos(CLayoutPoint(15, 2));
	cCaret.SetCaretLogicPos(CLogicPoint(3, 2));

	// データありで補完実行
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"Complete()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	pcEditWnd->m_cHokanMgr.CloseDialog(0);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon001)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon();
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon002)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_GENERAL);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon003)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_WIN);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon004)
{
	const auto exportPath = GetIniFileName().replace_filename(L"メインメニュー.ini");

	std::error_code ec;
	std::filesystem::remove(exportPath, ec);

	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartSettingsTransfer(LS(STR_PROPCOMMON), exportPath);

	ShowPropCommon(ID_PROPCOM_PAGENUM_MAINMENU);

	t.join();

	std::filesystem::remove(exportPath, ec);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon005)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_TOOLBAR);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon006)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_TAB);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon007)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_STATUSBAR);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon008)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_EDIT);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon009)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_FILE);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon010)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_FILENAME);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon011)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_BACKUP);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon012)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_FORMAT);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon013)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_GREP);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon014)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_KEYBOARD);
}

TEST_F(EditWndTest, KeyBindingRestoresModifiersFromAssignedKeyLabel)
{
	auto worker = StartPropertyPageAction(LS(STR_PROPCOMMON),
		[](IUIAutomation*, cxx::WindowMessage::Handle page, std::stop_token) {
			const auto keys = ::GetDlgItem(page, IDC_LIST_KEY);
			const auto assigned = ::GetDlgItem(page, IDC_LIST_ASSIGNEDKEYS);
			ASSERT_NE(nullptr, keys);
			ASSERT_NE(nullptr, assigned);
			std::wstring key;
			ASSERT_TRUE(ApiWrap::List_GetText(keys, 0, key));
			const auto selectLabel = [&](const std::wstring& label) {
				const int index = ApiWrap::List_AddString(assigned, label.c_str());
				ASSERT_GE(index, 0);
				ASSERT_EQ(index, ApiWrap::List_SetCurSel(assigned, index));
				cxx::WindowMessage::Send(page, WM_COMMAND, MAKEWPARAM(IDC_LIST_ASSIGNEDKEYS, LBN_SELCHANGE), assigned);
			};
			const auto modified = L"Shift+Alt+" + key;
			selectLabel(modified);
			EXPECT_EQ(UINT{BST_CHECKED}, ::IsDlgButtonChecked(page, IDC_CHECK_SHIFT));
			EXPECT_EQ(UINT{BST_UNCHECKED}, ::IsDlgButtonChecked(page, IDC_CHECK_CTRL));
			EXPECT_EQ(UINT{BST_CHECKED}, ::IsDlgButtonChecked(page, IDC_CHECK_ALT));
			std::wstring label;
			ASSERT_TRUE(ApiWrap::List_GetText(keys, 0, label));
			EXPECT_EQ(modified, label);

			selectLabel(key);
			ASSERT_TRUE(ApiWrap::List_GetText(keys, 0, label));
			EXPECT_EQ(key, label);
			EXPECT_EQ(UINT{BST_UNCHECKED}, ::IsDlgButtonChecked(page, IDC_CHECK_SHIFT));
			EXPECT_EQ(UINT{BST_UNCHECKED}, ::IsDlgButtonChecked(page, IDC_CHECK_ALT));
		});
	ShowPropCommon(ID_PROPCOM_PAGENUM_KEYBOARD);
	worker.join();
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon015)
{
	const auto exportPath = GetIniFileName().replace_filename(L"カスタムメニュー.mnu");

	std::error_code ec;
	std::filesystem::remove(exportPath, ec);

	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartSettingsTransfer(LS(STR_PROPCOMMON), exportPath);

	ShowPropCommon(ID_PROPCOM_PAGENUM_CUSTMENU);

	t.join();

	std::filesystem::remove(exportPath, ec);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon016)
{
	const auto exportPath = GetIniFileName().replace_filename(L"強調キーワード.kwd");

	std::error_code ec;
	std::filesystem::remove(exportPath, ec);

	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartSettingsTransfer(LS(STR_PROPCOMMON), exportPath);

	ShowPropCommon(ID_PROPCOM_PAGENUM_KEYWORD);

	t.join();

	std::filesystem::remove(exportPath, ec);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon017)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_HELPER);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon018)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_MACRO);
}

/*!
 * 共通設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropCommon019)
{
	// 表示された共通設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPCOMMON));

	ShowPropCommon(ID_PROPCOM_PAGENUM_PLUGIN);
}

/*!
 * タイプ別設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropType001)
{
	// 表示されたタイプ別設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPTYPE));

	ShowPropType();
}

/*!
 * タイプ別設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropType002)
{
	// 表示されたタイプ別設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPTYPE));

	ShowPropType(ID_PROPTYPE_PAGENUM_SCREEN);
}

/*!
 * タイプ別設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropType003)
{
	const auto exportPath = GetIniFileName().replace_filename(L"基本.col");

	std::error_code ec;
	std::filesystem::remove(exportPath, ec);

	// 表示されたタイプ別設定を閉じるためのスレッドを起動する
	auto t = StartPropertyPageAction(LS(STR_PROPTYPE),
		[exportPath](IUIAutomation* pUIAutomation, cxx::WindowMessage::Handle hWndPage, std::stop_token st) {
			EmulateInvokeButton(pUIAutomation, hWndPage, L"文字色統一(<)...", st);
			if (const auto hWndDlgSameColor = window::WaitForDialog(L"文字色統一", st)) {
				EmulateInvokeButton(pUIAutomation, hWndDlgSameColor, L"全チェック(A)", st);
				EmulateInvokeButton(pUIAutomation, hWndDlgSameColor, L"全解除(N)", st);
				EmulateInvokeButton(pUIAutomation, hWndDlgSameColor, IDOK, st);
			}

			EmulateInvokeButton(pUIAutomation, hWndPage, L"背景色統一(>)...", st);
			if (const auto hWndDlgSameColor = window::WaitForDialog(L"背景色統一", st)) {
				EmulateInvokeButton(pUIAutomation, hWndDlgSameColor, L"全チェック(A)", st);
				EmulateInvokeButton(pUIAutomation, hWndDlgSameColor, L"全解除(N)", st);
				EmulateInvokeButton(pUIAutomation, hWndDlgSameColor, IDOK, st);
			}

			EmulateInvokeButton(pUIAutomation, hWndPage, IDC_BUTTON_EXPORT, st);	// L"エクスポート(X)..."
			EmulateEnterSaveFileName(pUIAutomation, exportPath, st);

			EmulateInvokeButton(pUIAutomation, hWndPage, IDC_BUTTON_IMPORT, st);	// L"インポート(I)..."
			EmulateEnterOpenFileName(pUIAutomation, exportPath, st);
		});

	ShowPropType(ID_PROPTYPE_PAGENUM_COLOR);

	t.join();

	std::filesystem::remove(exportPath, ec);
}

/*!
 * タイプ別設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropType004)
{
	// 表示されたタイプ別設定を閉じるためのスレッドを起動する
	auto t = StartPropertyPageAction(LS(STR_PROPTYPE), [](IUIAutomation*, cxx::WindowMessage::Handle hWndPage, std::stop_token) {
		// トラックバーのハンドルを取得する
		const auto hWndTrackbar = ::GetDlgItem(hWndPage, IDC_TRACKBAR_BACKIMG_TRANSPARENCY);
		ASSERT_THAT(hWndTrackbar, Ne(nullptr));
		::SetFocus(hWndTrackbar);

		// トラックバーのウインドウ矩形を取得する
		RECT rcTrackbar{};
		ASSERT_THAT(::GetWindowRect(hWndTrackbar, &rcTrackbar), IsTrue());

		const LONG x = (rcTrackbar.left + rcTrackbar.right) / 2;
		const LONG y = (rcTrackbar.top + rcTrackbar.bottom) / 2;

		std::vector<INPUT> inputs{};
		inputs.emplace_back(MakeMouseInputMove(x, y));
		inputs.emplace_back(MakeMouseInputWheel(-WHEEL_DELTA));
		EXPECT_THAT(SendInput(inputs), Eq(std::size(inputs)));

		FORWARD_WM_HSCROLL(hWndPage, hWndTrackbar, TB_LINEDOWN, -WHEEL_DELTA, ::SendMessageW);
	});

	ShowPropType(ID_PROPTYPE_PAGENUM_WINDOW);
}

/*!
 * タイプ別設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropType005)
{
	// 表示されたタイプ別設定を閉じるためのスレッドを起動する
	auto t = StartDialogCloser(LS(STR_PROPTYPE));

	ShowPropType(ID_PROPTYPE_PAGENUM_SUPPORT);
}

/*!
 * タイプ別設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropType006)
{
	const auto exportPath = GetIniFileName().replace_filename(L"テキスト.rkw");

	std::error_code ec;
	std::filesystem::remove(exportPath, ec);

	// 表示されたタイプ別設定を閉じるためのスレッドを起動する
	auto t = StartSettingsTransfer(LS(STR_PROPTYPE), exportPath);

	ShowPropType(ID_PROPTYPE_PAGENUM_REGEX);

	t.join();

	std::filesystem::remove(exportPath, ec);
}

/*!
 * タイプ別設定プロパティーシートの表示テスト
 */
TEST_F(EditWndTest, ShowPropType007)
{
	const auto exportPath = GetIniFileName().replace_filename(L"キーワードヘルプ.txt");

	std::error_code ec;
	std::filesystem::remove(exportPath, ec);

	// 表示されたタイプ別設定を閉じるためのスレッドを起動する
	auto t = StartSettingsTransfer(LS(STR_PROPTYPE), exportPath);

	ShowPropType(ID_PROPTYPE_PAGENUM_KEYHELP);

	t.join();

	std::filesystem::remove(exportPath, ec);
}

/*!
 * @brief CFontAutoDeleterのテスト
 */
TEST( CFontAutoDeleter, test )
{
	CFontAutoDeleter original;
	ASSERT_EQ(nullptr, original.GetFont());

	// Borrow the system font only as a template. The test owns the new
	// font until SetFont takes it, including on any failed precondition.
	const auto stock = GetStockFont(DEFAULT_GUI_FONT);
	ASSERT_NE(nullptr, stock);
	LOGFONTW descriptor{};
	ASSERT_EQ(static_cast<int>(sizeof(descriptor)), ::GetObjectW(stock, sizeof(descriptor), &descriptor));
	cxx::ResourceHolder<&::DeleteObject, HFONT> created{ ::CreateFontIndirectW(&descriptor) };
	const auto handle = created.get();
	ASSERT_NE(nullptr, handle);
	original.Adopt(created.release());
	ASSERT_EQ(handle, original.GetFont());

	CFontAutoDeleter copy(original);
	const auto clone = copy.GetFont();
	ASSERT_NE(nullptr, clone);
	ASSERT_NE(handle, clone);
	LOGFONTW copied{};
	ASSERT_EQ(static_cast<int>(sizeof(copied)), ::GetObjectW(clone, sizeof(copied), &copied));
	EXPECT_STREQ(descriptor.lfFaceName, copied.lfFaceName);
	EXPECT_EQ(descriptor.lfHeight, copied.lfHeight);
	EXPECT_EQ(descriptor.lfWeight, copied.lfWeight);

	copy.ReleaseOnDestroy();
	ASSERT_EQ(nullptr, copy.GetFont());
	// GetObjectType can retain OBJ_FONT for an invalidated GDI slot,
	// including after GdiFlush. The descriptor must cease to be readable.
	EXPECT_EQ(0, ::GetObjectW(clone, sizeof(copied), &copied));
	EXPECT_EQ(handle, original.GetFont());
	ASSERT_EQ(DWORD{OBJ_FONT}, ::GetObjectType(handle));
	{
		CFontAutoDeleter moved(std::move(original));
		ASSERT_EQ(handle, moved.GetFont());
		ASSERT_EQ(nullptr, original.GetFont());
		EXPECT_EQ(DWORD{OBJ_FONT}, ::GetObjectType(moved.GetFont()));
	}
	EXPECT_EQ(0, ::GetObjectW(handle, sizeof(copied), &copied));
	EXPECT_EQ(DWORD{OBJ_FONT}, ::GetObjectType(stock));
	EXPECT_EQ(static_cast<int>(sizeof(copied)), ::GetObjectW(stock, sizeof(copied), &copied));
}

} // namespace window
