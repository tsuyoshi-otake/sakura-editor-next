/*! @file */
/*
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "dlg/CDlgOpenFile.h"
#include "dlg/ModalDialogCloser.hpp"
#include "env/DLLSHAREDATA.h"
#include <sakura/shareddata/SharedDataCapabilities.h>

#include "window/EditorTestSuite.hpp"

#include <array>
#include <fstream>
#include <utility>

namespace window {

/*!
 * @brief ファイルダイアログテストのパラメーター
 *
 * @param bVistaStyleFileDialog Vistaスタイルのファイルダイアログを使うかどうか
 *
 * @note 単独パラメーターなので、std::tuple<bool> でなく bool としている。
 */
using FileDialogTestParam = bool;

namespace {
class MockFileDialogConnection final {
public:
	MOCK_METHOD(HRESULT, Unadvise, (DWORD), (noexcept));
};
} // namespace

TEST(FileDialogSubscription, ReleasesOnceAndKeepsTheOriginalFailure)
{
	MockFileDialogConnection source;
	EXPECT_CALL(source, Unadvise(42u)).Times(1).WillOnce(::testing::Return(E_ACCESSDENIED));
	{
		dialog::FileDialogSubscription subscription(source, 42);
		EXPECT_EQ(E_ABORT, subscription.Complete(E_ABORT));
		EXPECT_EQ(E_UNEXPECTED, subscription.Complete(S_OK));
	}
	ASSERT_TRUE(::testing::Mock::VerifyAndClearExpectations(&source));

	EXPECT_CALL(source, Unadvise(42u)).Times(1).WillOnce(::testing::Return(E_ACCESSDENIED));
	{
		dialog::FileDialogSubscription subscription(source, 42);
		EXPECT_EQ(E_ACCESSDENIED, subscription.Complete(S_OK));
	}
	ASSERT_TRUE(::testing::Mock::VerifyAndClearExpectations(&source));

	EXPECT_CALL(source, Unadvise(42u)).Times(1).WillOnce(::testing::Return(E_ACCESSDENIED));
	struct SetupFailed {};
	EXPECT_THROW({
		dialog::FileDialogSubscription subscription(source, 42);
		throw SetupFailed{};
	}, SetupFailed);
	EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(&source));
}

/*!
 * ファイルダイアログテストのためのフィクスチャクラス
 *
 */
struct FileDialogTest : public ::testing::TestWithParam<FileDialogTestParam>, public window::EditorTestSuite, public window::UiaTestSuite {
	/*!
	 * テストスイートの開始前に1回だけ呼ばれる関数
	 */
	static void SetUpTestSuite()
	{
		SetUpUia();

		SetUpEditor();
	}

	/*!
	 * テストスイートの終了後に1回だけ呼ばれる関数
	 */
	static void TearDownTestSuite()
	{
		TearDownEditor();

		TearDownUia();
	}

	/*!
	 * テストが実行された直前に毎回呼ばれる関数
	 */
	void SetUp() override
	{
		// テスト設定を反映する
		auto& useItemDialog = pcEditWnd->GetShareData()->EditCommonSettings().m_sEdit.m_bVistaStyleFileDialog;
		m_previousStyle = std::exchange(useItemDialog, GetParam());
	}

	/*!
	 * テストが実行された直後に毎回呼ばれる関数
	 */
	void TearDown() override
	{
		// 設定を元に戻す
		pcEditWnd->GetShareData()->EditCommonSettings().m_sEdit.m_bVistaStyleFileDialog = m_previousStyle;
	}

private:
	bool m_previousStyle = false;
};

TEST_P(FileDialogTest, InvalidTypeCountsFailBeforeDisplayingOrPublishing)
{
	const auto shared = legacy::shareddata::OpenSharedDataCapabilities(*pcEditWnd->GetShareData());
	const auto count = shared.Settings().Snapshot().TypeCount();
	CDlgOpenFile picker;
	picker.Create(pcEditWnd->GetHwnd(), L"*.txt", L".");
	bool shown = false;
	dialog::ModalDialogCloser closer([&](auto window) {
		shown = true;
		dialog::ModalDialogCloser::CloseDialogByCancel(window);
	});
	SLoadInfo load;
	std::vector<std::wstring> files{ L"previous" };
	for (const int invalid : { -1, MAX_TYPES + 1 }) {
		shared.SettingsWriter().SetTypeCount(invalid);
		const auto accepted = picker.DoModalOpenDlg(&load, &files);
		shared.SettingsWriter().SetTypeCount(count);
		EXPECT_FALSE(accepted);
		EXPECT_FALSE(shown);
		EXPECT_EQ(std::vector<std::wstring>{ L"previous" }, files);
	}
}

