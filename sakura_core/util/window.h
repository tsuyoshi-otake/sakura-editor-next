/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_WINDOW_A0833476_5E32_46BE_87B6_ECD55F10D34A_H_
#define SAKURA_WINDOW_A0833476_5E32_46BE_87B6_ECD55F10D34A_H_
#pragma once

#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include <optional>
#include <span>
#include <string>
#include <string_view>

/*!
 * @brief 画面 DPI スケーリング
 * @note 96 DPI ピクセルを想定しているデザインをどれだけスケーリングするか
 * 
 * @date 2009.10.01 ryoji 高DPI対応用に作成
 */
class CDPI final {
private:
	using CDpiHolder = std::unique_ptr<CDPI>;

	static constexpr auto DEFAULT_DPI = 96;

	static constexpr auto POINTS_PER_INCH = 72;

	static inline CDpiHolder gm_Instance = nullptr;

	using Me = CDPI;

public:
	static CDPI& Instance();

	CDPI() noexcept;

	LONG ScaleX(LONG x) const noexcept { return ::MulDiv(x, m_DpiX, DEFAULT_DPI); }
	LONG ScaleY(LONG y) const noexcept { return ::MulDiv(y, m_DpiY, DEFAULT_DPI); }
	LONG UnscaleX(LONG x) const noexcept { return ::MulDiv(x, DEFAULT_DPI, m_DpiX); }
	LONG UnscaleY(LONG y) const noexcept { return ::MulDiv(y, DEFAULT_DPI, m_DpiY); }
	LONG PointsToPixels(LONG pt, LONG ptMag = 1) const noexcept { return ::MulDiv(pt, m_DpiY, POINTS_PER_INCH * ptMag); }	// ptMag: 引数のポイント数にかかっている倍率
	LONG PixelsToPoints(LONG px, LONG ptMag = 1) const noexcept { return ::MulDiv(px * ptMag, POINTS_PER_INCH, m_DpiY); }	// ptMag: 戻り値のポイント数にかける倍率

	void ScaleRect(LPRECT lprc) const noexcept;
	void UnscaleRect(LPRECT lprc) const noexcept;

private:
	LONG m_DpiX = DEFAULT_DPI;
	LONG m_DpiY = DEFAULT_DPI;
};

LONG	DpiScaleX(LONG x);
LONG	DpiScaleY(LONG y);
LONG	DpiUnscaleX(LONG x);
LONG	DpiUnscaleY(LONG y);
void	DpiScaleRect(LPRECT lprc);
void	DpiUnscaleRect(LPRECT lprc);
LONG	DpiPointsToPixels(LONG pt, LONG ptMag = 1);
LONG	DpiPixelsToPoints(LONG px, LONG ptMag = 1);

void ActivateFrameWindow(cxx::WindowMessage::Handle hwnd);	/* アクティブにする */

/*
||	処理中のユーザー操作を可能にする
||	ブロッキングフック(?)(メッセージ配送)
*/
BOOL BlockingHook( cxx::WindowMessage::Handle hwndDlgCancel );

constexpr int GA_ROOTOWNER2 = 100;

cxx::WindowMessage::Handle MyGetAncestor( cxx::WindowMessage::Handle hWnd, UINT gaFlags );	// 指定したウィンドウの祖先のハンドルを取得する	// 2007.07.01 ryoji

namespace apiwrap {

/*!
 * @brief テキスト取得結果構造体
 */
class SGetTextResult final {
public:
	//! Default construction means failure. An empty control is a success.
	SGetTextResult() = default;
	explicit SGetTextResult(std::wstring&& buffer) noexcept
		: m_buffer(std::move(buffer)), m_succeeded(true) {}

	//! A successful caller-buffer read borrows the terminated text only.
	//! The caller must keep that buffer alive for as long as the result is used.
	[[nodiscard]] static SGetTextResult Borrow(std::span<WCHAR> buffer, std::size_t length) noexcept
	{
		if (length >= buffer.size() || buffer[length] != L'\0') return {};
		SGetTextResult result;
		result.m_borrowed.emplace(buffer.data(), length);
		result.m_succeeded = true;
		return result;
	}

