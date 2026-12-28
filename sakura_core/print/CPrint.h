/*!	@file
	@brief 印刷関連

	@author Norio Nakatani
	@date 1998/06/09 新規作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2003, かろと
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CPRINT_CB147282_3673_4A39_9B0A_C5C323C39C56_H_
#define SAKURA_CPRINT_CB147282_3673_4A39_9B0A_C5C323C39C56_H_
#pragma once
#include <iterator>
#include <span>
#include <string_view>
#include <type_traits>

#include <WinSpool.h>
#include <CommDlg.h> // PRINTDLG
#include "basis/primitive.h"

struct MYDEVMODE {
private:
	friend class CPrint;
	friend class CShareData_IO;
	friend struct PRINTSETTING;

	BOOL	m_bPrinterNotFound{};	/* プリンターがなかったフラグ */
	WCHAR	m_szPrinterDriverName[_MAX_PATH + 1]{};	// プリンタードライバー名
	WCHAR	m_szPrinterDeviceName[_MAX_PATH + 1]{};	// プリンターデバイス名
	WCHAR	m_szPrinterOutputName[_MAX_PATH + 1]{};	// プリンターポート名
	DWORD	dmFields{};
	short	dmOrientation{};
	short	dmPaperSize{};
	short	dmPaperLength{};
	short	dmPaperWidth{};

	static constexpr DWORD PaperFields = DM_ORIENTATION | DM_PAPERSIZE | DM_PAPERLENGTH | DM_PAPERWIDTH;
public:
	//! Offsets in a DEVNAMES block count WCHARs from the start of the block.
	//! Commit all three names together, or preserve the prior device on failure.
	[[nodiscard]] bool CaptureNames(std::span<const WCHAR> packed) noexcept;
	[[nodiscard]] const auto& DeviceName() const noexcept { return m_szPrinterDeviceName; }
	[[nodiscard]] short PaperSize() const noexcept { return dmPaperSize; }
	[[nodiscard]] short Orientation() const noexcept { return dmOrientation; }

	// Only a driver knows which fields it supports. Preserve the dimensions
	// even if absent from its mask, but never mark them valid on its behalf.
	void CapturePaper(const DEVMODE& mode) noexcept
	{
		dmFields = mode.dmFields & PaperFields;
		dmOrientation = mode.dmOrientation;
		dmPaperSize = mode.dmPaperSize;
		dmPaperLength = mode.dmPaperLength;
		dmPaperWidth = mode.dmPaperWidth;
	}
	void ApplyPaper(DEVMODE& mode) const noexcept
	{
		mode.dmOrientation = dmOrientation;
		mode.dmPaperSize = dmPaperSize;
		mode.dmPaperLength = dmPaperLength;
		mode.dmPaperWidth = dmPaperWidth;
	}
	void UsePreviewPaper(short width, short height) noexcept
	{
		dmPaperSize = DMPAPER_A4;
		dmOrientation = DMORIENT_PORTRAIT;
		dmPaperLength = height;
		dmPaperWidth = width;
		dmFields |= PaperFields;
	}

	//! 等価比較演算子
	bool operator == (const MYDEVMODE& rhs) const noexcept {
		if (this == &rhs) return true;
		return m_bPrinterNotFound == rhs.m_bPrinterNotFound
			&& 0 == wcsncmp(m_szPrinterDriverName, rhs.m_szPrinterDriverName, int(std::size(m_szPrinterDriverName)))
			&& 0 == wcsncmp(m_szPrinterDeviceName, rhs.m_szPrinterDeviceName, int(std::size(m_szPrinterDeviceName)))
			&& 0 == wcsncmp(m_szPrinterOutputName, rhs.m_szPrinterOutputName, int(std::size(m_szPrinterOutputName)))
			&& dmFields == rhs.dmFields
			&& dmOrientation == rhs.dmOrientation
			&& dmPaperSize == rhs.dmPaperSize
			&& dmPaperLength == rhs.dmPaperLength
			&& dmPaperWidth == rhs.dmPaperWidth
			;
	}
	//! 否定の等価比較演算子
	bool operator != (const MYDEVMODE& rhs) const noexcept {
		return !(*this == rhs);
	}
};

