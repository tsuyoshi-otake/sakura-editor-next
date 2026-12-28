/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "window/UiaTestSuite.hpp"

#include <sakura/foundation/CallbackBoundary.h>

#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <new>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>

namespace cxx {

template<typename TQuery, typename R = std::invoke_result_t<TQuery&>>
R WaitForQuery(
	TQuery&& query,
	std::stop_token st,
	ULONGLONG timeoutMillis,
	DWORD intervalMillis = 100
)
{
	const auto startTick = ::GetTickCount64();
	std::condition_variable_any cancelled;
	std::mutex waitMutex;

	while (!st.stop_requested()) {
		// 脱出条件を満たしたら抜ける
		auto result = query();
		if (result) return result;

		// タイムアウトしたら抜ける
		const auto elapsed = ::GetTickCount64() - startTick;	// 経過時間
		if (timeoutMillis <= elapsed) break;

		// テスト終了時はポーリング間隔を待たずに中止できるようにする。
		const auto delay = std::min<ULONGLONG>(intervalMillis, timeoutMillis - elapsed);
		std::unique_lock lock(waitMutex);
		cancelled.wait_for(lock, st, std::chrono::milliseconds(delay), [] { return false; });
	}

	return {};
}

} // namespace cxx

namespace uia {

// _bstr_t に SysAllocStringLen の所有権を渡す。文字列の再コピーは不要。
_bstr_t AutomationString(std::wstring_view value)
{
	if (value.size() > (std::numeric_limits<UINT>::max)()) throw std::length_error("UI Automation string");
	auto* text = ::SysAllocStringLen(value.data(), static_cast<UINT>(value.size()));
	if (!text) throw std::bad_alloc();
	return _bstr_t(text, false);
}

inline cxx::com_pointer<IUIAutomationElement> FindFirst(
	const cxx::com_pointer<IUIAutomationElement>& pDlg,
	TreeScope scope,
	const cxx::com_pointer<IUIAutomationCondition>& pCondition
)
{
	cxx::com_pointer<IUIAutomationElement> pItem;
	if (FAILED(pDlg->FindFirst(scope, pCondition, &pItem))) return nullptr;
	return pItem;
}

cxx::com_pointer<IUIAutomationCondition> CreatePropertyCondition(
	IUIAutomation* pAutomation,
	PROPERTYID propertyId,
	const _variant_t& value
)
{
	cxx::com_pointer<IUIAutomationCondition> condition;
	_com_util::CheckError(pAutomation->CreatePropertyCondition(propertyId, value, &condition));
	return condition;
}

cxx::com_pointer<IUIAutomationElement> ElementFromHandle(
	IUIAutomation* pAutomation,
	_In_ cxx::WindowMessage::Handle hWnd
)
{
	cxx::com_pointer<IUIAutomationElement> pElement;
	_com_util::CheckError(pAutomation->ElementFromHandle(hWnd, &pElement));
	return pElement;
}

cxx::com_pointer<IUIAutomationElement> FindFirst(
	IUIAutomation* pAutomation,
	_In_ cxx::WindowMessage::Handle hWndDlg,
	TreeScope scope,
	const cxx::com_pointer<IUIAutomationCondition>& pCondition,
	std::stop_token st = {},
	ULONGLONG timeoutMillis = window::defaultTimeoutMillis
)
{
	const auto pDlg = ElementFromHandle(pAutomation, hWndDlg);
	return cxx::WaitForQuery([pDlg, scope, pCondition] {
		return uia::FindFirst(pDlg, scope, pCondition);
	}, st, timeoutMillis);
}

cxx::com_pointer<IUIAutomationElement> GetFocusedElement(
	IUIAutomation* pAutomation
)
{
	cxx::com_pointer<IUIAutomationElement> pFocusedElement;
	_com_util::CheckError(pAutomation->GetFocusedElement(&pFocusedElement));
	return pFocusedElement;
}

template<typename... Conditions>
	requires (1 < sizeof...(Conditions)) && (std::convertible_to<Conditions, IUIAutomationCondition*>&& ...)
inline cxx::com_pointer<IUIAutomationCondition> CreateAndCondition(
	IUIAutomation* pAutomation,
	Conditions... conditions
)
{
	std::array<IUIAutomationCondition*, sizeof...(Conditions)> arrayOfCondtions{
		static_cast<IUIAutomationCondition*>(conditions)...
	};

	cxx::com_pointer<IUIAutomationCondition> condition;
	_com_util::CheckError(pAutomation->CreateAndConditionFromNativeArray(std::data(arrayOfCondtions), int(std::size(arrayOfCondtions)), &condition));
	return condition;
}

} // namespace uia

