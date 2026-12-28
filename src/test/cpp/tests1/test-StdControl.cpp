/*! @file */
/*
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "apiwrap/StdControl.h"
#include "apiwrap/CommonControl.h"

#include "cxx/ResourceHolder.hpp"
#include "dlg/CDialog.h"
#include "util/window.h"

#include "sakura_rc.h"

using namespace std::literals::string_literals;

/*!
 * 仮定義用namespace
 *
 * 実装に必要だが未定義の関数を、ここに仮定義する
 */
namespace ApiWrap {

using SGetTextResult = apiwrap::SGetTextResult;

/*!
 * @brief 指定したウインドウのテキストを取得する
 */
SGetTextResult GetWindowTextW(cxx::WindowMessage::Handle hWnd)
{
	if (std::wstring buffer; Wnd_GetText(hWnd, buffer)) {
		return SGetTextResult(std::move(buffer));
	}
	return SGetTextResult();
}

/*!
 * @brief 指定したウインドウのテキストを変更する
 */
bool SetWindowTextW(cxx::WindowMessage::Handle hWnd, const std::wstring& text)
{
	return Wnd_SetText(hWnd, std::data(text));
}

/*!
 * @brief 指定したエディットコントロールの入力文字数を制限する
 */
template<std::ranges::sized_range T>
void LimitEditText(cxx::WindowMessage::Handle hWnd, const T& buffer)
{
	EditCtl_LimitText(hWnd, std::size(buffer) - 1);
}

/*!
 * @brief リストボックスに項目を追加する
 */
template<std::ranges::input_range R>
void AddLbItems(cxx::WindowMessage::Handle hWnd, const R& items)
{
	for (const auto& item : items) {
		ApiWrap::List_AddString(hWnd, std::data(item));
	}
}

/*!
 * @brief リストボックスの項目テキストを取得する
 *
 * @note このメソッドが必要な実装には、おそらく問題がある。
 */
SGetTextResult GetLbItemText(cxx::WindowMessage::Handle hWnd, size_t index)
{
	if (std::wstring buffer; List_GetText(hWnd, static_cast<int>(index), buffer)) {
		return SGetTextResult(std::move(buffer));
	}
	return SGetTextResult();
}

/*!
 * @brief 指定したkコンボボックスの入力文字数を制限する
 */
template<std::ranges::sized_range T>
int LimitCbText(cxx::WindowMessage::Handle hWnd, const T& buffer)
{
	return Combo_LimitText(hWnd, std::size(buffer) - 1);
}

/*!
 * @brief コンボボックスに項目を追加する
 */
template<std::ranges::input_range R>
void AddCbItems(cxx::WindowMessage::Handle hWnd, const R& items)
{
	for (const auto& item : items) {
		ApiWrap::Combo_AddString(hWnd, std::data(item));
	}
}

/*!
 * @brief コンボボックスの項目テキストを取得する
 *
 * @note このメソッドが必要な実装には、おそらく問題がある。
 */
SGetTextResult GetCbItemText(cxx::WindowMessage::Handle hWnd, size_t index)
{
	if (std::wstring buffer; Combo_GetLBText(hWnd, static_cast<int>(index), buffer)) {
		return SGetTextResult(std::move(buffer));
	}
	return SGetTextResult();
}

/*!
 * @brief 指定したウインドウのテキストを変更する
 */
bool SetDlgItemTextW(cxx::WindowMessage::Handle hDlg, int nIdDlgItem, const std::wstring& text)
{
	return DlgItem_SetText(hDlg, nIdDlgItem, std::data(text));
}

void CheckDlgButton(cxx::WindowMessage::Handle hDlg, int nIDButton, bool bCheck = true)
{
	CheckDlgButtonBool(hDlg, nIDButton, bCheck);
}

bool IsDlgButtonChecked(cxx::WindowMessage::Handle hDlg, int nIDButton)
{
	return IsDlgButtonCheckedBool(hDlg, nIDButton);
}

bool EnableDlgItem(cxx::WindowMessage::Handle hDlg, int nIDDlgItem, bool enable = true)
{
	return DlgItem_Enable(hDlg, nIDDlgItem, enable);
}

} // namespace ApiWrap