static_assert(std::is_standard_layout_v<MYDEVMODE> && std::is_trivially_copyable_v<MYDEVMODE>);

// 2006.08.14 Moca 用紙情報の統合 PAPER_INFO新設
//! 用紙情報
struct PAPER_INFO {
	const int				m_nId;			//!< 用紙ID
	const short			m_nAllWidth;	//!< 幅 (0.1mm単位)
	const short			m_nAllHeight;	//!< 高さ (0.1mm単位)
	const WCHAR* const	m_pszName;		//!< 用紙名称
};

//! 印刷設定
#define POS_LEFT	0
#define POS_CENTER	1
#define POS_RIGHT	2
#define HEADER_MAX	100
#define FOOTER_MAX	HEADER_MAX
//! Keep all stored fields together in their original order. The INI codec
//! reads legacy keys, the dialog edits a private copy, and CPrint initializes
//! defaults. The preview owns the driver round trip, including cancellation.
struct PRINTSETTING {
private:
	friend class CPrint;
	friend class CShareData_IO;
	friend class CDlgPrintSetting;
	friend class CPrintPreview;

	WCHAR			m_szPrintSettingName[32 + 1]{};		/*!< 印刷設定の名前 */
	WCHAR			m_szPrintFontFaceHan[LF_FACESIZE]{};	/*!< 印刷フォント */
	WCHAR			m_szPrintFontFaceZen[LF_FACESIZE]{};	/*!< 印刷フォント */
	int				m_nPrintFontWidth{};					/*!< 印刷フォント幅(1/10mm単位単位) */
	int				m_nPrintFontHeight{};					/*!< 印刷フォント高さ(1/10mm単位単位) */
	int				m_nPrintDansuu{};						/*!< 段組の段数 */
	int				m_nPrintDanSpace{};					/*!< 段と段の隙間(1/10mm単位) */
	int				m_nPrintLineSpacing{};				/*!< 印刷フォント行間 文字の高さに対する割合(%) */
	int				m_nPrintMarginTY{};					/*!< 印刷用紙マージン 上(mm単位) */
	int				m_nPrintMarginBY{};					/*!< 印刷用紙マージン 下(mm単位) */
	int				m_nPrintMarginLX{};					/*!< 印刷用紙マージン 左(mm単位) */
	int				m_nPrintMarginRX{};					/*!< 印刷用紙マージン 右(mm単位) */
	short			m_nPrintPaperOrientation{};			/*!< 用紙方向 DMORIENT_PORTRAIT (1) または DMORIENT_LANDSCAPE (2) */
	short			m_nPrintPaperSize{};					/*!< 用紙サイズ */
	bool			m_bColorPrint{};						//!< カラー印刷			// 2013/4/26 Uchi
	bool			m_bPrintWordWrap{};					//!< 英文ワードラップする
	bool			m_bPrintKinsokuHead{};				//!< 行頭禁則する		//@@@ 2002.04.09 MIK
	bool			m_bPrintKinsokuTail{};				//!< 行末禁則する		//@@@ 2002.04.09 MIK
	bool			m_bPrintKinsokuRet{};					//!< 改行文字のぶら下げ	//@@@ 2002.04.13 MIK
	bool			m_bPrintKinsokuKuto{};				//!< 句読点のぶらさげ	//@@@ 2002.04.17 MIK
	bool			m_bPrintLineNumber{};					/*!< 行番号を印刷する */

	MYDEVMODE		m_mdmDevMode{};						/*!< プリンター設定 DEVMODE用 */
	BOOL			m_bHeaderUse[3]{};					/* ヘッダーが使われているか？	*/
	EDIT_CHAR		m_szHeaderForm[3][HEADER_MAX]{};		/* 0:左寄せヘッダー。1:中央寄せヘッダー。2:右寄せヘッダー。*/
	BOOL			m_bFooterUse[3]{};					/* フッターが使われているか？	*/
	EDIT_CHAR		m_szFooterForm[3][FOOTER_MAX]{};		/* 0:左寄せフッター。1:中央寄せフッター。2:右寄せフッター。*/

