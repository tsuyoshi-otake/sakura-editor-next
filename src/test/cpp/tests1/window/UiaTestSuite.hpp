/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */
#pragma once

#include "cxx/com_pointer.hpp"
#include "cxx/WindowMessage.hpp"
#include "dlg/ModalDialogCloser.hpp"
#include "util/tchar_convert.h"

#include <functional>
#include <future>
#include <optional>
#include <thread>

// UI Automation経由でGUI操作を行う
#include <UIAutomation.h>

namespace cxx {

/*!
 * @brief COMライブラリの初期化状態をRAIIで管理するクラス
 */
class COleInit final
{
public:
	COleInit() = default;
	~COleInit() noexcept
	{
		// S_FALSE も初期化回数に含まれる。RPC_E_CHANGED_MODE は含まれない。
		if (SUCCEEDED(m_result)) ::OleUninitialize();
	}

	COleInit(const COleInit&) = delete;
	COleInit& operator=(const COleInit&) = delete;

	[[nodiscard]] HRESULT Result() const noexcept { return m_result; }

private:
	const HRESULT m_result = ::OleInitialize(nullptr);
};

} // namespace cxx

namespace window {

//! デフォルトの待機時間
static constexpr auto defaultTimeoutMillis = 5000;

cxx::WindowMessage::Handle WaitForDialog(
	const std::wstring& title,
	std::stop_token st = {},
	ULONGLONG timeoutMillis = defaultTimeoutMillis
);

cxx::WindowMessage::Handle WaitForPopupMenu(
	std::stop_token st,
	ULONGLONG timeoutMillis = defaultTimeoutMillis
);

cxx::WindowMessage::Handle WaitForWindow(
	LPCWSTR targetClass,
	const std::optional<std::wstring>& optTitle = std::nullopt,
	std::stop_token st = {},
	ULONGLONG timeoutMillis = defaultTimeoutMillis
);

struct UiaTestSuite
{
	using WindowAction = std::function<void(IUIAutomation*, cxx::WindowMessage::Handle, std::stop_token)>;
	using AutomationAction = std::function<void(IUIAutomation*, std::stop_token)>;
	using IUIAutomationPtr = cxx::com_pointer<IUIAutomation>;
	using IUIAutomationConditionPtr = cxx::com_pointer<IUIAutomationCondition>;
	using IUIAutomationElementPtr = cxx::com_pointer<IUIAutomationElement>;
	using IUIAutomationElementArrayPtr = cxx::com_pointer<IUIAutomationElementArray>;
	using IUIAutomationInvokePatternPtr = cxx::com_pointer<IUIAutomationInvokePattern>;
	using IUIAutomationValuePatternPtr = cxx::com_pointer<IUIAutomationValuePattern>;

	//! アクションと COM 初期化を同じスレッドに所有させる。
	//! join は完了を待つ。スコープを抜けた場合は待機を中止してから合流する。
	class UiaWorker final
	{
	public:
		UiaWorker(UiaWorker&&) noexcept = default;
		void join() { m_worker.join(); }

	private:
		friend struct UiaTestSuite;
		UiaWorker(AutomationAction action, std::promise<HRESULT> ready);
		static void Run(std::stop_token st, AutomationAction action, std::promise<HRESULT> ready);
		std::jthread m_worker;
	};

	static void EmulateInvokeButton(
		IUIAutomation* pAutomation,
		_In_ cxx::WindowMessage::Handle hWndDlg,
		std::wstring_view caption,
		std::stop_token st
	);

	static void EmulateInvokeButton(
		IUIAutomation* pAutomation,
		_In_ cxx::WindowMessage::Handle hWndDlg,
		int nIDDlgItem,
		std::stop_token st
	);

	static void EmulateInvokeMenuItem(
		IUIAutomation* pAutomation,
		_In_ cxx::WindowMessage::Handle hWndPopupMenu,
		std::wstring_view caption,
		std::stop_token st
	);

	static WindowAction EmulateEnterFileName(
		const std::filesystem::path& path
	);

	static void EmulateEnterOpenFileName(
		IUIAutomation* pAutomation,
		const std::filesystem::path& path,
		std::stop_token st = {}
	);

	static void EmulateEnterSaveFileName(
		IUIAutomation* pAutomation,
		const std::filesystem::path& path,
		std::stop_token st = {}
	);

	//! UI AutomationでEnterキー押下を偽装
	static void EmulateHitEnter()
	{
		std::vector<INPUT> inputs{};
		inputs.emplace_back(MakeKeyboardInput(VK_RETURN, false));
		inputs.emplace_back(MakeKeyboardInput(VK_RETURN, true));
		EXPECT_THAT(SendInput(inputs), Eq(std::size(inputs)));
	}