	explicit operator bool() const noexcept { return m_succeeded; }
	explicit operator const std::wstring&() const noexcept { return m_buffer; }
	[[nodiscard]] std::wstring_view Text() const noexcept
	{
		// Derive the view on access. Short strings can move with their owner.
		return m_borrowed.value_or(std::wstring_view(m_buffer));
	}
	[[nodiscard]] LPCWSTR c_str() const noexcept
	{
		assert(m_succeeded);
		return Text().data();
	}

private:
	std::wstring m_buffer;
	std::optional<std::wstring_view> m_borrowed;
	bool m_succeeded = false;
};

void	CheckDlgButton(cxx::WindowMessage::Handle hDlg, int nIDButton, bool bCheck = true);
bool	EnableDlgItem(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, bool nEnable = true);
WORD	GetTrackBarPos(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem);
int		GetUpDownPos(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem);
bool	IsDlgButtonChecked(cxx::WindowMessage::Handle hDlg, int nIDButton);
bool	IsDlgItemEnabled(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem);
void	SetTrackBarPos(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, WORD pos, bool bRedraw = true);
void	SetUpDownPos(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, WORD pos);

SGetTextResult	GetDlgItemTextW(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem);
SGetTextResult	GetDlgItemTextW(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, std::span<WCHAR> buffer);

bool	SetDlgItemTextW(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, std::wstring_view text);

/*!
 * @brief トラックバーのデータ範囲を変更する
 */
template<typename T1, typename T2>
  requires std::convertible_to<T1, WORD> && std::convertible_to<T2, WORD>
inline void SetTrackBarRange(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, T1 minimum, T2 maximum, bool bRedraw)
{
	::SendDlgItemMessageW(hWndDlg, nIDDlgItem, TBM_SETRANGE, cxx::WindowMessage::ToWord(bRedraw), MAKELPARAM(minimum, maximum));
}

/*!
 * @brief アップダウンコントロールのデータ範囲を変更する
 */
template<typename T1, typename T2>
  requires std::convertible_to<T1, int> && std::convertible_to<T2, int>
inline void SetUpDownRange(cxx::WindowMessage::Handle hWndDlg, int nIDDlgItem, T1 minimum, T2 maximum)
{
	const auto min_val = static_cast<int>(minimum);
	const auto max_val = static_cast<int>(maximum);
	if (std::numeric_limits<short>::min() <= min_val && min_val <= std::numeric_limits<short>::max() &&
		std::numeric_limits<short>::min() <= max_val && max_val <= std::numeric_limits<short>::max()) {
		::SendDlgItemMessageW(hWndDlg, nIDDlgItem, UDM_SETRANGE, 0L, MAKELPARAM(max_val, min_val));
		return;
	}

	::SendDlgItemMessageW(hWndDlg, nIDDlgItem, UDM_SETRANGE32, min_val, max_val);
}

} // namespace apiwrap

//チェックボックス
inline void CheckDlgButtonBool(cxx::WindowMessage::Handle hDlg, int nIDButton, bool bCheck)
{
	apiwrap::CheckDlgButton(hDlg,nIDButton, bCheck);
}
inline bool IsDlgButtonCheckedBool(cxx::WindowMessage::Handle hDlg, int nIDButton)
{
	return apiwrap::IsDlgButtonChecked(hDlg, nIDButton);
}

//ダイアログアイテムの有効化
inline bool DlgItem_Enable(cxx::WindowMessage::Handle hwndDlg, int nIDDlgItem, bool nEnable)
{
	return apiwrap::EnableDlgItem(hwndDlg, nIDDlgItem, nEnable);
}

// 幅計算補助クラス
// 最大の幅を報告します
class CTextWidthCalc final
{
private:
	using FontHolder = cxx::ResourceHolder<&::DeleteObject, HFONT>;
	using MemDcHolder = cxx::ResourceHolder<&::DeleteDC>;
	using SelectionHolder = cxx::ResourceHolder<&::SelectObject>;

