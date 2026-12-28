/*! @file */
//2007.09.28 kobake Common整理
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_COMMONSETTING_2CBDBC26_EA7F_466E_842F_AFB0D93207D2_H_
#define SAKURA_COMMONSETTING_2CBDBC26_EA7F_466E_842F_AFB0D93207D2_H_
#pragma once

#include "CKeyWordSetMgr.h"
#include "func/CKeyBind.h"
#include <algorithm>
#include <span>
#include <string_view>
#include "func/CFuncLookup.h" //MacroRec
#include "io/CFile.h" //EShareMode
#include "basis/SakuraBasis.h"

// Apr. 05, 2003 genta WindowCaption用領域（変換前）の長さ
static const int MAX_CAPTION_CONF_LEN = 256;

static const int MAX_DATETIMEFOREMAT_LEN	= 100;
static const int MAX_CUSTOM_MENU			=  25;
static const int MAX_CUSTOM_MENU_NAME_LEN	=  32;
static const int MAX_CUSTOM_MENU_ITEMS		=  48;
static const int MAX_TOOLBAR_BUTTON_ITEMS	= 512;	//ツールバーに登録可能なボタン最大数	
static const int MAX_TOOLBAR_ICON_X			=  32;	//アイコンBMPの桁数
static const int MAX_TOOLBAR_ICON_Y			=  15;	//アイコンBMPの段数
static const int MAX_TOOLBAR_ICON_COUNT		= MAX_TOOLBAR_ICON_X * MAX_TOOLBAR_ICON_Y; // =480
//Oct. 22, 2000 JEPRO アイコンの最大登録数を128個増やした(256→384)	
//2010/3/14 Uchi アイコンの最大登録数を32個増やした(384→416)
//2010/6/26 syat アイコンの最大登録数を15段に増やした(416→480)