TEST_P(FileDialogTest, InvalidBufferAndDestroyedParentDoNotOpenANativeDialog)
{
	CDlgOpenFile picker;
	picker.Create(pcEditWnd->GetHwnd(), L"*.txt", L"");
	// The CBT hook must observe just the picker, including unexpected
	// activation on invalid input. Create its test owner before the hook.
	CDialog owner;
	const auto window = owner.DoModeless(nullptr, pcEditWnd->GetHwnd(), IDD_GREP, SW_HIDE);
	ASSERT_NE(nullptr, window);
	bool activated = false;
	dialog::ModalDialogCloser closer([&](auto host) {
		activated = true;
		dialog::ModalDialogCloser::CloseDialogByCancel(host);
	});
	WCHAR shortPath[] = L"file";
	EXPECT_FALSE(picker.DoModal_GetOpenFileName(shortPath));
	EXPECT_FALSE(picker.DoModal_GetSaveFileName(shortPath));
	EXPECT_STREQ(L"file", shortPath);
	std::array<WCHAR, _MAX_PATH> path;
	path.fill(L'x');
	EXPECT_FALSE(picker.DoModal_GetOpenFileName(path));
	EXPECT_FALSE(picker.DoModal_GetSaveFileName(path));
	EXPECT_EQ(L'x', path.back());

	picker.Create(window, L"*.txt", L"");
	owner.CloseDialog(0);
	ASSERT_FALSE(::IsWindow(window));
	path.front() = L'\0';
	EXPECT_FALSE(picker.DoModal_GetOpenFileName(path));
	EXPECT_FALSE(picker.DoModal_GetSaveFileName(path));
	EXPECT_FALSE(activated);
}

TEST_P(FileDialogTest, RecreatingDuringActivationKeepsTheCurrentDialogAlive)
{
	CDlgOpenFile picker;
	const auto prepare = [&] {
		const std::wstring file = GetExeFileName().wstring();
		const std::wstring folder = GetExeFileName().parent_path().wstring();
		picker.Create(pcEditWnd->GetHwnd(), L"*.txt",
			file.c_str(), { file.c_str() }, { folder.c_str() });
	};
	prepare();
	SLoadInfo load;
	std::vector<std::wstring> files;
	bool replaced = false;
	bool activated = false;
	dialog::ModalDialogCloser closer([&](auto window) {
		activated = true;
		if (!replaced) {
			replaced = true;
			prepare();
		}
		dialog::ModalDialogCloser::CloseDialogByCancel(window);
	});
	EXPECT_FALSE(picker.DoModalOpenDlg(&load, &files));
	EXPECT_TRUE(replaced);
	EXPECT_TRUE(files.empty());
	activated = false;
	EXPECT_FALSE(picker.DoModalOpenDlg(&load, &files));
	EXPECT_TRUE(activated);
	EXPECT_TRUE(files.empty());
}

TEST_P(FileDialogTest, Create001)
{
	// 落ちたり例外にならないこと
	CDlgOpenFile cDlgOpenFile;
	cDlgOpenFile.Create(
		nullptr,
		L"*.txt",
		L"C:\\Windows",
		std::vector<LPCWSTR>(),
		std::vector<LPCWSTR>()
	);
}

TEST_P(FileDialogTest, Create002_LongFilter)
{
	// 落ちたり例外にならないこと
	CDlgOpenFile cDlgOpenFile;
	cDlgOpenFile.Create(
		nullptr,
		L".extension_250_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_LONG",
		L"C:\\Windows",
		std::vector<LPCWSTR>(),
		std::vector<LPCWSTR>()
	);
}