	// ヘッダー/フッターのフォント(lfFaceNameが設定されていなければ半角/全角フォントを使用)
	LOGFONT			m_lfHeader{};							// ヘッダーフォント用LOGFONT構造体
	int 			m_nHeaderPointSize{};					// ヘッダーフォントポイントサイズ
	LOGFONT			m_lfFooter{};							// フッターフォント用LOGFONT構造体
	int 			m_nFooterPointSize{};					// フッターフォントポイントサイズ

	//! Select a named paper at the driver boundary. Its dimensions must be
	//! resolved again when either the size or the orientation changes.
	void PreparePaper() noexcept
	{
		m_mdmDevMode.dmPaperSize = m_nPrintPaperSize;
		m_mdmDevMode.dmOrientation = PaperOrientation();
		m_mdmDevMode.dmFields |= DM_ORIENTATION | DM_PAPERSIZE;
		m_mdmDevMode.dmFields &= ~(DM_PAPERLENGTH | DM_PAPERWIDTH);
	}

	void AcceptDriverPaper() noexcept
	{
		m_nPrintPaperSize = m_mdmDevMode.dmPaperSize;
		m_nPrintPaperOrientation = m_mdmDevMode.dmOrientation;
	}

public:
	//! Preserve a valid shared name if an editor supplies an unrepresentable value.
	[[nodiscard]] bool Rename(std::wstring_view value) noexcept
	{
		if (value.size() >= std::size(m_szPrintSettingName)
			|| value.find(L'\0') != std::wstring_view::npos) return false;
		if (!value.empty()) std::char_traits<WCHAR>::move(m_szPrintSettingName, value.data(), value.size());
		m_szPrintSettingName[value.size()] = L'\0';
		return true;
	}

	[[nodiscard]] const auto& Name() const noexcept { return m_szPrintSettingName; }
	[[nodiscard]] const auto& HalfWidthFont() const noexcept { return m_szPrintFontFaceHan; }
	[[nodiscard]] const auto& FullWidthFont() const noexcept { return m_szPrintFontFaceZen; }
	[[nodiscard]] int FontWidth() const noexcept { return m_nPrintFontWidth; }
	[[nodiscard]] int FontHeight() const noexcept { return m_nPrintFontHeight; }
	[[nodiscard]] int Columns() const noexcept { return m_nPrintDansuu; }
	[[nodiscard]] int ColumnGap() const noexcept { return m_nPrintDanSpace; }
	[[nodiscard]] int LineSpacing() const noexcept { return m_nPrintLineSpacing; }
	[[nodiscard]] int TopMargin() const noexcept { return m_nPrintMarginTY; }
	[[nodiscard]] int BottomMargin() const noexcept { return m_nPrintMarginBY; }
	[[nodiscard]] int LeftMargin() const noexcept { return m_nPrintMarginLX; }
	[[nodiscard]] int RightMargin() const noexcept { return m_nPrintMarginRX; }
	[[nodiscard]] short PaperOrientation() const noexcept { return m_nPrintPaperOrientation; }
	[[nodiscard]] short PaperSize() const noexcept { return m_nPrintPaperSize; }
	[[nodiscard]] bool UseColor() const noexcept { return m_bColorPrint; }
	[[nodiscard]] bool WordWrap() const noexcept { return m_bPrintWordWrap; }
	[[nodiscard]] bool KinsokuHead() const noexcept { return m_bPrintKinsokuHead; }
	[[nodiscard]] bool KinsokuTail() const noexcept { return m_bPrintKinsokuTail; }
	[[nodiscard]] bool KinsokuReturn() const noexcept { return m_bPrintKinsokuRet; }
	[[nodiscard]] bool KinsokuPunctuation() const noexcept { return m_bPrintKinsokuKuto; }
	[[nodiscard]] bool ShowLineNumbers() const noexcept { return m_bPrintLineNumber; }