namespace window {
namespace {

// クラス名の文字列と整数アトムを区別し、非同期の検索でも借用ポインタを残さない。
class WindowQuery final
{
public:
	enum class Kind { Foreground, PopupMenu };

	WindowQuery(LPCWSTR targetClass, std::optional<std::wstring> title, Kind kind)
		: m_title(std::move(title)), m_kind(kind)
	{
		if (IS_INTRESOURCE(targetClass)) m_atom = LOWORD(reinterpret_cast<ULONG_PTR>(targetClass));
		else m_className.emplace(targetClass);
	}

	[[nodiscard]] cxx::WindowMessage::Handle operator()() const
	{
		// WinMain のテストは別プロセスにダイアログを表示する。
		const auto name = m_className ? m_className->c_str() : MAKEINTRESOURCEW(m_atom);
		const auto found = ::FindWindowW(name, m_title ? m_title->c_str() : nullptr);
		const auto label = m_kind == Kind::PopupMenu ? "popup-menu" : "window";
		if (!found) std::clog << label << " not found." << std::endl;
		else if (!::IsWindowVisible(found)) std::clog << label << " is not visible." << std::endl;
		else if (!::IsWindowEnabled(found)) std::clog << label << " is disabled." << std::endl;
		else if (m_kind == Kind::Foreground && found != ::GetForegroundWindow()) {
			std::clog << "window is not foreground." << std::endl;
		} else {
			return found;
		}
		return nullptr;
	}

private:
	std::optional<std::wstring> m_className;
	ATOM m_atom{};
	std::optional<std::wstring> m_title;
	Kind m_kind;
};

} // namespace

cxx::WindowMessage::Handle WaitForDialog(
	const std::wstring& title,
	std::stop_token st,
	ULONGLONG timeoutMillis
)
{
	return WaitForWindow(MAKEINTRESOURCEW(dialog::ModalDialogCloser::DIALOG_CLASS), title, st, timeoutMillis);
}

cxx::WindowMessage::Handle WaitForPopupMenu(
	std::stop_token st,
	ULONGLONG timeoutMillis
)
{
	return cxx::WaitForQuery(WindowQuery{ MAKEINTRESOURCEW(32768), std::nullopt, WindowQuery::Kind::PopupMenu },
		st, timeoutMillis);
}

cxx::WindowMessage::Handle WaitForWindow(
	LPCWSTR targetClass,
	const std::optional<std::wstring>& optTitle,
	std::stop_token st,
	ULONGLONG timeoutMillis
)
{
	return cxx::WaitForQuery(WindowQuery{ targetClass, optTitle, WindowQuery::Kind::Foreground }, st, timeoutMillis);
}

thread_local std::optional<cxx::COleInit> UiaTestSuite::s_apartment;

/*!
 * テストスイートの開始前に1回だけ呼ばれる関数
 */
/* static */ void UiaTestSuite::SetUpUia()
{
	ASSERT_HRESULT_SUCCEEDED(s_apartment.emplace().Result());
}

/*!
 * テストスイートの終了後に1回だけ呼ばれる関数
 */
/* static */ void UiaTestSuite::TearDownUia()
{
	// OLEをシャットダウンする
	s_apartment.reset();
}

/* static */ void UiaTestSuite::EmulateInvokeButton(
	IUIAutomation* pAutomation,
	_In_ cxx::WindowMessage::Handle hWndDlg,
	std::wstring_view caption,
	std::stop_token st
)
{
	// ボタンの検索条件を構築する
	auto pControlTypeCondition = uia::CreatePropertyCondition(pAutomation, UIA_ControlTypePropertyId, UIA_ButtonControlTypeId);
	auto pNameCondition = uia::CreatePropertyCondition(pAutomation, UIA_NamePropertyId, uia::AutomationString(caption));
	auto pFinalCondition = uia::CreateAndCondition(pAutomation, pControlTypeCondition, pNameCondition);

	// ボタンを検索する
	auto pItem = uia::FindFirst(pAutomation, hWndDlg, TreeScope_Subtree, pFinalCondition, st);
	ASSERT_THAT(pItem, NotNull()) << "button not found: " << cxx::to_string(caption);

	if (st.stop_requested()) {
		return;
	}

	// ボタンを押下する
	EmulateInvoke(pItem);
}

/* static */ void UiaTestSuite::EmulateInvokeButton(
	IUIAutomation* pAutomation,
	_In_ cxx::WindowMessage::Handle hWndDlg,
	int nIDDlgItem,
	std::stop_token st
)
{
	// コントロールIDを10進数文字列にする
	const auto automationId = std::to_wstring(nIDDlgItem);

	// ボタンの検索条件を構築する
	auto pControlTypeCondition = uia::CreatePropertyCondition(pAutomation, UIA_ControlTypePropertyId, UIA_ButtonControlTypeId);
	auto pAutomationIdCondition = uia::CreatePropertyCondition(pAutomation, UIA_AutomationIdPropertyId, uia::AutomationString(automationId));
	auto pFinalCondition = uia::CreateAndCondition(pAutomation, pControlTypeCondition, pAutomationIdCondition);

	// ボタンを検索する
	auto pItem = uia::FindFirst(pAutomation, hWndDlg, TreeScope_Subtree, pFinalCondition, st);
	ASSERT_THAT(pItem, NotNull()) << "button not found: #" << cxx::to_string(automationId);

	if (st.stop_requested()) {
		return;
	}

	// ボタンを押下する
	EmulateInvoke(pItem);
}

/* static */ void UiaTestSuite::EmulateInvokeMenuItem(
	IUIAutomation* pAutomation,
	_In_ cxx::WindowMessage::Handle hWndPopupMenu,
	std::wstring_view caption,
	std::stop_token st
)
{
	// メニュー項目の検索条件を構築する
	auto pControlTypeCondition = uia::CreatePropertyCondition(pAutomation, UIA_ControlTypePropertyId, UIA_MenuItemControlTypeId);
	auto pNameCondition = uia::CreatePropertyCondition(pAutomation, UIA_NamePropertyId, uia::AutomationString(caption));
	auto pFinalCondition = uia::CreateAndCondition(pAutomation, pControlTypeCondition, pNameCondition);

	// メニュー項目を検索する
	auto pItem = uia::FindFirst(pAutomation, hWndPopupMenu, TreeScope_Subtree, pFinalCondition, st);
	ASSERT_THAT(pItem, NotNull()) << "menu-item not found: " << cxx::to_string(caption);

	if (st.stop_requested()) {
		return;
	}

	// メニュー項目を選択する
	EmulateInvoke(pItem);
}

void UiaTestSuite::EmulateSetValue(const IUIAutomationElementPtr& pElement, std::wstring_view val)
{
	ASSERT_THAT(pElement, NotNull());
	IUIAutomationValuePatternPtr pValuePattern;
	ASSERT_HRESULT_SUCCEEDED(pElement->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&pValuePattern)));
	ASSERT_HRESULT_SUCCEEDED(pValuePattern->SetValue(uia::AutomationString(val)));
}