	//! UI Automationでボタン押下を偽装
	static void EmulateInvoke(
		const IUIAutomationElementPtr& pElement
	)
	{
		IUIAutomationInvokePatternPtr pInvokePattern;
		ASSERT_HRESULT_SUCCEEDED(pElement->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&pInvokePattern)));
		ASSERT_HRESULT_SUCCEEDED(pInvokePattern->Invoke());
	}

	//! UI Automationで値設定
	static void EmulateSetValue(const IUIAutomationElementPtr& pElement, std::wstring_view val);

	static INPUT MakeMouseInputMove(LONG x, LONG y)
	{
		const auto vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
		const auto vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
		const auto vw = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
		const auto vh = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);

		INPUT input{};

		input.type = INPUT_MOUSE;
		input.mi.dwFlags = MOUSEEVENTF_MOVE
			| MOUSEEVENTF_ABSOLUTE
			| MOUSEEVENTF_VIRTUALDESK;
		input.mi.dx = ::MulDiv(x - vx, 65535, vw - 1);
		input.mi.dy = ::MulDiv(y - vy, 65535, vh - 1);

		return input;
	}

	static INPUT MakeMouseInputWheel(int delta)
	{
		INPUT input{};

		input.type = INPUT_MOUSE;
		input.mi.dwFlags = MOUSEEVENTF_WHEEL;
		input.mi.mouseData = static_cast<DWORD>(delta);

		return input;
	}

	static INPUT MakeKeyboardInput(WORD virtualKey, bool isKeyUp = false)
	{
		INPUT input{};

		input.type = INPUT_KEYBOARD;
		input.ki.wVk = virtualKey;
		input.ki.dwFlags = isKeyUp ? KEYEVENTF_KEYUP : 0;

		return input;
	}

	template<std::ranges::range T>
	static UINT SendInput(T& inputs)
	{
		return ::SendInput(UINT(std::size(inputs)), std::data(inputs), sizeof(decltype(inputs[0])));
	}

	/*!
	 * テストスイートの開始前に1回だけ呼ばれる関数
	 */
	static void SetUpUia();

	/*!
	 * テストスイートの終了後に1回だけ呼ばれる関数
	 */
	static void TearDownUia();

	/*!
	 * ダイアログを閉じるスレッドを開始する
	 *
	 * @param title タイトル
	 * @param action 閉じるアクション
	 * @return ダイアログを閉じるためのスレッド
	 */
	[[nodiscard]] UiaWorker StartDialogCloser(
		std::wstring_view title,
		const WindowAction& action,
		ULONGLONG timeoutMillis = defaultTimeoutMillis
	) const;

	/*!
	 * ファイルを開くダイアログを閉じるスレッドを開始する
	 *
	 * @param path ファイルパス
	 * @return ファイルを開くダイアログを閉じるためのスレッド
	 */
	[[nodiscard]] UiaWorker StartEnterOpenFileName(
		const std::filesystem::path& path
	) const;

	/*!
	 * ポップアップメニューを選択するスレッドを開始する
	 *
	 * @param menuLabel メニューラベル
	 * @return ポップアップメニューを選択するためのスレッド
	 */
	[[nodiscard]] UiaWorker StartPopupMenuSelector(
		std::wstring_view menuLabel,
		ULONGLONG timeoutMillis = defaultTimeoutMillis
	) const;

	/*!
	 * UI Automationを利用するスレッドを開始する
	 *
	 * @param action 実行するアクション
	 * @return スレッド
	 */
	[[nodiscard]] UiaWorker StartUiaThread(AutomationAction action) const;

	/*!
	 * ウィンドウを閉じるスレッドを開始する
	 *
	 * @param targetClass ウィンドウクラス名
	 * @param optTitle タイトル
	 * @param action 閉じるアクション
	 * @return ウィンドウを閉じるためのスレッド
	 */
	[[nodiscard]] UiaWorker StartWindowCloser(
		LPCWSTR targetClass,
		const std::optional<std::wstring>& optTitle,
		const WindowAction& action,
		ULONGLONG timeoutMillis = defaultTimeoutMillis
	) const;

	/*!
	 * ダイアログを閉じるスレッドを開始する
	 *
	 * @param dialogTitle タイトル
	 * @return ダイアログを閉じるためのスレッド
	 */
	[[nodiscard]] UiaWorker StartDialogCloser(
		std::wstring_view dialogTitle,
		ULONGLONG timeoutMillis = defaultTimeoutMillis
	) const;

private:
	static thread_local std::optional<cxx::COleInit> s_apartment;
};

} // namespace window