namespace window {

using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;

TEST(ApiWrap, ChildLayoutReplaysBothSiblingsWhenAMiddleChildIsDestroyed)
{
	const auto instance = ::GetModuleHandleW(nullptr);
	WindowHolder parent{ ::CreateWindowExW(0, WC_STATIC, L"", WS_POPUP,
		20, 20, 120, 80, nullptr, nullptr, instance, nullptr) };
	ASSERT_TRUE(parent);
	const auto child = [&] {
		return ::CreateWindowExW(0, WC_STATIC, L"", WS_CHILD, 0, 0, 1, 1,
			parent.get(), nullptr, instance, nullptr);
	};
	const auto first = child();
	const auto removed = child();
	const auto last = child();
	ASSERT_TRUE(first && removed && last);
	ApiWrap::ChildWindowLayout<3> layout;
	layout.Place(nullptr, 0, 0, 0, 0);
	layout.Place(first, 2, 3, 20, 30);
	layout.Place(removed, 4, 5, 10, 10);
	layout.Place(last, 40, 20, 50, 40);
	ASSERT_TRUE(::DestroyWindow(removed));
	layout.Apply();
	const auto expectBounds = [&](cxx::WindowMessage::Handle control, const RECT& expected) {
		RECT actual{};
		ASSERT_TRUE(::GetWindowRect(control, &actual));
		::MapWindowPoints(nullptr, parent.get(), reinterpret_cast<POINT*>(&actual), 2);
		EXPECT_TRUE(::EqualRect(&expected, &actual));
	};
	expectBounds(first, {2, 3, 22, 33});
	expectBounds(last, {40, 20, 90, 60});
}

TEST(ApiWrap, EmptyTitleIgnoresStaleLastErrorAndInvalidWindowClearsOutput)
{
	WindowHolder control{ ::CreateWindowExW(0, WC_STATIC, L"", WS_POPUP, 0, 0, 1, 1,
		nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(control);
	std::wstring text = L"previous";
	::SetLastError(ERROR_FILE_NOT_FOUND);
	EXPECT_TRUE(ApiWrap::Wnd_GetText(control.get(), text));
	EXPECT_TRUE(text.empty());

	CNativeW native(L"previous");
	::SetLastError(ERROR_FILE_NOT_FOUND);
	EXPECT_TRUE(ApiWrap::Wnd_GetText(control.get(), native));
	EXPECT_EQ(0, native.GetStringLength());
	EXPECT_FALSE(ApiWrap::Wnd_GetText(nullptr, text));
	EXPECT_TRUE(text.empty());
}

TEST(ApiWrap, TextOperandBorrowsTheSendersBufferWithoutLosingEmbeddedNuls)
{
	using Message = cxx::WindowMessage;
	EXPECT_EQ(nullptr, Message::BorrowedText(Message::ToLong(nullptr)));
	wchar_t source[] = { L'a', L'\0', L'b', L'\0' };
	const auto encoded = Message::ToLong(source);
	const auto* text = Message::BorrowedText(encoded);
	ASSERT_EQ(&source[0], text);
	EXPECT_EQ(encoded, Message::ToLong(text));
	EXPECT_EQ(L'b', text[2]);
	source[2] = L'c';
	EXPECT_EQ(L'c', text[2]);
	EXPECT_THAT(std::span(text, std::size(source)),
		::testing::ElementsAre(L'a', L'\0', source[2], L'\0'));
}

TEST(ApiWrap, ComboBoxPreservesBorrowedItemDataAndChecksTerminatorSpace)
{
	WindowHolder combo{ ::CreateWindowExW(0, WC_COMBOBOX, L"", WS_POPUP, 0, 0, 1, 1,
		nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(combo);
	ASSERT_EQ(0, ApiWrap::Combo_AddString(combo.get(), L"abc"));
	int payload = 42;
	ASSERT_NE(CB_ERR, ApiWrap::Combo_SetItemData(combo.get(), 0, &payload));
	EXPECT_EQ(cxx::WindowMessage::ToLong(&payload), ApiWrap::Combo_GetItemData(combo.get(), 0));
	EXPECT_EQ(&payload, cxx::WindowMessage::Send<int*>(combo.get(), CB_GETITEMDATA, 0));
	EXPECT_EQ(CB_ERR, ApiWrap::Combo_GetItemData(combo.get(), 1));

	WCHAR text[] = L"old";
	EXPECT_EQ(CB_ERRSPACE, ApiWrap::Combo_GetLBText(combo.get(), 0, std::span<WCHAR>(text, 3)));
	EXPECT_STREQ(L"old", text);
	EXPECT_EQ(3, ApiWrap::Combo_GetLBText(combo.get(), 0, text));
	EXPECT_STREQ(L"abc", text);
	EXPECT_EQ(CB_ERR, ApiWrap::Combo_GetLBText(combo.get(), -1, text));
	std::wstring result = L"old";
	EXPECT_FALSE(ApiWrap::Combo_GetLBText(combo.get(), 1, result));
	EXPECT_TRUE(result.empty());
}

TEST(ApiWrap, TreeItemTextGrowsPastTheFirstBufferAndKeepsTheItemPayload)
{
	INITCOMMONCONTROLSEX controls{ sizeof(controls), ICC_TREEVIEW_CLASSES };
	ASSERT_TRUE(::InitCommonControlsEx(&controls));
	WindowHolder tree{ ::CreateWindowExW(0, WC_TREEVIEWW, L"", WS_POPUP, 0, 0, 80, 60,
		nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(tree);

	std::wstring label(180, L'a');
	TVINSERTSTRUCTW insert{};
	insert.hParent = TVI_ROOT;
	insert.hInsertAfter = TVI_LAST;
	insert.item.mask = TVIF_TEXT | TVIF_PARAM;
	insert.item.pszText = label.data();
	insert.item.lParam = 73;
	TVITEMW item{};
	item.hItem = TreeView_InsertItem(tree.get(), &insert);
	ASSERT_NE(nullptr, item.hItem);
	item.mask = TVIF_TEXT | TVIF_PARAM;
	ApiWrap::TreeView_ExpandAll(tree.get(), true, 0);
	std::vector<WCHAR> text;
	ASSERT_TRUE(ApiWrap::TreeView_GetItemTextVector(tree.get(), item, text));
	EXPECT_EQ(text.data(), item.pszText);
	EXPECT_EQ(label, item.pszText);
	EXPECT_EQ(73, item.lParam);
}

/*!
 * ウインドウ全般を対象とするラッパーメソッドのテスト
 */
TEST(ApiWrap, WndTest001)
{
	EXPECT_THAT(ApiWrap::GetWindowTextW(nullptr), IsFalse());

	const auto expected = L"0123456789012345678901234567890123456789"s;

	const auto hInstance = ::GetModuleHandleW(nullptr);
	const auto hWnd = ::CreateWindowExW(0, WC_STATIC, std::data(expected), 0, 1, 1, 1, 1, nullptr, nullptr, hInstance, nullptr);

	WindowHolder windowHolder{ hWnd };

	// 単純な取得
	EXPECT_THAT(ApiWrap::GetWindowTextW(hWnd), StrEq(expected));

	// GitHub #1528 の退行防止テストケース。
	// 取得する文字列の長さが basic_string::capacity と同じだった場合に一文字取りこぼしていた。
	std::wstring s(std::size(expected) - 1, L'\0');
	EXPECT_THAT(ApiWrap::Wnd_GetText(hWnd, s), IsTrue());
	EXPECT_THAT(s, StrEq(expected));

	ApiWrap::SetWindowTextW(hWnd, L"test"s);
	EXPECT_THAT(ApiWrap::GetWindowTextW(hWnd), StrEq(L"test"));

	CNativeW cmemText;
	EXPECT_THAT(ApiWrap::Wnd_GetText(hWnd, cmemText), IsTrue());
	EXPECT_THAT(cmemText.GetStringPtr(), StrEq(L"test"));
}

/*!
 * エディットコントロールを対象とするラッパーメソッドのテスト
 */
TEST(ApiWrap, EditCtlTest001)
{
	const auto hInstance = ::GetModuleHandleW(nullptr);
	const auto hWnd = ::CreateWindowExW(0, WC_EDIT, L"", 0, 1, 1, 1, 1, nullptr, nullptr, hInstance, nullptr);

	WindowHolder windowHolder{ hWnd };

	// サイズ20の配列バッファを用意する
	StaticString<20> arrayBuffer{};

	// テキストサイズに制限をかける
	ApiWrap::LimitEditText(hWnd, arrayBuffer);

	// 現在のテキストを取得
	EXPECT_THAT(ApiWrap::GetWindowTextW(hWnd), StrEq(L""));

	// 制限を無視してテキストを変更（変更できてしまう仕様）
	ApiWrap::SetWindowTextW(hWnd, std::format(L"{:a<20}", L'a'));
	EXPECT_THAT(ApiWrap::GetWindowTextW(hWnd), StrEq(std::format(L"{:a<20}", L'a')));
}

/*!
 * リストボックスを対象とするラッパーメソッドのテスト
 */
TEST(ApiWrap, ListTest001) {
	const auto expected = L"0123456789abcdef"s;

	const auto hInstance = ::GetModuleHandleW(nullptr);
	const auto hWnd = ::CreateWindowExW(0, WC_LISTBOX, L"", 0, 1, 1, 1, 1, nullptr, nullptr, hInstance, nullptr);

	WindowHolder windowHolder{ hWnd };

	// アイテムを追加
	ApiWrap::AddLbItems(hWnd, std::array{ expected, L""s });

	// アイテム数を取得
	EXPECT_THAT(ApiWrap::List_GetCount(hWnd), Eq(2));

	// 初期状態は未選択
	EXPECT_THAT(ApiWrap::List_GetCurSel(hWnd), Eq(LB_ERR));

	// プログラム的にアイテム選択する
	EXPECT_THAT(ApiWrap::List_SetCurSel(hWnd, 1), Eq(1));
	EXPECT_THAT(ApiWrap::List_GetCurSel(hWnd), Eq(1));

	// 指定したアイテムの表示文字列を取得（この機能はあまり重要でない）
	EXPECT_THAT(ApiWrap::GetLbItemText(hWnd, 0), StrEq(expected));
	EXPECT_THAT(ApiWrap::GetLbItemText(hWnd, 1), StrEq(L""));
	EXPECT_THAT(ApiWrap::GetLbItemText(hWnd, 2), IsFalse());

	// 指定したアイテムの表示文字列を取得（この機能はあまり重要でない）
	std::wstring s(std::size(expected), L'\0');
	EXPECT_THAT(ApiWrap::List_GetText(hWnd, 0, std::span{ std::data(s), std::size(expected) - 1 }), LB_ERRSPACE);
	EXPECT_THAT(ApiWrap::List_GetText(hWnd, 0, std::span{ std::data(s), std::size(expected) + 0 }), LB_ERRSPACE);
	EXPECT_THAT(ApiWrap::List_GetText(hWnd, 0, std::span{ std::data(s), std::size(expected) + 1 }), int(std::size(expected)));
	EXPECT_THAT(s, StrEq(expected));

	EXPECT_THAT(ApiWrap::List_GetText(hWnd, 2, std::span{ std::data(s), std::size(expected) + 1 }), LB_ERR);
}

/*!
 * コンボボックスを対象とするラッパーメソッドのテスト
 */
TEST(ApiWrap, ComboTest001) {
	const auto expected = L"0123456789abcdef"s;

	const auto hInstance = ::GetModuleHandleW(nullptr);
	const auto hWnd = ::CreateWindowExW(0, WC_COMBOBOX, L"", 0, 1, 1, 1, 1, nullptr, nullptr, hInstance, nullptr);

	WindowHolder windowHolder{ hWnd };

	// アイテムを追加
	ApiWrap::AddCbItems(hWnd, std::array{ expected, L""s });

	// アイテム数を取得
	EXPECT_THAT(ApiWrap::Combo_GetCount(hWnd), Eq(2));

	// 初期状態は未選択
	EXPECT_THAT(ApiWrap::Combo_GetCurSel(hWnd), Eq(CB_ERR));

	// プログラム的にアイテム選択する
	EXPECT_THAT(ApiWrap::Combo_SetCurSel(hWnd, 1), Eq(1));
	EXPECT_THAT(ApiWrap::Combo_GetCurSel(hWnd), Eq(1));

	// 指定したアイテムの表示文字列を取得（この機能はあまり重要でない）
	EXPECT_THAT(ApiWrap::GetCbItemText(hWnd, 0), StrEq(expected));
	EXPECT_THAT(ApiWrap::GetCbItemText(hWnd, 1), StrEq(L""));
	EXPECT_THAT(ApiWrap::GetCbItemText(hWnd, 2), IsFalse());

	// サイズ20の配列バッファを用意する
	StaticString<20> arrayBuffer{};

	// アイテムサイズに制限をかける
	ApiWrap::LimitCbText(hWnd, arrayBuffer);

	// 選択中アイテムのテキストを取得
	EXPECT_THAT(ApiWrap::GetWindowTextW(hWnd), StrEq(L""));

	// 制限を無視してテキストを変更（変更できてしまう仕様）
	ApiWrap::SetWindowTextW(hWnd, std::format(L"{:a<20}", L'a'));
	EXPECT_THAT(ApiWrap::GetWindowTextW(hWnd), StrEq(std::format(L"{:a<20}", L'a')));

	// アイテムを追加（追加できてしまう仕様）
	ApiWrap::AddCbItems(hWnd, std::array{ std::format(L"{:a<20}", L'a') });
	EXPECT_THAT(ApiWrap::GetCbItemText(hWnd, 2), StrEq(std::format(L"{:a<20}", L'a')));

	CNativeW cmemText;
	EXPECT_THAT(ApiWrap::Combo_GetLBText(hWnd, 0, cmemText), int(std::size(expected)));
	EXPECT_THAT(cmemText.GetStringPtr(), StrEq(expected));
}

/*!
 * ダイアログボックス項目を対象とするラッパーメソッドのテスト
 */
TEST(ApiWrap, CopiedControlTextKeepsItsOwnShortBufferAndExplicitBorrows)
{
	apiwrap::SGetTextResult copy;
	{
		const apiwrap::SGetTextResult first(std::wstring(L"abc"));
		copy = first;
		ASSERT_TRUE(copy);
		EXPECT_NE(first.c_str(), copy.c_str());
	}
	EXPECT_EQ(L"abc", copy.Text());
	const auto moved = std::move(copy);
	EXPECT_EQ(L"abc", moved.Text());
	WCHAR buffer[] = L"word";
	const auto borrowed = apiwrap::SGetTextResult::Borrow(buffer, 4);
	ASSERT_TRUE(borrowed);
	EXPECT_EQ(buffer, borrowed.c_str());
	EXPECT_FALSE(apiwrap::SGetTextResult::Borrow(buffer, 3));
	EXPECT_FALSE(apiwrap::SGetTextResult::Borrow(buffer, std::size(buffer)));
}

TEST(ApiWrap, DlgItemTest001) {
	const auto expected = L"0123456789abcdef"s;

	const auto hInstance = ::GetModuleHandleW(nullptr);
	const cxx::WindowMessage::Handle hWnd = nullptr;

	struct CDlgTest : public CDialog {
		CDlgTest() noexcept
			: CDialog(false, false)
		{
		}

		BOOL OnInitDialog() override {
			const auto hDlg = GetHwnd();
			OnFirstIdle(hDlg);

			::EndDialog(hDlg, IDCANCEL);

			return TRUE;
		}

		void OnFirstIdle(cxx::WindowMessage::Handle hDlg) const {
			// 検証用文字列
			constexpr auto& text = L"test item";

			// アイテムにテキストを設定しておく
			ApiWrap::SetDlgItemTextW(hDlg, IDC_COMBO_TEXT, text);
			ASSERT_TRUE(apiwrap::SetDlgItemTextW(hDlg, IDC_COMBO_TEXT, std::wstring_view(text, 4)));
			EXPECT_THAT(apiwrap::GetDlgItemTextW(hDlg, IDC_COMBO_TEXT), StrEq(L"test"));
			ASSERT_TRUE(apiwrap::SetDlgItemTextW(hDlg, IDC_COMBO_TEXT, text));

			// バッファサイズ指定せずに取得。正常に取得できる
			EXPECT_THAT(apiwrap::GetDlgItemTextW(hDlg, IDC_COMBO_TEXT), StrEq(text));

			// 適切なバッファに取得。正常に取得できる
			StaticString<std::size(text)> enoughBuffer{};
			EXPECT_THAT(apiwrap::GetDlgItemTextW(hDlg, IDC_COMBO_TEXT, enoughBuffer), IsTrue());
			EXPECT_THAT(enoughBuffer, StrEq(text));

			// 小さいバッファに取得。失敗する。
			StaticString<std::size(text) - 1> smallBuffer{};
			EXPECT_THAT(apiwrap::GetDlgItemTextW(hDlg, IDC_COMBO_TEXT, smallBuffer), IsFalse());

			// 存在しないIDを指定して取得。失敗する。
			EXPECT_THAT(apiwrap::GetDlgItemTextW(hDlg, IDC_COMBO_TEXT2), IsFalse());
			EXPECT_THAT(apiwrap::GetDlgItemTextW(hDlg, IDC_COMBO_TEXT2, enoughBuffer), IsFalse());

			EXPECT_THAT(ApiWrap::IsDlgButtonChecked(hDlg, IDC_CHK_REGULAREXP), IsFalse());
			EXPECT_THAT(IsDlgButtonCheckedBool(hDlg, IDC_CHK_REGULAREXP), IsFalse());

			ApiWrap::CheckDlgButton(hDlg, IDC_CHK_REGULAREXP, true);
			EXPECT_THAT(ApiWrap::IsDlgButtonChecked(hDlg, IDC_CHK_REGULAREXP), IsTrue());
			EXPECT_THAT(IsDlgButtonCheckedBool(hDlg, IDC_CHK_REGULAREXP), IsTrue());

			ApiWrap::CheckDlgButton(hDlg, IDC_CHK_REGULAREXP, false);
			EXPECT_THAT(ApiWrap::IsDlgButtonChecked(hDlg, IDC_CHK_REGULAREXP), IsFalse());
			EXPECT_THAT(IsDlgButtonCheckedBool(hDlg, IDC_CHK_REGULAREXP), IsFalse());

			CheckDlgButtonBool(hDlg, IDC_CHK_REGULAREXP, true);
			EXPECT_THAT(ApiWrap::IsDlgButtonChecked(hDlg, IDC_CHK_REGULAREXP), IsTrue());
			EXPECT_THAT(IsDlgButtonCheckedBool(hDlg, IDC_CHK_REGULAREXP), IsTrue());

			CheckDlgButtonBool(hDlg, IDC_CHK_REGULAREXP, false);
			EXPECT_THAT(ApiWrap::IsDlgButtonChecked(hDlg, IDC_CHK_REGULAREXP), IsFalse());
			EXPECT_THAT(IsDlgButtonCheckedBool(hDlg, IDC_CHK_REGULAREXP), IsFalse());

			EXPECT_THAT(apiwrap::IsDlgItemEnabled(hDlg, IDC_CHK_REGULAREXP), IsTrue());

			DlgItem_Enable(hDlg, IDC_CHK_REGULAREXP, false);
			EXPECT_THAT(apiwrap::IsDlgItemEnabled(hDlg, IDC_CHK_REGULAREXP), IsFalse());

			DlgItem_Enable(hDlg, IDC_CHK_REGULAREXP, true);
			EXPECT_THAT(apiwrap::IsDlgItemEnabled(hDlg, IDC_CHK_REGULAREXP), IsTrue());
			ApiWrap::EnableDlgItem(hDlg, IDC_CHK_REGULAREXP, false);
			EXPECT_FALSE(apiwrap::IsDlgItemEnabled(hDlg, IDC_CHK_REGULAREXP));
			ApiWrap::EnableDlgItem(hDlg, IDC_CHK_REGULAREXP);
			EXPECT_TRUE(apiwrap::IsDlgItemEnabled(hDlg, IDC_CHK_REGULAREXP));

			CTextWidthCalc calc{ hDlg, IDC_COMBO_TEXT };
			calc.Reset();

			EXPECT_THAT(DpiUnscaleX(DpiScaleX(31)), 31);
			EXPECT_THAT(DpiUnscaleY(DpiScaleY(31)), 31);

			// 呼ぶだけ
			RECT rc{ 1, 2, 3, 4 };
			DpiScaleRect(&rc);
			DpiUnscaleRect(&rc);
		}
	};

	CDlgTest cDlg{};
	cDlg.DoModal(hInstance, hWnd, IDD_FIND);
}

} // namespace window