/* static */ UiaTestSuite::WindowAction UiaTestSuite::EmulateEnterFileName(
	const std::filesystem::path& path
)
{
	return [path] (IUIAutomation* pAutomation, cxx::WindowMessage::Handle dialog, std::stop_token st) {
		if (st.stop_requested()) return;
		// ファイル名を入力する
		ASSERT_EQ(dialog, ::GetForegroundWindow());
		ASSERT_NO_FATAL_FAILURE(EmulateSetValue(uia::GetFocusedElement(pAutomation), path.native()));

		// 停止要求が来ていたら抜ける
		if (st.stop_requested()) {
			return;
		}

		// Enterキーを押下して閉じる
		ASSERT_EQ(dialog, ::GetForegroundWindow());
		EmulateHitEnter();
	};
}

/* static */ void UiaTestSuite::EmulateEnterOpenFileName(
	IUIAutomation* pAutomation,
	const std::filesystem::path& path,
	std::stop_token st
)
{
	const auto action = EmulateEnterFileName(path);

	if (const auto hWndDlgOpenFile = window::WaitForDialog(L"開く", st)) {
		action(pAutomation, hWndDlgOpenFile, st);
	}
}

/* static */ void UiaTestSuite::EmulateEnterSaveFileName(
	IUIAutomation* pAutomation,
	const std::filesystem::path& path,
	std::stop_token st
)
{
	const auto action = EmulateEnterFileName(path);

	if (const auto hWndDlgOpenFile = window::WaitForDialog(L"名前を付けて保存", st)) {
		action(pAutomation, hWndDlgOpenFile, st);
	}
}