// 旧版と違い、bool型使えるようにしてあります by kobake

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           全般                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_General
{
	//	Jul. 3, 2000 genta
	//	アクセス関数(簡易)
	//	intをビット単位に分割して使う
	//	下4bitをCaretTypeに当てておく(将来の予約で多めに取っておく)
	int		GetCaretType(void) const { return m_nCaretType & 0xf; }
	void	SetCaretType(const int f){ m_nCaretType &= ~0xf; m_nCaretType |= f & 0xf; }

	//カーソル
	int		m_nCaretType{};							//!< カーソルのタイプ 0=win 1=dos
	bool	m_bIsINSMode{};							//!< 挿入／上書きモード
	bool	m_bIsFreeCursorMode{};					//!< フリーカーソルモードか
	BOOL	m_bStopsBothEndsWhenSearchWord{};			//!< 単語単位で移動するときに、単語の両端で止まるか
	BOOL	m_bStopsBothEndsWhenSearchParagraph{};	//!< 段落単位で移動するときに、段落の両端で止まるか
	BOOL	m_bNoCaretMoveByActivation{};				//!< マウスクリックにてアクティベートされた時はカーソル位置を移動しない  2007.10.02 nasukoji (add by genta)

	//スクロール
	CLayoutInt		m_nRepeatedScrollLineNum{};		//!< キーリピート時のスクロール行数
	int		m_nRepeatedMoveCaretNum{};				//!< キーリピート時の左右移動数
	BOOL	m_nRepeatedScroll_Smooth{};				//!< キーリピート時のスクロールを滑らかにするか
	int		m_nPageScrollByWheel{};					//!< キー/マウスボタン + ホイールスクロールでページUP/DOWNする	// 2009.01.17 nasukoji
	int		m_nHorizontalScrollByWheel{};				//!< キー/マウスボタン + ホイールスクロールで横スクロールする	// 2009.01.17 nasukoji

	//タスクトレイ
	BOOL	m_bUseTaskTray{};					//!< タスクトレイのアイコンを使う
	BOOL	m_bStayTaskTray{};				//!< タスクトレイのアイコンを常駐
	WORD	m_wTrayMenuHotKeyCode{};			//!< タスクトレイ左クリックメニュー キー
	WORD	m_wTrayMenuHotKeyMods{};			//!< タスクトレイ左クリックメニュー キー

	//履歴
	int		m_nMRUArrNum_MAX{};				//!< ファイルの履歴MAX
	int		m_nOPENFOLDERArrNum_MAX{};		//!< フォルダーの履歴MAX

	//ノーカテゴリ
	BOOL	m_bCloseAllConfirm{};				//!< [すべて閉じる]で他に編集用のウィンドウがあれば確認する	// 2006.12.25 ryoji
	BOOL	m_bExitConfirm{};					//!< 終了時の確認をする

	//INI内設定のみ
	BOOL	m_bDispExitingDialog{};			//!< 終了ダイアログを表示する
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        ウィンドウ                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//	2004.05.13 Moca
//! ウィンドウサイズ・位置の制御方法
enum EWinSizeMode{
	WINSIZEMODE_DEF		= 0, //!< 指定なし
	WINSIZEMODE_SAVE	= 1, //!< 継承(保存)
	WINSIZEMODE_SET		= 2  //!< 直接指定(固定)
};

struct CommonSetting_Window
{
	//基本設定
	BOOL			m_bDispTOOLBAR{};				//!< 次回ウィンドウを開いたときツールバーを表示する
	BOOL			m_bDispSTATUSBAR{};			//!< 次回ウィンドウを開いたときステータスバーを表示する
	BOOL			m_bDispFUNCKEYWND{};			//!< 次回ウィンドウを開いたときファンクションキーを表示する
	bool			m_bDispMiniMap{};				//!< ミニマップを表示する
	BOOL			m_bMenuIcon{};				//!< メニューにアイコンを表示する (アイコン付きメニュー)
	BOOL			m_bScrollBarHorz{};			//!< 水平スクロールバーを使う
	BOOL			m_bUseCompatibleBMP{};		//!< 再作画用互換ビットマップを使う 2007.09.09 Moca
	BOOL			m_bDarkMode{};				//!< ダークモードを使う

	//位置と大きさの設定
	EWinSizeMode	m_eSaveWindowSize{};			//!< ウィンドウサイズ継承・固定 EWinSizeModeに順ずる 2004.05.13 Moca
	int				m_nWinSizeType{};				//!< 大きさの指定
	int				m_nWinSizeCX{};				//!< 直接指定 幅
	int				m_nWinSizeCY{};				//!< 直接指定 高さ
	EWinSizeMode	m_eSaveWindowPos{};			//!< ウィンドウ位置継承・固定 EWinSizeModeに順ずる 2004.05.13 Moca
	int				m_nWinPosX{};					//!< 直接指定 X座標
	int				m_nWinPosY{};					//!< 直接指定 Y座標

	//ファンクションキー
	int				m_nFUNCKEYWND_Place{};		//!< ファンクションキー表示位置／0:上 1:下
	int				m_nFUNCKEYWND_GroupNum{};		//!< 2002/11/04 Moca ファンクションキーのグループボタン数

	//ルーラー・行番号
	int				m_nRulerHeight{};				//!< ルーラー高さ
	int				m_nRulerBottomSpace{};		//!< ルーラーとテキストの隙間
	int				m_nLineNumRightSpace{};		//!< 行番号の右のスペース Sep. 18, 2002 genta

	//分割ウィンドウ
	BOOL			m_bSplitterWndHScroll{};		//!< 分割ウィンドウの水平スクロールの同期をとる 2001/06/20 asa-o
	BOOL			m_bSplitterWndVScroll{};		//!< 分割ウィンドウの垂直スクロールの同期をとる 2001/06/20 asa-o

	//タイトルバー
	WCHAR			m_szWindowCaptionActive  [MAX_CAPTION_CONF_LEN]{};	//!< タイトルバー(アクティブ時)
	WCHAR			m_szWindowCaptionInactive[MAX_CAPTION_CONF_LEN]{};	//!< タイトルバー(非アクティブ時)

	//INI内設定のみ
	int				m_nVertLineOffset{};			//!< 縦線の描画座標オフセット 2005.11.10 Moca

	//言語選択
	WCHAR			m_szLanguageDll[MAX_PATH]{};	//!< 言語DLLファイル名

	//ミニマップ
	int				m_nMiniMapFontSize{};
	int				m_nMiniMapQuality{};
	int				m_nMiniMapWidth{};
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         タブバー                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//! 閉じるボタン
enum EDispTabClose{
	DISPTABCLOSE_NO			= 0, //!< なし
	DISPTABCLOSE_ALLWAYS	= 1, //!< 常に表示
	DISPTABCLOSE_AUTO		= 2  //!< 自動表示
};

enum ETabPosition{
	TabPosition_Top,
	TabPosition_Bottom,
	TabPosition_Left,
	TabPosition_Right,
	TabPosition_None = -1,
};

struct CommonSetting_TabBar
{
	BOOL		m_bDispTabWnd{};					//!< タブウインドウ表示する	//@@@ 2003.05.31 MIK
	BOOL		m_bDispTabWndMultiWin{};			//!< タブをまとめない	//@@@ 2003.05.31 MIK
	BOOL		m_bTab_RetainEmptyWin{};			//!< 最後の文書が閉じられたとき(無題)を残す
	BOOL		m_bTab_CloseOneWin{};				//!< タブモードでもウィンドウの閉じるボタンで現在のファイルのみ閉じる
	BOOL		m_bNewWindow{};					//!< 外部から起動するときは新しいウインドウで開く
	bool		m_bTabMultiLine{};				//!< タブ多段
	ETabPosition	m_eTabPosition{};				//!<タブ位置

	wchar_t		m_szTabWndCaption[MAX_CAPTION_CONF_LEN]{};	//!< タブウインドウキャプション	//@@@ 2003.06.13 MIK
	BOOL		m_bSameTabWidth{};				//!< タブを等幅にする			//@@@ 2006.01.28 ryoji
	BOOL		m_bDispTabIcon{};					//!< タブにアイコンを表示する	//@@@ 2006.01.28 ryoji
	EDispTabClose	m_bDispTabClose{};			//!< タブに閉じるボタンを表示する	//@@@ 2012.04.14 syat
	BOOL		m_bSortTabList{};					//!< タブ一覧をソートする	//@@@ 2006.03.23 fon
	BOOL		m_bTab_ListFull{};				//!< タブ一覧をフルパス表示する	//@@@ 2007.02.28 ryoji

	BOOL		m_bChgWndByWheel{};				//!< マウスホイールでウィンドウ切り替え	//@@@ 2006.03.26 ryoji

	LOGFONT		m_lf;							//!< タブフォント // 2011.12.01 Moca
	INT			m_nPointSize{};					//!< フォントサイズ（1/10ポイント単位）
	int			m_nTabMaxWidth{};					//!< タブ幅の最大値
	int			m_nTabMinWidth{};					//!< タブ幅の最小値
	int			m_nTabMinWidthOnMulti{};			//!< タブ幅の最小値(タブ多段時)
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           編集                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//! ファイルダイアログの初期位置
enum EOpenDialogDir{
	OPENDIALOGDIR_CUR, //!< カレントフォルダー
	OPENDIALOGDIR_MRU, //!< 最近使ったフォルダー
	OPENDIALOGDIR_SEL, //!< 指定フォルダー
};

struct CommonSetting_Edit
{
	//コピー
	bool	m_bAddCRLFWhenCopy{};			//!< 折り返し行に改行を付けてコピー
	BOOL	m_bEnableNoSelectCopy{};		//!< 選択なしでコピーを可能にする 2007.11.18 ryoji
	BOOL	m_bCopyAndDisablSelection{};	//!< コピーしたら選択解除
	bool	m_bEnableLineModePaste{};		//!< ラインモード貼り付けを可能にする  2007.10.08 ryoji
	bool	m_bConvertEOLPaste{};			//!< 改行コードを変換して貼り付ける  2009.2.28 salarm

	//ドラッグ＆ドロップ
	BOOL	m_bUseOLE_DragDrop{};			//!< OLEによるドラッグ & ドロップを使う
	BOOL	m_bUseOLE_DropSource{};		//!< OLEによるドラッグ元にするか

	//上書きモード
	BOOL	m_bNotOverWriteCRLF{};		//!< 改行は上書きしない
	bool	m_bOverWriteFixMode{};		//!< 文字幅に合わせてスペースを詰める
	bool	m_bOverWriteBoxDelete{};		//!< 上書きモードでの矩形入力で選択範囲を削除する

	//クリッカブルURL
	BOOL	m_bSelectClickedURL{};		//!< URLがクリックされたら選択するか

	EOpenDialogDir	m_eOpenDialogDir{};	//!< ファイルダイアログの初期位置
	SFilePath	m_OpenDialogSelDir;		//!< 指定フォルダー

	bool	m_bEnableExtEol{};			//!< NEL,PS,LSを改行コードとして利用する
	bool	m_bBoxSelectLock{};			//!< (矩形選択)移動でロックする

	bool	m_bVistaStyleFileDialog{};	//!< Vistaスタイルのファイルダイアログ

	// (ダイアログ項目無し)
	BOOL	m_bAutoColumnPaste{};			//!< 矩形コピーのテキストは常に矩形貼り付け
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         ファイル                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_File
{
public:
	// カーソル位置を復元するかどうか  Oct. 27, 2000 genta
	bool	GetRestoreCurPosition() const		{ return m_bRestoreCurPosition; }
	void	SetRestoreCurPosition(bool i)		{ m_bRestoreCurPosition = i; }

	// ブックマークを復元するかどうか  2002.01.16 hor
	bool	GetRestoreBookmarks() const			{ return m_bRestoreBookmarks; }
	void	SetRestoreBookmarks(bool i)			{ m_bRestoreBookmarks = i; }

	// ファイル読み込み時にMIMEのdecodeを行うか  Nov. 12, 2000 genta
	bool	GetAutoMIMEdecode() const			{ return m_bAutoMIMEdecode; }
	void	SetAutoMIMEdecode(bool i)			{ m_bAutoMIMEdecode = i; }

	// 前回と文字コードが異なるときに問い合わせを行う  Oct. 03, 2004 genta
	bool	GetQueryIfCodeChange() const		{ return m_bQueryIfCodeChange; }
	void	SetQueryIfCodeChange(bool i)		{ m_bQueryIfCodeChange = i; }
	
	// 開こうとしたファイルが存在しないとき警告する  Oct. 09, 2004 genta
	bool	GetAlertIfFileNotExist() const		{ return m_bAlertIfFileNotExist; }
	void	SetAlertIfFileNotExist(bool i)		{ m_bAlertIfFileNotExist = i; }

public:
	//ファイルの排他制御
	EShareMode		m_nFileShareMode{};		//!< ファイルの排他制御モード
	bool			m_bCheckFileTimeStamp{};	//!< 更新の監視
	int 			m_nAutoloadDelay{};		//!< 自動読込時遅延
	bool			m_bUneditableIfUnwritable{};	//!< 上書き禁止検出時は編集禁止にする

	//ファイルの保存
	bool	m_bEnableUnmodifiedOverwrite{};	//!< 無変更でも上書きするか

	//「名前を付けて保存」でファイルの種類が[ユーザー指定]のときのファイル一覧表示
	//ファイル保存ダイアログのフィルタ設定	// 2006.11.16 ryoji
	bool	m_bNoFilterSaveNew{};				//!< 新規から保存時は全ファイル表示
	bool	m_bNoFilterSaveFile{};			//!< 新規以外から保存時は全ファイル表示

	//ファイルオープン
	bool	m_bDropFileAndClose{};			//!< ファイルをドロップしたときは閉じて開く
	int		m_nDropFileNumMax{};				//!< 一度にドロップ可能なファイル数
	bool	m_bRestoreCurPosition{};			//!< ファイルを開いたときカーソル位置を復元するか
	bool	m_bRestoreBookmarks{};			//!< ブックマークを復元するかどうか 2002.01.16 hor
	bool	m_bAutoMIMEdecode{};				//!< ファイル読み込み時にMIMEのdecodeを行うか
	bool	m_bQueryIfCodeChange{};			//!< 前回と文字コードが異なるときに問い合わせを行う Oct. 03, 2004 genta
	bool	m_bAlertIfFileNotExist{};			//!< 開こうとしたファイルが存在しないとき警告する Oct. 09, 2004 genta
	bool	m_bAlertIfLargeFile{};			//!< 開こうとしたファイルサイズが大きい場合に警告する
	int		m_nAlertFileSize{};				//!< 警告を始めるファイルサイズ(MB)
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                       バックアップ                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//	Aug. 15, 2000 genta
//! Backup Flags
enum EBackupOptionFlag{
	BKUP_YEAR		= 32,
	BKUP_MONTH		= 16,
	BKUP_DAY		= 8,
	BKUP_HOUR		= 4,
	BKUP_MIN		= 2,
	BKUP_SEC		= 1,

	//	Aug. 21, 2000 genta
	BKUP_AUTO		= 64,
};

struct CommonSetting_Backup
{
public:
	//	Aug. 15, 2000 genta
	//	Backup設定のアクセス関数
	int		GetBackupType(void) const			{ return m_nBackUpType; }
	void	SetBackupType(int n)				{ m_nBackUpType = n; }

	bool	GetBackupOpt(EBackupOptionFlag flag) const			{ return ( flag & m_nBackUpType_Opt1 ) == flag; }
	void	SetBackupOpt(EBackupOptionFlag flag, bool value)	{ m_nBackUpType_Opt1 = value ? ( flag | m_nBackUpType_Opt1) :  ((~flag) & m_nBackUpType_Opt1 ); }

	//	バックアップ数
	int		GetBackupCount(void) const			{ return m_nBackUpType_Opt2 & 0xffff; }
	void	SetBackupCount(int value)			{ m_nBackUpType_Opt2 = (m_nBackUpType_Opt2 & 0xffff0000) | ( value & 0xffff ); }

	//	バックアップの拡張子先頭文字(1文字)
	WCHAR	GetBackupExtChar(void) const		{ return (WCHAR)(( m_nBackUpType_Opt2 >> 16 ) & 0xff) ; }
	void	SetBackupExtChar(int value)			{ m_nBackUpType_Opt2 = (m_nBackUpType_Opt2 & 0xff00ffff) | (( value & 0xff ) << 16 ); }

	//	Aug. 21, 2000 genta
	//	自動Backup
	bool	IsAutoBackupEnabled(void) const		{ return GetBackupOpt( BKUP_AUTO ); }
	void	EnableAutoBackup(bool flag)			{ SetBackupOpt( BKUP_AUTO, flag ); }

	int		GetAutoBackupInterval(void) const	{ return m_nBackUpType_Opt3; }
	void	SetAutoBackupInterval(int i)		{ m_nBackUpType_Opt3 = i; }

	//	Backup詳細設定のアクセス関数
	int		GetBackupTypeAdv(void) const { return m_nBackUpType_Opt4; }
	void	SetBackupTypeAdv(int n){ m_nBackUpType_Opt4 = n; }

public:
	bool		m_bBackUp{};					//!< 保存時にバックアップを作成する
	bool		m_bBackUpDialog{};			//!< バックアップの作成前に確認
	bool		m_bBackUpFolder{};			//!< 指定フォルダーにバックアップを作成する
	bool		m_bBackUpFolderRM{};			//!< 指定フォルダーにバックアップを作成する(リムーバブルメディアのみ)
	SFilePath	m_szBackUpFolder;			//!< バックアップを作成するフォルダー
	int 		m_nBackUpType{};				//!< バックアップファイル名のタイプ 1=(.bak) 2=*_日付.*
	int 		m_nBackUpType_Opt1{};			//!< バックアップファイル名：オプション1
	int 		m_nBackUpType_Opt2{};			//!< バックアップファイル名：オプション2
	int 		m_nBackUpType_Opt3{};			//!< バックアップファイル名：オプション3
	int 		m_nBackUpType_Opt4{};			//!< バックアップファイル名：オプション4
	int 		m_nBackUpType_Opt5{};			//!< バックアップファイル名：オプション5
	int 		m_nBackUpType_Opt6{};			//!< バックアップファイル名：オプション6
	bool		m_bBackUpDustBox{};			//!< バックアップファイルをごみ箱に放り込む	//@@@ 2001.12.11 add MIK
	bool		m_bBackUpPathAdvanced{};		//!< バックアップ先フォルダーを詳細設定する 20051107 aroka
	SFilePath	m_szBackUpPathAdvanced;		//!< バックアップを作成するフォルダーの詳細設定 20051107 aroka
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           書式                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_Format
{
	//日付書式
	int			m_nDateFormatType{};							//!< 日付書式のタイプ
	WCHAR		m_szDateFormat[MAX_DATETIMEFOREMAT_LEN]{};	//!< 日付書式

	//時刻書式
	int			m_nTimeFormatType{};							//!< 時刻書式のタイプ
	WCHAR		m_szTimeFormat[MAX_DATETIMEFOREMAT_LEN]{};	//!< 時刻書式

	//見出し記号
	wchar_t		m_szMidashiKigou[256]{};						//!< 見出し記号

	//引用符
	wchar_t		m_szInyouKigou[32]{};							//!< 引用符
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           検索                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_Search
{
	int				m_nSearchKeySequence{};		//!< 検索シーケンス(未保存)
	SSearchOption	m_sSearchOption;			//!< 検索／置換  条件

	int				m_nReplaceKeySequence{};		//!< 置換後シーケンス(未保存)
	int				m_bConsecutiveAll{};			//!< 「すべて置換」は置換の繰返し	// 2007.01.16 ryoji
	int				m_bNOTIFYNOTFOUND{};			//!< 検索／置換  見つからないときメッセージを表示
	int				m_bSelectedArea{};			//!< 置換  選択範囲内置換

	int				m_bGrepSubFolder{};			//!< Grep: サブフォルダーも検索
	int				m_nGrepOutputLineType{};		//!< Grep: 行を出力/該当部分/否マッチ行 を出力
	int				m_nGrepOutputStyle{};			//!< Grep: 出力形式
	int				m_bGrepDefaultFolder{};		//!< Grep: フォルダーの初期値をカレントフォルダーにする
	ECodeType		m_nGrepCharSet{};				//!< Grep: 文字コードセット // 2002/09/20 Moca Add
	bool			m_bGrepOutputFileOnly{};		//!< Grep: ファイル毎最初のみ検索
	bool			m_bGrepOutputBaseFolder{};	//!< Grep: ベースフォルダー表示
	bool			m_bGrepSeparateFolder{};		//!< Grep: フォルダー毎に表示
	bool			m_bGrepBackup{};				//!< Grep: バックアップ作成

	BOOL			m_bCaretTextForSearch{};		//!< カーソル位置の文字列をデフォルトの検索文字列にする 2006.08.23 ryoji
	bool			m_bInheritKeyOtherView{};		//!< 次・前検索で他のビューの検索条件を引き継ぐ
	WCHAR			m_szRegexpLib[_MAX_PATH]{};	//!< 使用する正規表現DLL  2007.08.22 genta

	//Grep
	BOOL			m_bGrepExitConfirm{};			//!< Grepモードで保存確認するか
	BOOL			m_bGrepRealTimeView{};		//!< Grep結果のリアルタイム表示 2003.06.16 Moca

	BOOL			m_bGTJW_RETURN{};				//!< エンターキーでタグジャンプ
	BOOL			m_bGTJW_LDBLCLK{};			//!< ダブルクリックでタグジャンプ

	//検索・置換ダイアログ
	BOOL			m_bAutoCloseDlgFind{};		//!< 検索ダイアログを自動的に閉じる
	BOOL			m_bAutoCloseDlgReplace{};		//!< 置換 ダイアログを自動的に閉じる
	BOOL			m_bSearchAll{};				//!< 先頭（末尾）から再検索 2002.01.26 hor

	int				m_nTagJumpMode{};				//!< タグジャンプモード(0-3)
	int				m_nTagJumpModeKeyword{};		//!< タグジャンプモード(0-3)

	//INI内設定のみ
	BOOL			m_bUseCaretKeyWord{};			//!< キャレット位置の単語を辞書検索		// 2006.03.24 fon
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                       キー割り当て                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_KeyBind
{
	// キー割り当て
	int					m_nKeyNameArrNum{};			//!< キー割り当て表の有効データ数
	KEYDATA				m_pKeyNameArr[100+1]{};		//!< キー割り当て表 未割り当てキーコード用にダミーを追加
	BYTE				m_VKeyToKeyNameArr[VKEX_WHEEL_RIGHT + 1]{};	//!< キーコード→割り当て表インデックス // 2012.11.25 aroka
	[[nodiscard]] static constexpr bool IsKeyCode(int code) noexcept
	{
		return 0 <= code && code <= VKEX_WHEEL_RIGHT;
	}
};
// VKEX_WHEEL_RIGHT (266) uses one byte of the existing tail padding.
// Preserve the shared-memory stride and the location of the reverse index.
static_assert(sizeof(CommonSetting_KeyBind) == 9968);
static_assert(offsetof(CommonSetting_KeyBind, m_VKeyToKeyNameArr) == 9700);

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     カスタムメニュー                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_CustomMenu
{
	WCHAR			m_szCustMenuNameArr   [MAX_CUSTOM_MENU][MAX_CUSTOM_MENU_NAME_LEN + 1]{};
	int				m_nCustMenuItemNumArr [MAX_CUSTOM_MENU]{};
	EFunctionCode	m_nCustMenuItemFuncArr[MAX_CUSTOM_MENU][MAX_CUSTOM_MENU_ITEMS]{};
	KEYCODE			m_nCustMenuItemKeyArr [MAX_CUSTOM_MENU][MAX_CUSTOM_MENU_ITEMS]{};
	bool			m_bCustMenuPopupArr   [MAX_CUSTOM_MENU]{};
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        ツールバー                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_ToolBar
{
	int			m_nToolBarButtonNum;								//!< ツールバーボタンの数
	int			m_nToolBarButtonIdxArr[MAX_TOOLBAR_BUTTON_ITEMS];	//!< ツールバーボタン構造体
	int			m_bToolBarIsFlat;									//!< フラットツールバーにする／しない
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                      強調キーワード                         //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_SpecialKeyword
{
	// 強調キーワード設定
	CKeyWordSetMgr		m_CKeyWordSetMgr;					//!< 強調キーワード
	char				m_szKeyWordSetDir[MAX_PATH]{};		//!< 強調キーワードファイルのディレクトリ
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           支援                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_Helper
{
	//入力補完機能
	BOOL		m_bHokanKey_RETURN{};				//!< VK_RETURN	補完決定キーが有効/無効
	BOOL		m_bHokanKey_TAB{};				//!< VK_TAB		補完決定キーが有効/無効
	BOOL		m_bHokanKey_RIGHT{};				//!< VK_RIGHT	補完決定キーが有効/無効

	//外部ヘルプの設定
	WCHAR		m_szExtHelp[_MAX_PATH]{};			//!< 外部ヘルプ１

	//外部HTMLヘルプの設定
	WCHAR		m_szExtHtmlHelp[_MAX_PATH]{};		//!< 外部HTMLヘルプ
	bool		m_bHtmlHelpIsSingle{};			//!< HtmlHelpビューアはひとつ (ビューアを複数起動しない)

	//migemo設定
	WCHAR		m_szMigemoDll[_MAX_PATH]{};		//!< migemo dll
	WCHAR		m_szMigemoDict[_MAX_PATH]{};		//!< migemo dict

	//キーワードヘルプ
	LOGFONT		m_lf;							//!< キーワードヘルプのフォント情報		// ai 02/05/21 Add
	INT			m_nPointSize{};					//!< キーワードヘルプのフォントサイズ（1/10ポイント単位）	// 2009.10.01 ryoji
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          マクロ                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_Macro
{
	WCHAR			m_szKeyMacroFileName[MAX_PATH]{};	//!< キーボードマクロのファイル名
	MacroRec		m_MacroTable[MAX_CUSTMACRO]{};	//!< キー割り当て用マクロテーブル		Sep. 14, 2001 genta
	SFilePath		m_szMACROFOLDER;				//!< マクロ用フォルダー
	int				m_nMacroOnOpened{};				//!< オープン後自動実行マクロ番号	@@@ 2006.09.01 ryoji
	int				m_nMacroOnTypeChanged{};			//!< タイプ変更後自動実行マクロ番号	@@@ 2006.09.01 ryoji
	int				m_nMacroOnSave{};					//!< 保存前自動実行マクロ番号	@@@ 2006.09.01 ryoji
	int				m_nMacroCancelTimer{};			//!< マクロ停止ダイアログ表示待ち時間	@@@ 2011.08.04 syat
	SFilePath		m_szPythonDirectory;			//!< python3.dllファイルが存在するフォルダパス、将来的にvenvのディレクトリ指定にも対応する事
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                      ファイル名表示                         //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_FileName
{
	bool		m_bTransformShortPath{};											//!< ファイル名の省略表記
	int			m_nTransformShortMaxWidth{};										//!< ファイル名の省略表記の最大長
	int			m_nTransformFileNameArrNum{};										//!< ファイル名の簡易表示登録数
	WCHAR		m_szTransformFileNameFrom[MAX_TRANSFORM_FILENAME][_MAX_PATH]{};	//!< ファイル名の簡易表示変換前文字列
	WCHAR		m_szTransformFileNameTo[MAX_TRANSFORM_FILENAME][_MAX_PATH]{};		//!< ファイル名の簡易表示変換後文字列	//@@@ 2003.04.08 MIK
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                       アウトライン                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//! ドッキング配置
enum EDockSide{
	DOCKSIDE_FLOAT,				//!< フローティング
	DOCKSIDE_LEFT,				//!< 左ドッキング
	DOCKSIDE_TOP,				//!< 上ドッキング
	DOCKSIDE_RIGHT,				//!< 右ドッキング
	DOCKSIDE_BOTTOM,			//!< 下ドッキング
	DOCKSIDE_UNDOCKABLE = -1,	//!< ドッキング禁止
};

enum EFileTreeItemType{
	EFileTreeItemType_Grep,
	EFileTreeItemType_File,
	EFileTreeItemType_Folder
};

struct SFileTreeItem {
private:
	friend class CShareData_IO;
	EFileTreeItemType m_eFileTreeItemType;
	SFilePath	m_szTargetPath{};	//!< フォルダーorファイルパス
	StaticString<_MAX_PATH> m_szLabelName{}; //!< ラベル名(""のときはファイル名を使う)
	int  m_nDepth;	//!< 階層

	// GrepタイプTreeItem
	StaticString<_MAX_PATH>	m_szTargetFile{};	//!< ファイル一覧
	bool		m_bIgnoreHidden;		//!< 隠しファイルを除く
	bool		m_bIgnoreReadOnly;		//!< 読み取り専用ファイルを除く
	bool		m_bIgnoreSystem;		//!< システムファイルを除く

public:
	static constexpr int TextCapacity = SFilePath::BUFFER_COUNT;
	SFileTreeItem()
		: m_eFileTreeItemType(EFileTreeItemType_Grep)
		, m_nDepth(0)
		, m_bIgnoreHidden(true)
		, m_bIgnoreReadOnly(false)
		, m_bIgnoreSystem(false)
		{}

	static SFileTreeItem Folder(std::wstring_view label) noexcept
	{
		SFileTreeItem item;
		item.m_eFileTreeItemType = EFileTreeItemType_Folder;
		item.m_szLabelName = label;
		return item;
	}
	static SFileTreeItem File(std::wstring_view path, std::wstring_view label) noexcept
	{
		SFileTreeItem item;
		item.m_eFileTreeItemType = EFileTreeItemType_File;
		item.m_szTargetPath = path;
		item.m_szLabelName = label;
		return item;
	}
	static SFileTreeItem Grep(std::wstring_view path, std::wstring_view label, std::wstring_view pattern,
		bool ignoreHidden = true, bool ignoreReadOnly = false, bool ignoreSystem = false) noexcept
	{
		SFileTreeItem item;
		item.m_szTargetPath = path;
		item.m_szLabelName = label;
		item.m_szTargetFile = pattern;
		item.m_bIgnoreHidden = ignoreHidden;
		item.m_bIgnoreReadOnly = ignoreReadOnly;
		item.m_bIgnoreSystem = ignoreSystem;
		return item;
	}
	SFileTreeItem AtDepth(int depth) const
	{
		auto item = *this;
		item.m_nDepth = depth;
		return item;
	}
	bool ReplacePath(std::wstring_view path) noexcept
	{
		if (path.size() >= TextCapacity) return false;
		m_szTargetPath = path;
		return true;
	}
	EFileTreeItemType Type() const noexcept { return m_eFileTreeItemType; }
	const SFilePath& Target() const noexcept { return m_szTargetPath; }
	const auto& Label() const noexcept { return m_szLabelName; }
	const auto& Pattern() const noexcept { return m_szTargetFile; }
	int Depth() const noexcept { return m_nDepth; }
	bool IgnoreHidden() const noexcept { return m_bIgnoreHidden; }
	bool IgnoreReadOnly() const noexcept { return m_bIgnoreReadOnly; }
	bool IgnoreSystem() const noexcept { return m_bIgnoreSystem; }
};

struct SFileTree{
	// The serialized layout is fixed. Only the used prefix is part of the tree.
	static constexpr int MaxItems = 20;
	[[nodiscard]] bool UsesProject() const noexcept { return m_bProject; }
	[[nodiscard]] const SFilePath& ProjectIni() const noexcept { return m_szProjectIni; }
	[[nodiscard]] auto& Slots() const noexcept { return m_aItems; }
	[[nodiscard]] std::span<const SFileTreeItem> Items() const noexcept
	{
		return std::span(m_aItems).first(std::clamp(m_nItemCount, 0, MaxItems));
	}
	void ConfigureProject(bool enabled, const SFilePath& ini)
	{
		m_bProject = enabled;
		m_szProjectIni = ini;
	}
	[[nodiscard]] bool ReplaceItems(std::span<const SFileTreeItem> items)
	{
		if (items.size() > MaxItems) return false;
		std::copy(items.begin(), items.end(), m_aItems);
		m_nItemCount = static_cast<int>(items.size());
		return true;
	}
	void ResetItems();

private:
	friend class CShareData_IO;
	bool		m_bProject{};			//!< プロジェクトファイルモード
	SFilePath	m_szProjectIni;		//!< デフォルトiniパス
	int			m_nItemCount{};		//!< ファイルパス数
	SFileTreeItem	m_aItems[MaxItems];	//!< ツリーアイテム
};

struct CommonSetting_OutLine
{
	[[nodiscard]] auto RemembersFloatingWindow() const noexcept { return m_bRememberOutlineWindowPos; }
	[[nodiscard]] auto FloatingWidth() const noexcept { return m_widthOutlineWindow; }
	[[nodiscard]] auto FloatingHeight() const noexcept { return m_heightOutlineWindow; }
	[[nodiscard]] auto FloatingLeft() const noexcept { return m_xOutlineWindowPos; }
	[[nodiscard]] auto FloatingTop() const noexcept { return m_yOutlineWindowPos; }
	[[nodiscard]] auto DockProfile() const noexcept { return m_nOutlineDockSet; }
	[[nodiscard]] auto SyncsDocking() const noexcept { return m_bOutlineDockSync; }
	[[nodiscard]] auto DockVisible() const noexcept { return m_bOutlineDockDisp; }
	[[nodiscard]] auto DockSide() const noexcept { return m_eOutlineDockSide; }
	[[nodiscard]] auto DockLeftWidth() const noexcept { return m_cxOutlineDockLeft; }
	[[nodiscard]] auto DockTopHeight() const noexcept { return m_cyOutlineDockTop; }
	[[nodiscard]] auto DockRightWidth() const noexcept { return m_cxOutlineDockRight; }
	[[nodiscard]] auto DockBottomHeight() const noexcept { return m_cyOutlineDockBottom; }
	[[nodiscard]] auto DockedMode() const noexcept { return m_nDockOutline; }
	[[nodiscard]] auto AutoCloseOnJump() const noexcept { return m_bAutoCloseDlgFuncList; }
	[[nodiscard]] auto FocusOnJump() const noexcept { return m_bFunclistSetFocusOnJump; }
	[[nodiscard]] auto SkipBlankBookmarks() const noexcept { return m_bMarkUpBlankLineEnable; }
	[[nodiscard]] const auto& FileTree() const noexcept { return m_sFileTree; }
	[[nodiscard]] const auto& DefaultFileTreeIni() const noexcept { return m_sFileTreeDefIniName; }
	[[nodiscard]] SFileTree& EditFileTree() & noexcept { return m_sFileTree; }
	void InitializeDockAndList(int outlineMode)
	{
		// Floating bounds are restored separately and survive a dock reset.
		m_nOutlineDockSet = 0;
		m_bOutlineDockSync = TRUE;
		m_bOutlineDockDisp = FALSE;
		m_eOutlineDockSide = DOCKSIDE_FLOAT;
		m_cxOutlineDockLeft = m_cyOutlineDockTop = 0;
		m_cxOutlineDockRight = m_cyOutlineDockBottom = 0;
		m_nDockOutline = outlineMode;
		SetJumpOptions(FALSE, FALSE, FALSE);
		m_sFileTree.ResetItems();
		m_sFileTreeDefIniName = L"_sakurafiletree.ini";
	}
	void UsePerTypeDocking(bool perType) noexcept { m_nOutlineDockSet = perType ? 1 : 0; }
	void ToggleDockSync() noexcept { m_bOutlineDockSync = !m_bOutlineDockSync; }
	void SetDockedOutline(int mode) noexcept { m_nDockOutline = mode; }
	void RememberFloatingWindow(int enable) noexcept { m_bRememberOutlineWindowPos = enable; }
	void SaveFloatingBounds(int x, int y, int width, int height) noexcept
	{
		m_xOutlineWindowPos = x;
		m_yOutlineWindowPos = y;
		m_widthOutlineWindow = width;
		m_heightOutlineWindow = height;
	}
	void SetJumpOptions(BOOL autoClose, BOOL focus, BOOL skipBlank) noexcept
	{
		m_bAutoCloseDlgFuncList = autoClose;
		m_bFunclistSetFocusOnJump = focus;
		m_bMarkUpBlankLineEnable = skipBlank;
	}

private:
	friend class CShareData_IO;
	friend class OutlineDockEditor;
	// 20060201 aroka アウトライン/トピックリスト の位置とサイズを記憶
	int			m_bRememberOutlineWindowPos{};//!< アウトライン/トピックリスト の位置とサイズを記憶する
	int			m_widthOutlineWindow{};		//!< アウトライン/トピックリスト のサイズ(幅)
	int			m_heightOutlineWindow{};		//!< アウトライン/トピックリスト のサイズ(高さ)
	int			m_xOutlineWindowPos{};        //!< アウトライン/トピックリスト の位置(X座標)
	int			m_yOutlineWindowPos{};		//!< アウトライン/トピックリスト の位置(Y座標)

	int			m_nOutlineDockSet{};			//!< アウトライン解析のドッキング位置継承方法(0:共通設定, 1:タイプ別設定)
	BOOL		m_bOutlineDockSync{};			//!< アウトライン解析のドッキング位置を同期する
	BOOL		m_bOutlineDockDisp{};			//!< アウトライン解析表示の有無
	EDockSide	m_eOutlineDockSide{};			//!< アウトライン解析ドッキング配置
	int			m_cxOutlineDockLeft{};		//!< アウトラインの左ドッキング幅
	int			m_cyOutlineDockTop{};			//!< アウトラインの上ドッキング高
	int			m_cxOutlineDockRight{};		//!< アウトラインの右ドッキング幅
	int			m_cyOutlineDockBottom{};		//!< アウトラインの下ドッキング高
	int			m_nDockOutline{};				//!< アウトラインタイプ

	//IDD_FUNCLIST (ツール - アウトライン解析)
	BOOL		m_bAutoCloseDlgFuncList{};	//!< アウトラインダイアログを自動的に閉じる
	BOOL		m_bFunclistSetFocusOnJump{};	//!< フォーカスを移す 2002.02.08 hor
	BOOL		m_bMarkUpBlankLineEnable{};	//!< 空行を無視する 2002.02.08 aroka,hor

	SFileTree	m_sFileTree{};				//!< ファイルツリー設定
	SFilePath	m_sFileTreeDefIniName;		//!< ファイルツリー設定のデフォルトファイル名(GUIなし)
};

struct STypeConfig;

// Both the common and per-type profiles remember a separate extent for
// each side. Borrow a single profile for the entire docking operation.
class OutlineDockEditor final {
public:
	explicit OutlineDockEditor(STypeConfig& type) noexcept;
	explicit OutlineDockEditor(CommonSetting_OutLine& settings) noexcept;
	[[nodiscard]] BOOL Visible() const noexcept { return m_visible; }
	[[nodiscard]] EDockSide Side() const noexcept { return m_side; }
	[[nodiscard]] int Extent(EDockSide side) const noexcept;
	void Show(BOOL visible) noexcept { m_visible = visible; }
	void Place(BOOL visible, EDockSide side) noexcept { m_visible = visible; m_side = side; }
	void Resize(EDockSide side, int width, int height) noexcept;
	void CopyFrom(const OutlineDockEditor& source) noexcept;

private:
	BOOL& m_visible;
	EDockSide& m_side;
	int& m_left;
	int& m_top;
	int& m_right;
	int& m_bottom;
};

// Workbench state shared between editor processes. Workspace roots and terminal
// sessions intentionally remain per-editor runtime state.
enum EWorkbenchActiveTool {
	WORKBENCH_TOOL_EXPLORER = 0,
	WORKBENCH_TOOL_OUTLINE = 1,
	WORKBENCH_TOOL_TERMINAL = 2,
	WORKBENCH_TOOL_SCM = 3,
};

struct CommonSetting_Workbench
{
	BOOL	m_bLeftPanelVisible{};
	BOOL	m_bRightPanelVisible{};
	BOOL	m_bBottomPanelVisible{};
	int		m_nLeftPanelExtent96{};
	int		m_nRightPanelExtent96{};
	int		m_nBottomPanelExtent96{};
	EWorkbenchActiveTool m_eActiveTool{};
	BOOL	m_bOutlineMigrationComplete{};
	BOOL	m_bAuxiliaryBarVisible{};
	int		m_nAuxiliaryBarExtent96{};
};

// Migrate only the old Outline visibility/width. Consumers must reserve the
// workbench right panel rather than the legacy Outline docking rectangle.
inline int ConvertLegacyOutlinePixelsToExtent96(int pixels, unsigned int sourceDpi) noexcept
{
	if (pixels <= 0) {
		return pixels;
	}
	if (sourceDpi == 0) {
		sourceDpi = 96;
	}
	// Legacy Outline extents were persisted as physical pixels. Preserve their
	// physical size on the migration display while moving to 96-DPI units.
	return static_cast<int>((static_cast<long long>(pixels) * 96 + sourceDpi / 2) / sourceDpi);
}

inline bool MigrateOutlineToWorkbench(
	const CommonSetting_OutLine& outline,
	CommonSetting_Workbench& workbench,
	unsigned int sourceDpi = 96
) noexcept
{
	if (workbench.m_bOutlineMigrationComplete) {
		return false;
	}

	workbench.m_bRightPanelVisible = outline.DockVisible();
	if (outline.DockRightWidth() > 0) {
		workbench.m_nRightPanelExtent96 =
			ConvertLegacyOutlinePixelsToExtent96(outline.DockRightWidth(), sourceDpi);
	} else if (outline.FloatingWidth() > 0) {
		workbench.m_nRightPanelExtent96 =
			ConvertLegacyOutlinePixelsToExtent96(outline.FloatingWidth(), sourceDpi);
	}
	workbench.m_bOutlineMigrationComplete = TRUE;
	return true;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     ファイル内容比較                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_Compare
{
	//ファイル内容比較ダイアログ
	BOOL		m_bCompareAndTileHorz;		//!< 文書比較後、左右に並べて表示
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          ビュー                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_View
{
	//INI内設定のみ
	LOGFONT		m_lf;						//!< 現在のフォント情報
	BOOL		m_bFontIs_FIXED_PITCH{};		//!< 現在のフォントは固定幅フォントである
	INT			m_nPointSize{};				//!< フォントサイズ（1/10ポイント単位）	// 2009.10.01 ryoji
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          その他                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
struct CommonSetting_Others
{
	//INI内設定のみ
	RECT		m_rcOpenDialog;				//!< 「開く」ダイアログのサイズと位置
	RECT		m_rcCompareDialog;			//!< 「ファイル比較」ダイアログボックスのサイズと位置
	RECT		m_rcDiffDialog;				//!< 「DIFF差分表示」ダイアログボックスのサイズと位置
	RECT		m_rcFavoriteDialog;			//!< 「履歴とお気に入りの管理」ダイアログボックスのサイズと位置
	RECT		m_rcTagJumpDialog;			//!< 「ダイレクトタグジャンプ候補一覧」ダイアログボックスのサイズと位置
	RECT		m_rcWindowListDialog;		//!< 「ウィンドウ一覧」ダイアログボックスのサイズと位置

	bool		m_bIniReadOnly{};				//!< sakura.iniの読み取り専用
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          ステータスバー                     //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//	2008/6/21	Uchi
struct CommonSetting_Statusbar
{
	// 示文字コードの指定
	BOOL		m_bDispUniInSjis;				//!< SJISで文字コード値をUnicodeで表示する
	BOOL		m_bDispUniInJis;				//!< JISで文字コード値をUnicodeで表示する
	BOOL		m_bDispUniInEuc;				//!< EUCで文字コード値をUnicodeで表示する
	BOOL		m_bDispUtf8Codepoint;			//!< UTF-8をコードポイントで表示する
	BOOL		m_bDispSPCodepoint;				//!< サロゲートペアをコードポイントで表示する
	BOOL		m_bDispSelCountByByte;			//!< 選択文字数を文字単位ではなくバイト単位で表示する
	BOOL		m_bDispColByChar;				//!< 現在桁をルーラー単位ではなく文字単位で表示する
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        プラグイン                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//! プラグイン状態
enum EPluginState {
	PLS_NONE,			//!< プラグインテーブルに登録がない
	PLS_INSTALLED,		//!< 追加された
	PLS_UPDATED,		//!< 更新された
	PLS_STOPPED,		//!< 停止している
	PLS_LOADED,			//!< 読み込まれた
	PLS_DELETED			//!< 削除された
};

struct PluginRec
{
	WCHAR			m_szId[MAX_PLUGIN_ID]{};		//!< プラグインID
	WCHAR			m_szName[MAX_PLUGIN_NAME]{};	//!< プラグインフォルダー/設定ファイル名
	EPluginState	m_state{};					//!< プラグイン状態。設定ファイルに保存せずメモリ上のみ。
	int 			m_nCmdNum{};					//!< プラグイン コマンドの数	// 2010/7/3 Uchi
};

struct CommonSetting_Plugin
{
	BOOL			m_bEnablePlugin{};			//!< プラグインを使用するかどうか
	PluginRec		m_PluginTable[MAX_PLUGIN]{};	//!< プラグインテーブル
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        メインメニュー                       //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//! メインメニュー種類
enum EMainMenuType {
	T_NODE,			//!< Node
	T_LEAF,			//!< 機能コマンド
	T_SEPARATOR,	//!< 区切線
	T_SPECIAL,		//!< 特殊機能コマンド
}; 

class CMainMenu {
	friend class CShareData_IO; // 旧形式の不完全な行は読み込めたフィールドまで復元する。
	EMainMenuType	m_nType{};		//!< 種類
	EFunctionCode	m_nFunc{};		//!< Function
	WCHAR			m_sKey[2]{};		//!< アクセスキー
	WCHAR			m_sName[MAX_MAIN_MENU_NAME_LEN+1]{};	//!< 名前
	int 			m_nLevel{};		//!< レベル

public:
	// キーは1文字と終端。空の名前はコマンドのリソース名を使う。
	static CMainMenu Create(EMainMenuType type, EFunctionCode command, int level,
		WCHAR key = L'\0', std::wstring_view name = {}) noexcept
	{
		CMainMenu entry{};
		entry.m_nType = type;
		entry.m_nFunc = command;
		entry.m_nLevel = level;
		entry.m_sKey[0] = key;
		if (!name.empty()) {
			std::copy_n(name.data(), std::min<size_t>(name.size(), MAX_MAIN_MENU_NAME_LEN), entry.m_sName);
		}
		return entry;
	}
	EMainMenuType Type() const noexcept { return m_nType; }
	EFunctionCode Command() const noexcept { return m_nFunc; }
	int Level() const noexcept { return m_nLevel; }
	const WCHAR* Key() const noexcept { return m_sKey; }
	const WCHAR* Name() const noexcept { return m_sName; }
};

struct CommonSetting_MainMenu
{
	int				m_nVersion{};							//!< メインメニューバージョン
	int				m_nMenuTopIdx[MAX_MAINMENU_TOP]{};	//!< メインメニュートップレベル
	int 			m_nMainMenuNum{};						//!< メインメニューデータの数
	CMainMenu		m_cMainMenuTbl[MAX_MAINMENU];		//!< メインメニューデータ
	bool 			m_bMainMenuKeyParentheses{};			//!< アクセスキーを( )付で表示
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                                                             //
//                          まとめ                             //
//                                                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//! 共通設定
struct CommonSetting
{
	CommonSetting_General			m_sGeneral{};			//!< 全般
	CommonSetting_Window			m_sWindow{};			//!< ウィンドウ
	CommonSetting_TabBar			m_sTabBar{};			//!< タブバー
	CommonSetting_Edit				m_sEdit{};			//!< 編集
	CommonSetting_File				m_sFile{};			//!< ファイル
	CommonSetting_Backup			m_sBackup{};			//!< バックアップ
	CommonSetting_Format			m_sFormat{};			//!< 書式
	CommonSetting_Search			m_sSearch{};			//!< 検索
	CommonSetting_KeyBind			m_sKeyBind{};			//!< キー割り当て
	//
	CommonSetting_CustomMenu		m_sCustomMenu{};		//!< カスタムメニュー
	CommonSetting_ToolBar			m_sToolBar{};			//!< ツールバー
	CommonSetting_SpecialKeyword	m_sSpecialKeyword{};	//!< 強調キーワード
	CommonSetting_Helper			m_sHelper{};			//!< 支援
	CommonSetting_Macro				m_sMacro{};			//!< マクロ
	CommonSetting_FileName			m_sFileName{};		//!< ファイル名表示
	//
	CommonSetting_OutLine			m_sOutline{};			//!< アウトライン
	CommonSetting_Workbench		m_sWorkbench{};		//!< ワークベンチ（表示状態のみ）
	CommonSetting_Compare			m_sCompare{};			//!< ファイル内容比較
	CommonSetting_View				m_sView{};			//!< ビュー
	CommonSetting_Others			m_sOthers{};			//!< その他
	//
	CommonSetting_Statusbar			m_sStatusbar{};		//!< ステータスバー		// 2008/6/21 Uchi
	CommonSetting_Plugin			m_sPlugin{};			//!< プラグイン 2009/11/30 syat
	CommonSetting_MainMenu			m_sMainMenu{};		//!< メインメニュー		// 2010/5/15 Uchi
};
#endif /* SAKURA_COMMONSETTING_2CBDBC26_EA7F_466E_842F_AFB0D93207D2_H_ */