	using Me = CTextWidthCalc;

public:
	CTextWidthCalc(cxx::WindowMessage::Handle hParentDlg, int nID);
	explicit CTextWidthCalc(cxx::WindowMessage::Handle hWnd);
	explicit CTextWidthCalc(HFONT hFont);
	explicit CTextWidthCalc(_In_opt_ HDC hDC);
	CTextWidthCalc(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CTextWidthCalc(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CTextWidthCalc() = default;

	void Reset(){ nCx = 0; nExt = 0; }
	void SetDefaultExtend(int extCx = 0){ nExt = extCx; }
	bool SetWidthIfMax(int width);
	bool SetWidthIfMax(int width, int extCx);
	bool SetTextWidthIfMax(LPCWSTR pszText);
	bool SetTextWidthIfMax(LPCWSTR pszText, int extCx);
	int GetTextWidth(LPCWSTR pszText) const;
	int GetTextHeight() const;
	HDC GetDC() const { return hDC; }
	int GetCx() const { return nCx; }
	// 算出方法がよく分からないので定数にしておく
	// 制御不要なら ListViewはLVSCW_AUTOSIZE等推奨
	enum StaticMagicNambers{
		//! スクロールバーとアイテムの間の隙間
		WIDTH_MARGIN_SCROLLBER = 8,
		//! リストビューヘッダー マージン
		WIDTH_LV_HEADER = 17,
		//! リストビューのマージン
		WIDTH_LV_ITEM_NORMAL  = 14,
		//! リストビューのチェックボックスとマージンの幅
		WIDTH_LV_ITEM_CHECKBOX = 30,
	};

private:
	MemDcHolder		hDC;
	FontHolder		hFont;
	SelectionHolder	hFontOld;

	int		nCx = 0;
	int		nExt = 0;
};

/*!
 * @brief フォントハンドルを管理するクラス
 *
 * @note C++にスマートポインターが存在しなかった頃の歴史的遺物。
 */
class CFontAutoDeleter final
{
private:
	using FontHolder = cxx::ResourceHolder<&::DeleteObject, HFONT>;

	using Me = CFontAutoDeleter;

public:
	CFontAutoDeleter() = default;
	CFontAutoDeleter(const Me& other);
	Me& operator = (const Me& other);
	CFontAutoDeleter(Me&& other) noexcept;
	Me& operator = (Me&& other) noexcept;
	~CFontAutoDeleter() noexcept;

	//! Takes ownership of a newly created, non-stock font.
	void Adopt(HFONT font) noexcept;
	void	ReleaseOnDestroy();

	[[nodiscard]] HFONT	GetFont() const { return m_hFont; }

private:
	void	Clear() noexcept;

	FontHolder m_hFont;
};

/*!
 * @brief 指定したフォントで描画を行うために必要なリソースを管理するクラス
 *
 * @note 通常の描画でGetDCを呼び出すシーンはない。
 * @note このクラスを利用するコードはイレギュラーである可能性が高い。
 */
class CDCFont final
{
private:
	using FontHolder = cxx::ResourceHolder<&::DeleteObject, HFONT>;
	using SelectionHolder = cxx::ResourceHolder<&::SelectObject>;
	using WindowDcHolder = cxx::ResourceHolder<&::ReleaseDC>;

	using Me = CDCFont;

	static WindowDcHolder AcquireWindowDc(cxx::WindowMessage::Handle window)
	{
		WindowDcHolder dc(window);
		dc.reset(::GetWindowDC(window));
		return dc;
	}

public:
	explicit CDCFont(const LOGFONT& font, cxx::WindowMessage::Handle hWnd = nullptr)
		: m_hDC(AcquireWindowDc(hWnd))
		, m_hFont(::CreateFontIndirectW(&font))
		, m_hFontOld(m_hDC.get())
	{
		m_hFontOld.reset(::SelectObject(m_hDC, m_hFont));
	}
	CDCFont(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CDCFont(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CDCFont() = default;

	HDC GetHDC() const { return m_hDC; }

private:
	WindowDcHolder	m_hDC;
	FontHolder		m_hFont;
	SelectionHolder	m_hFontOld;
};

HFONT UpdateDialogFont( cxx::WindowMessage::Handle hwnd, BOOL force = FALSE );

bool GetSystemAccentColor( COLORREF* pColorOut );

#define PSZ_ARGS(pszText) (pszText), int(pszText ? ::wcslen(pszText) : 0)

#endif /* SAKURA_WINDOW_A0833476_5E32_46BE_87B6_ECD55F10D34A_H_ */