TEST_P(FileDialogTest, Create003_ManyFiltersy)
{
	// 落ちたり例外にならないこと
	CDlgOpenFile cDlgOpenFile;
	cDlgOpenFile.Create(
		nullptr,
		L"*.extension_50_0_long_long_long_long_long_long_LONG;*.extension_50_1_long_long_long_long_long_long_LONG;*.extension_50_2_long_long_long_long_long_long_LONG;*.extension_50_3_long_long_long_long_long_long_LONG;*.extension_50_4_long_long_long_long_long_long_LONG;*.extension_50_5_long_long_long_long_long_long_LONG;*.extension_50_6_long_long_long_long_long_long_LONG;*.extension_50_7_long_long_long_long_long_long_LONG;*.extension_50_8_long_long_long_long_long_long_LONG;*.extension_50_9_long_long_long_long_long_long_LONG",
		L"C:\\Windows",
		std::vector<LPCWSTR>(),
		std::vector<LPCWSTR>()
	);
}

/*!
 * ファイルを開くダイアログの表示テスト
 */
TEST_P(FileDialogTest, DoModalOpenDlg101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	// コマンドコードで、無理矢理動かす
	const auto hWnd = pcEditWnd->GetHwnd();
	FORWARD_WM_COMMAND(hWnd, F_FILEOPEN, nullptr, 0, pcEditWnd->DispatchEvent);
}

/*!
 * 名前を付けて保存ダイアログの表示テスト
 */
TEST_P(FileDialogTest, DoModalSaveDlg101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	// コマンドコードで、無理矢理動かす
	const auto hWnd = pcEditWnd->GetHwnd();
	FORWARD_WM_COMMAND(hWnd, F_FILESAVEAS_DIALOG, nullptr, 0, pcEditWnd->DispatchEvent);
}

/*!
 * ファイルを開くダイアログの表示テスト
 */
TEST_P(FileDialogTest, GetOpenFileName101)
{
	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	// コマンドコードで、無理矢理動かす
	const auto hWnd = pcEditWnd->GetHwnd();
	FORWARD_WM_COMMAND(hWnd, F_LOADKEYMACRO, nullptr, 0, pcEditWnd->DispatchEvent);
}

/*!
 * 名前を付けて保存ダイアログの表示テスト
 */
TEST_P(FileDialogTest, GetSaveFileName101)
{
	// 保存先のパスを作る
	const auto path = GetExeFileName().replace_filename(L"test-save-file.txt");

	// 上書き確認メッセージが出ないように、事前にパスを削除しておく
	std::error_code ec;
	std::filesystem::remove(path, ec);

	// キーマクロ保存が使えるようにダミーマクロを登録する
	const std::array<cxx::WindowMessage::Long, 4> parameters{};
	ASSERT_TRUE(pcSMacroMgr->Append(STAND_KEYMACRO, F_CHGMOD_INS, parameters.data(), &pcEditWnd->GetActiveView()));
	ASSERT_TRUE(pcSMacroMgr->IsSaveOk());

	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	// コマンドコードで、無理矢理動かす
	const auto hWnd = pcEditWnd->GetHwnd();
	FORWARD_WM_COMMAND(hWnd, F_SAVEKEYMACRO, nullptr, 0, pcEditWnd->DispatchEvent);

	// 保存したファイルを削除する
	std::filesystem::remove(path, ec);
}

/*!
 * @brief パラメータテストをインスタンス化する
 *  Vistaスタイル有効／無効の2パターンで実体化させる
 */
INSTANTIATE_TEST_SUITE_P(FileDialog
	, FileDialogTest
	, ::testing::Values(
		true,
		false
	)
);

//! ファイル選択テストのためのフィクスチャクラス
struct SelectFileTest : public ::testing::Test, public window::EditorTestSuite, public window::UiaTestSuite {
	static constexpr auto& text = L"test.ini";
	static inline auto path = GetExeFileName().replace_filename(text);

	static inline std::unique_ptr<CDialog> pcDlg = nullptr;

