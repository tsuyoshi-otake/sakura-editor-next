/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "window/EditorTestSuite.hpp"

#include "_main/CAppMode.h"

namespace window {

/*!
 * テストスイートの開始前に1回だけ呼ばれる関数
 */
/* static */ void EditorTestSuite::SetUpEditor()
{
	SetUpShareData();

	// CanBeMoveリージョンをテストケースに分割する。（すぐ対応できないのでコメント残し）

	// ドキュメントの初期化前に文字幅キャッシュの生成が必要
	SelectCharWidthCache(CWM_FONT_EDIT, CWM_CACHE_SHARE);
	// 共有メモリは直前の SetUpShareData() でこのフィクスチャが作ったものを使う。
	// プロセス全体の GetDllShareData() を経由しないことで、文字幅キャッシュの
	// 元になるフォントがこのフィクスチャの初期化結果であることを明示する。
	const DLLSHAREDATA* const pShareData = pcShareData->GetDllShareDataPtr();
	ASSERT_THAT(pShareData, NotNull());
	InitCharWidthCache(pShareData->CommonSettings().m_sView.m_lf);

#pragma region CanBeMove
	// ドキュメントがなくてもエラーにならない
	EXPECT_THAT(GetDocument(), IsNull());


#pragma endregion CanBeMove

	const auto hInst = G_AppInstance();

	auto* const app = CEditApp::getInstance();
	app->SetAppInstanceForTesting(hInst);

	//ヘルパ作成
	app->GetIcons().Create(hInst);

	// CEditViewをインスタンス化するにはドキュメントのインスタンスが必要
	pcEditDoc = app->AdoptDocumentForTesting(std::make_unique<CEditDoc>(app));

#pragma region CanBeMove
	// ドキュメントがあるので値を返す
	EXPECT_THAT(GetDocument(), pcEditDoc);

	// ドキュメントがあるのでエラーにならない
	EXPECT_EQ(pcEditDoc, app->GetDocument());

	// 編集ウインドウがなくてもエラーにならない
	EXPECT_THAT(GetEditWndPtr(), IsNull());

	// 編集ウインドウがないのでエラー
	EXPECT_EQ(pcEditDoc->FindEditorWindow(), nullptr);
	EXPECT_THROW((void)pcEditDoc->RequireEditorWindow(), std::domain_error);

#pragma endregion CanBeMove

	//IO管理
	pcLoadAgent = app->AdoptLoadAgentForTesting(std::make_unique<CLoadAgent>());
	pcSaveAgent = app->AdoptSaveAgentForTesting(std::make_unique<CSaveAgent>());
	pcVisualProgress = app->AdoptVisualProgressForTesting(std::make_unique<CVisualProgress>());

	//GREPモード管理
	pcGrepAgent = app->AdoptGrepAgentForTesting(std::make_unique<CGrepAgent>());

	//編集モード
	CAppMode::getInstance();	//ウィンドウよりも前にイベントを受け取るためにここでインスタンス作成

	// SMacroMgrを用意する
	pcSMacroMgr = app->AdoptMacroManagerForTesting(std::make_unique<CSMacroMgr>());

	//ドキュメントの作成
	pcEditDoc->Create();

	// CEditWndを用意する
	pcEditWnd = app->AdoptEditWindowForTesting(std::make_unique<CEditWnd>(*pcEditDoc));
	EXPECT_EQ(pcEditDoc, pcEditWnd->GetDocument());
	EXPECT_EQ(pcEditWnd, &pcEditWnd->GetActiveView().Frame());

#pragma region CanBeMove
	// 編集ウインドウがあるので値を返す
	EXPECT_THAT(GetEditWndPtr(), pcEditWnd);

	// 編集ウインドウがあるのでエラーにならない
	EXPECT_EQ(pcEditDoc->FindEditorWindow(), pcEditWnd);
	EXPECT_EQ(&pcEditDoc->RequireEditorWindow(), pcEditWnd);

#pragma endregion CanBeMove

	//MRU管理
	pcMruListener = app->AdoptMruListenerForTesting(std::make_unique<CMruListener>());

	//プロパティ管理
	pcPropertyManager = app->AdoptPropertyManagerForTesting(std::make_unique<CPropertyManager>());
	app->GetPropertyManager()->Create(
		pcEditWnd->GetHwnd(),
		&app->GetIcons(),
		&pcEditWnd->GetMenuDrawer()
	);
}

/*!
 * テストスイートの終了後に1回だけ呼ばれる関数
 */
/* static */ void EditorTestSuite::TearDownEditor()
{
	CEditApp::resetInstance();

	pcPropertyManager = nullptr;
	pcMruListener = nullptr;
	pcGrepAgent = nullptr;
	pcVisualProgress = nullptr;
	pcSaveAgent = nullptr;
	pcLoadAgent = nullptr;

	pcSMacroMgr = nullptr;

	pcEditWnd = nullptr;

	pcEditDoc = nullptr;

	TearDownShareData();
}

} // namespace window