/*!
 * ダイアログを閉じるスレッドを開始する
 *
 * @param dialogTitle タイトル
 * @param action 閉じるアクション
 * @param timeoutMillis タイムアウト時間（ミリ秒）
 * @return ダイアログを閉じるためのスレッド
 */
UiaTestSuite::UiaWorker UiaTestSuite::StartDialogCloser(
	std::wstring_view dialogTitle,
	const WindowAction& action,
	ULONGLONG timeoutMillis
) const
{
	LPCWSTR targetClass = MAKEINTRESOURCEW(dialog::ModalDialogCloser::DIALOG_CLASS);

	return StartWindowCloser(targetClass, std::wstring{ dialogTitle }, action, timeoutMillis);
}

/*!
 * ファイルを開くダイアログを閉じるスレッドを開始する
 *
 * @param path ファイルパス
 * @return ファイルを開くダイアログを閉じるためのスレッド
 */
UiaTestSuite::UiaWorker UiaTestSuite::StartEnterOpenFileName(
	const std::filesystem::path& path
) const
{
	return StartDialogCloser(L"開く", EmulateEnterFileName(path));
}

/*!
 * ポップアップメニューを選択するスレッドを開始する
 *
 * @param menuLabel メニューラベル
 * @return ポップアップメニューを選択するためのスレッド
 */
UiaTestSuite::UiaWorker UiaTestSuite::StartPopupMenuSelector(
	std::wstring_view menuLabel,
	ULONGLONG timeoutMillis
) const
{
	return StartUiaThread([label = std::wstring(menuLabel), timeoutMillis] (IUIAutomation* pAutomation, std::stop_token st) {
		// ポップアップメニューを検索する
		const auto hWndFound = window::WaitForPopupMenu(st, timeoutMillis);
		ASSERT_THAT(hWndFound, NotNull());

		// 停止要求が来ていたら抜ける
		if (st.stop_requested()) {
			return;
		}

		// 閉じるアクションを実行する
		EmulateInvokeMenuItem(pAutomation, hWndFound, label, st);
	});
}

/*!
 * UI Automationを利用するスレッドを開始する
 *
 * @param action 実行するアクション
 * @return スレッド
 */
UiaTestSuite::UiaWorker UiaTestSuite::StartUiaThread(AutomationAction action) const
{
	// 操作担当が起動できないままモーダル画面に入ると、テストは閉じられなくなる。
	std::promise<HRESULT> ready;
	auto startup = ready.get_future();
	UiaWorker worker(std::move(action), std::move(ready));
	const auto result = startup.get();
	if (FAILED(result)) throw std::system_error(result, std::system_category(), "UI Automation startup");
	return worker;
}

UiaTestSuite::UiaWorker::UiaWorker(AutomationAction action, std::promise<HRESULT> ready)
	: m_worker(&Run, std::move(action), std::move(ready))
{
}