	[[nodiscard]] const auto& Forms(bool header) const noexcept
	{
		return header ? m_szHeaderForm : m_szFooterForm;
	}
	[[nodiscard]] const auto& EnabledPositions(bool header) const noexcept
	{
		return header ? m_bHeaderUse : m_bFooterUse;
	}
	[[nodiscard]] const LOGFONT& BandFont(bool header) const noexcept { return header ? m_lfHeader : m_lfFooter; }
	[[nodiscard]] int BandPointSize(bool header) const noexcept { return header ? m_nHeaderPointSize : m_nFooterPointSize; }
};
static_assert(std::is_standard_layout_v<PRINTSETTING> && std::is_trivially_copyable_v<PRINTSETTING>);

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief 印刷関連機能

	オブジェクト指向でないクラス
*/
class CPrint
{
	using Me = CPrint;

public:
	static const PAPER_INFO m_paperInfoArr[];	//!< 用紙情報一覧
	static const int m_nPaperInfoArrNum; //!< 用紙情報一覧の要素数

	/*
	||	static関数群
	*/
	static void SettingInitialize( PRINTSETTING&, const WCHAR* settingName );

	static WCHAR* GetPaperName( int , std::span<WCHAR> );	/* 用紙の名前を取得 */
	/* 用紙の幅、高さ */
	static BOOL GetPaperSize(
		short*		pnPaperAllWidth,
		short*		pnPaperAllHeight,
		MYDEVMODE*	pDEVMODE
	);
	/* 印字可能桁・行の計算 */
	static int CalculatePrintableColumns( const PRINTSETTING*, int width, int nLineNumberColumns );
	static int CalculatePrintableLines( const PRINTSETTING*, int height );

	/* ヘッダー・フッターの高さ計算 */
	static int CalcHeaderHeight( const PRINTSETTING* );
	static int CalcFooterHeight( const PRINTSETTING* );
public:
	/*
	||  Constructors
	*/
	CPrint();
	CPrint(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CPrint(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CPrint();

	/*
	||  Attributes & Operations
	*/
	BOOL GetDefaultPrinter( MYDEVMODE *pMYDEVMODE );		/* デフォルトのプリンター情報を取得 */
	BOOL PrintDlg( PRINTDLG *pd, MYDEVMODE *pMYDEVMODE );				/* プリンター情報を取得 */
	/* 印刷/プレビューに必要な情報を取得 */
	BOOL GetPrintMetrics(
		MYDEVMODE*	pMYDEVMODE,
		short*		pnPaperAllWidth,	/* 用紙幅 */
		short*		pnPaperAllHeight,	/* 用紙高さ */
		short*		pnPaperWidth,		/* 用紙印刷可能幅 */
		short*		pnPaperHeight,		/* 用紙印刷可能高さ */
		short*		pnPaperOffsetLeft,	/* 用紙余白左端 */
		short*		pnPaperOffsetTop,	/* 用紙余白上端 */
		WCHAR*		pszErrMsg			/* エラーメッセージ格納場所 */
	);

	/* 印刷 ジョブ開始 */
	BOOL PrintOpen(
		WCHAR*		pszJobName,
		MYDEVMODE*	pMYDEVMODE,
		HDC*		phdc,
		WCHAR*		pszErrMsg		/* エラーメッセージ格納場所 */
	);
	static void PrintStartPage(HDC hdc);	/* 印刷 ページ開始 */
	static void PrintEndPage(HDC hdc);	/* 印刷 ページ終了 */
	static void PrintClose(HDC hdc);		/* 印刷 ジョブ終了 */ // 2003.05.02 かろと 不要なhPrinter削除

protected:
	/*
	||  実装ヘルパ関数
	*/
	// DC作成する(処理をまとめた) 2003.05.02 かろと
	HDC CreateDC( MYDEVMODE *pMYDEVMODE, WCHAR *pszErrMsg);
	
	static const PAPER_INFO* FindPaperInfo( int id );
private:
	/*
	||  メンバ変数
	*/
	[[nodiscard]] bool CapturePrinter(MYDEVMODE& destination) const;
	HGLOBAL	m_hDevMode = nullptr;				//!< 現在プリンターのDEVMODEへのメモリハンドル
	HGLOBAL	m_hDevNames = nullptr;				//!< 現在プリンターのDEVNAMESへのメモリハンドル
};
#endif /* SAKURA_CPRINT_CB147282_3673_4A39_9B0A_C5C323C39C56_H_ */