	/*!
	 * テストスイートの開始前に1回だけ呼ばれる関数
	 */
	static void SetUpTestSuite()
	{
		SetUpUia();

		SetUpEditor();

		// ファイルが存在しない、のメッセージが出ないようにファイルを作る
		std::ofstream ofs{ path };
		ofs.close();

		constexpr HINSTANCE unusedArg1 = nullptr;
		const auto hWnd = pcEditWnd->GetHwnd();

		// テスト用ダミーダイアログを作る
		pcDlg = std::make_unique<CDialog>();
		const auto hWndDlg = pcDlg->DoModeless(unusedArg1, hWnd, IDD_GREP, SW_SHOW);
		EXPECT_THAT(hWndDlg, NotNull());

		// ファイルパスを入力する項目のハンドルを取得する
		const auto hWndFolder = ::GetDlgItem(hWndDlg, IDC_COMBO_FOLDER);
		EXPECT_THAT(hWndFolder, NotNull());

		// ファイルパスの初期値に相対パスを入れる
		apiwrap::SetDlgItemTextW(hWndDlg, IDC_COMBO_FOLDER, text);
	}

	/*!
	 * テストスイートの終了後に1回だけ呼ばれる関数
	 */
	static void TearDownTestSuite()
	{
		// テスト用ダミーダイアログを閉じる
		pcDlg->CloseDialog(0);
		pcDlg.reset();

		// 作成したファイルを削除する
		std::error_code ec;
		std::filesystem::remove(path, ec);

		TearDownEditor();

		TearDownUia();
	}
};

TEST_F(SelectFileTest, RejectsAnUnrelatedControlBeforeDisplaying)
{
	bool activated = false;
	dialog::ModalDialogCloser closer([&](auto host) {
		activated = true;
		dialog::ModalDialogCloser::CloseDialogByCancel(host);
	});
	const auto host = pcDlg->GetHwnd();
	EXPECT_FALSE(CDlgOpenFile::SelectFile(host, nullptr, L"*.ini", false));
	EXPECT_FALSE(CDlgOpenFile::SelectFile(host, pcEditWnd->GetHwnd(), L"*.ini", false));
	EXPECT_FALSE(activated);
}

/*!
 * ファイル選択のテスト
 */
TEST_F(SelectFileTest, SelectFile001)
{
	const auto hWndDlg = pcDlg->GetHwnd();
	const auto hWndFolder = ::GetDlgItem(hWndDlg, IDC_COMBO_FOLDER);
	constexpr bool resolvePath = true;	// パス解決する場合のテスト

	auto t = StartEnterOpenFileName(path);

	EXPECT_THAT(CDlgOpenFile::SelectFile(hWndDlg, hWndFolder, L"*.ini", resolvePath, EFITER_NONE), IsTrue());

	const auto ret = apiwrap::GetDlgItemTextW(hWndDlg, IDC_COMBO_FOLDER);
	EXPECT_THAT(ret.c_str(), StrEq(text));	// 相対パスが設定される
}


/*!
 * ファイル選択のテスト
 */
TEST_F(SelectFileTest, SelectFile002)
{
	const auto hWndDlg = pcDlg->GetHwnd();
	const auto hWndFolder = ::GetDlgItem(hWndDlg, IDC_COMBO_FOLDER);
	constexpr bool resolvePath = false;	// パス解決しない場合のテスト

	auto t = StartEnterOpenFileName(path);

	EXPECT_THAT(CDlgOpenFile::SelectFile(hWndDlg, hWndFolder, L"*.ini", resolvePath, EFITER_NONE), IsTrue());

	const auto ret = apiwrap::GetDlgItemTextW(hWndDlg, IDC_COMBO_FOLDER);
	EXPECT_THAT(ret.c_str(), StrEq(path.c_str()));	// 絶対パスが設定される
}

/*!
 * ファイル選択のテスト
 */
TEST_F(SelectFileTest, SelectFile101)
{
	const auto hWndDlg = pcDlg->GetHwnd();
	const auto hWndFolder = ::GetDlgItem(hWndDlg, IDC_COMBO_FOLDER);
	constexpr bool resolvePath = true;

	// 表示されたモーダルダイアログをキャンセルボタンで閉じるようにする
	dialog::ModalDialogCloser closer;

	EXPECT_THAT(CDlgOpenFile::SelectFile(hWndDlg, hWndFolder, L"*.ini", resolvePath, EFITER_NONE), IsFalse());
}

} // namespace window