void UiaTestSuite::UiaWorker::Run(std::stop_token st, AutomationAction action, std::promise<HRESULT> ready)
{
	if (!platform::foundation::CallbackBoundary::Try([&] {
		try {
			cxx::COleInit apartment;
			IUIAutomationPtr automation = nullptr;
			auto result = apartment.Result();
			if (SUCCEEDED(result)) {
				result = automation.CreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER);
			}
			ready.set_value(result);
			if (FAILED(result) || st.stop_requested()) return;
			action(automation, st);
		} catch (const std::exception& e) {
			FAIL() << "std::exception: " << typeid(e).name() << ": " << e.what();
		} catch (const _com_error& e) {
			FAIL() << "_com_error: " << cxx::to_string(e.ErrorMessage());
		}
	})) {
		FAIL() << "unknown non-std exception";
	}
}

/*!
 * ウィンドウを閉じるスレッドを開始する
 *
 * @param targetClass ウィンドウクラス名
 * @param optTitle タイトル
 * @param action 閉じるアクション
 * @param timeoutMillis タイムアウト時間（ミリ秒）
 * @return ウィンドウを閉じるためのスレッド
 */
UiaTestSuite::UiaWorker UiaTestSuite::StartWindowCloser(
	LPCWSTR targetClass,
	const std::optional<std::wstring>& optTitle,
	const WindowAction& action,
	ULONGLONG timeoutMillis
) const
{
	return StartUiaThread([query = WindowQuery{ targetClass, optTitle, WindowQuery::Kind::Foreground },
		action, timeoutMillis] (IUIAutomation* pAutomation, std::stop_token st) {
		// テスト対象ウィンドウを検索する
		const auto hWndFound = cxx::WaitForQuery(query, st, timeoutMillis);
		ASSERT_THAT(hWndFound, NotNull());

		// 停止要求が来ていたら抜ける
		if (st.stop_requested()) {
			return;
		}

		// 閉じるアクションを実行する
		action(pAutomation, hWndFound, st);
	});
}

/*!
 * ダイアログを閉じるスレッドを開始する
 *
 * @param title タイトル
 * @param timeoutMillis タイムアウト時間（ミリ秒）
 * @return ダイアログを閉じるためのスレッド
 */
UiaTestSuite::UiaWorker UiaTestSuite::StartDialogCloser(
	std::wstring_view title,
	ULONGLONG timeoutMillis
) const
{
	return StartDialogCloser(title, [] (IUIAutomation* pUIAutomation, cxx::WindowMessage::Handle hWndDlg, std::stop_token st) {
		// OKボタンを押下して閉じる
		EmulateInvokeButton(pUIAutomation, hWndDlg, IDOK, st);
	}, timeoutMillis);
}

TEST(UiaWorkerLifetime, ExplicitJoinCompletesTheActionInItsOwnApartment)
{
	HRESULT nestedResult = E_UNEXPECTED;
	bool cancelled = true;
	auto worker = UiaTestSuite{}.StartUiaThread([&](IUIAutomation* automation, std::stop_token st) {
		ASSERT_NE(nullptr, automation);
		const cxx::COleInit nested;
		nestedResult = nested.Result();
		cancelled = st.stop_requested();
	});
	worker.join();
	EXPECT_EQ(S_FALSE, nestedResult);
	EXPECT_FALSE(cancelled);
}

TEST(UiaWorkerLifetime, ScopeExitCancelsTheQueryAndJoinsAfterFixtureDestruction)
{
	using namespace std::chrono_literals;
	std::promise<void> entered;
	auto querying = entered.get_future();
	unsigned attempts = 0;
	bool stopped = false;
	{
		auto worker = UiaTestSuite{}.StartUiaThread([&](IUIAutomation*, std::stop_token st) {
			(void)cxx::WaitForQuery([&] {
				if (++attempts == 1) entered.set_value();
				return false;
			}, st, 3000, 3000);
			stopped = st.stop_requested();
		});
		ASSERT_EQ(std::future_status::ready, querying.wait_for(3s));
	}
	EXPECT_TRUE(stopped);
	EXPECT_EQ(1u, attempts);
}

} // namespace window
