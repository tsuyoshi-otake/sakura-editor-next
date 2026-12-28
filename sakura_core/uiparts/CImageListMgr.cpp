/*!	@file
	@brief ImageListの取り扱い

	@author genta
	@date Oct. 11, 2000 genta
*/
/*
	Copyright (C) 2000-2001, genta
	Copyright (C) 2000, jepro
	Copyright (C) 2001, GAE, jepro
	Copyright (C) 2003, Moca, genta, wmlhq
	Copyright (C) 2007, ryoji
	Copyright (C) 2010, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/
#include "StdAfx.h"
#include "CImageListMgr.h"

#include <algorithm>
#include <cstdint>
#include "cxx/ResourceHolder.hpp"

#include "env/CommonSetting.h"
#include "util/module.h"
#include "debug/CRunningTimer.h"
#include "sakura_rc.h"
#include "config/system_constants.h"

//  2010/06/29 syat MAX_X, MAX_Yの値をCommonSettings.hに移動
//	Jul. 21, 2003 genta 他でも使うので関数の外に出した
//	Oct. 21, 2000 JEPRO 設定
const int MAX_X = MAX_TOOLBAR_ICON_X;
const int MAX_Y = MAX_TOOLBAR_ICON_Y;	//2002.01.17

/*! コンストラクタ */
CImageListMgr::CImageListMgr()
	: m_cx( 16 ), m_cy( 16 )
	, m_cTrans( RGB( 0, 0, 0 ))
	, m_hIconBitmap( nullptr )
	, m_nIconCount( MAX_TOOLBAR_ICON_COUNT )
	, m_hDC( nullptr )
{
}

/*!	領域を指定色で塗りつぶす

	@author Nakatani
*/
static void FillSolidRect( HDC hdc, int x, int y, int cx, int cy, COLORREF clr)
{
//	ASSERT_VALID(this);
//	ASSERT(m_hDC != NULL);

	RECT rect;
	::SetBkColor( hdc, clr );
	::SetRect( &rect, x, y, x + cx, y + cy );
	::ExtTextOut( hdc, 0, 0, ETO_OPAQUE, &rect, nullptr, 0, nullptr );
}

/*! リソースに埋め込まれたmytool.bmpを読み込む
 */
static inline
HBITMAP LoadMyToolFromModule( HINSTANCE hInstance )
{
	//	リソースからBitmapを読み込む
	HANDLE hRscbmp = ::LoadImageW(
		hInstance,
		MAKEINTRESOURCE( IDB_MYTOOL ),
		IMAGE_BITMAP,
		0,
		0,
		LR_CREATEDIBSECTION
	);

	return static_cast<HBITMAP>(hRscbmp);
}

//	Destructor
CImageListMgr::~CImageListMgr()
{
	//	2003.07.21 Image Listの代わりに描画用bitmapを解放
	// A selected bitmap remains in use until its memory DC is gone.
	if (m_hDC) ::DeleteDC(m_hDC);
	if (m_hIconBitmap) ::DeleteObject(m_hIconBitmap);
}

namespace {

using BitmapOwner = cxx::ResourceHolder<&::DeleteObject, HBITMAP>;
using ImageDC = cxx::ResourceHolder<&::DeleteDC>;

// Top-down rows are shared by GDI and DrawToolIcon's pixel-copy overload.
// A bitmap and its borrowed buffer always come from the same allocation.
BitmapOwner CreateIconBitmap(LONG width, LONG height, uint32_t*& pixels) noexcept
{
	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(info.bmiHeader);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	BitmapOwner bitmap{ ::CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0) };
	if (!bitmap || !bits) return BitmapOwner{ nullptr };
	pixels = static_cast<uint32_t*>(bits);
	return bitmap;
}

// The first pixel of both a sheet and a plugin icon is its transparent key.
// Only RGB participates. GDI may leave a source bitmap's reserved byte intact.
void SetIconAlpha(uint32_t* pixels, LONG stride, LONG width, LONG height) noexcept
{
	const auto key = pixels[0] & 0x00FFFFFFu;
	for (LONG row = 0; row < height; ++row) {
		auto* line = pixels + static_cast<size_t>(row) * stride;
		std::transform(line, line + width, line, [key](uint32_t color) {
			return (color & 0x00FFFFFFu) == key ? 0u : color | 0xFF000000u;
		});
	}
}

} // namespace


/*
	@brief Image Listの作成
	
	リソースまたはファイルからbitmapを読み込んで
	描画用に保持する．
	
	@param hInstance [in] bitmapリソースを持つインスタンス
	
	@date 2003.07.21 genta ImageListの構築は行わない．代わりにbitmapをそのまま保持する．
*/
bool CImageListMgr::Create(HINSTANCE hInstance)
{
	MY_RUNNINGTIMER( cRunningTimer, L"CImageListMgr::Create" );
	if( m_hIconBitmap != nullptr ){	//	既に構築済みなら無視する
		return true;
	}

	HBITMAP	hRscbmp;			//	リソースから読み込んだひとかたまりのBitmap

	//	From Here 2001.7.1 GAE
	//	2001.7.1 GAE リソースをローカルファイル(sakuraディレクトリ) my_icons.bmp から読めるように
	// 2007.05.19 ryoji 設定ファイル優先に変更
	WCHAR szPath[_MAX_PATH];
	GetInidirOrExedir( szPath, FN_TOOL_BMP );
	hRscbmp = static_cast<HBITMAP>(::LoadImageW(nullptr, szPath, IMAGE_BITMAP, 0, 0,
		LR_LOADFROMFILE | LR_CREATEDIBSECTION | LR_LOADMAP3DCOLORS));

	const bool fromFile = hRscbmp != nullptr;
	if (!fromFile) {	// ローカルファイルの読み込み失敗時はリソースから取得
		//	リソースからBitmapを読み込む
		//	2003.09.29 wmlhq 環境によってアイコンがつぶれる
		hRscbmp = LoadMyToolFromModule( hInstance );
		if( hRscbmp == nullptr ){
			return false;
		}
	}

	//	To Here 2001.7.1 GAE

	//	2003.07.21 genta
	//	ImageListへの登録部分は当然ばっさり削除

	//	もはや処理とは無関係だが，後学のためにコメントのみ残しておこう
	//---------------------------------------------------------
	//	BitmapがMemoryDCにAssignされている間はbitmapハンドルを
	//	使っても正しいbitmapが取得できない．
	//	つまり，DCへの描画命令を発行してもその場でBitmapに
	//	反映されるわけではない．
	//	BitmapをDCから取り外して初めて内容の保証ができる

	//	DCのmap/unmapが速度に大きく影響するため，
	//	横長のBitmapを作って一括登録するように変更
	//	これによって250msecくらい速度が改善される．
	//---------------------------------------------------------

	// システムのスモールアイコンサイズを取得する
	m_cx = ::GetSystemMetrics( SM_CXSMICON );
	m_cy = ::GetSystemMetrics( SM_CYSMICON );

	// アイコンサイズが異なる場合、拡大縮小する。等倍でも32bppのDIBに統一する。
	uint32_t* pixels = nullptr;
	LONG width = 0;
	LONG height = 0;
	COLORREF transparent = 0;
	BitmapOwner bitmap{ ResizeToolIcons(hRscbmp, pixels, width, height, transparent) };
	if (!bitmap) {
		if (!fromFile) return false;
		// ローカル画像を変換できない場合はリソースからBitmapを読み込む
		bitmap.reset(ResizeToolIcons(LoadMyToolFromModule(hInstance), pixels, width, height, transparent));
		if (!bitmap) return false;
	}

	ImageDC dc{ ::CreateCompatibleDC(nullptr) };
	if (!dc || !::SelectObject(dc.get(), bitmap.get())) return false;

	// クラスメンバに変更を保存する
	m_hDC = dc.release();
	m_hIconBitmap = bitmap.release();
	m_pBits = pixels;
	m_bmpWidth = width;
	m_bmpHeight = height;
	m_cTrans = transparent;

	return true;
}

/*! アイコンの描画
 *
 * 指定されたDCの指定された座標にアイコンを描画する．
 *
 * @date 2003.07.21 genta 独自描画ルーチンを使う
 * @date 2007.11.02 ryoji アイコン番号が負の場合は描画しない
 */
bool CImageListMgr::DrawToolIcon( HDC drawdc, LONG x, LONG y,
	int imageNo, bool enabled, LONG width, LONG height ) const
{
	if (!m_hIconBitmap || !drawdc || width <= 0 || height <= 0 || width > m_cx || height > m_cy)
		return false;
	if ( imageNo < 0 || imageNo >= m_nIconCount )
		return false;

	BLENDFUNCTION bf = { 0 };
	bf.BlendOp = AC_SRC_OVER;
	bf.SourceConstantAlpha = enabled ? 255 : 127;
	bf.AlphaFormat = AC_SRC_ALPHA;
	return ::AlphaBlend(drawdc, x, y, width, height, m_hDC, (imageNo % MAX_X) * m_cx, (imageNo / MAX_X) * m_cy, width, height, bf) != FALSE;
}

bool CImageListMgr::DrawToolIcon(uint32_t* pixels, int imageNo, bool enabled, LONG width, LONG height) const
{
	if (!m_hIconBitmap || !pixels || width <= 0 || height <= 0 || width > m_cx || height > m_cy)
		return false;
	if (imageNo < 0 || imageNo >= m_nIconCount)
		return false;

	auto sy = (imageNo / MAX_X) * m_cy;
	auto sx = (imageNo % MAX_X) * m_cx;
	for (LONG y = 0; y < height; ++y) {
		const auto* srcLine = &m_pBits[m_bmpWidth * (sy + y) + sx];
		auto* dstLine = &pixels[width * y];
		for (LONG x = 0; x < width; ++x) {
			auto srcPixel = srcLine[x];
			if (!enabled && (srcPixel & 0xFF000000)) {
				srcPixel = 0x80000000 | (0x00FFFFFF & srcPixel);
			}
			dstLine[x] = srcPixel;
		}
	}

	return true;
}


/*!	アイコン数を返す

	@date 2003.07.21 genta 個数を自分で管理する必要がある．
*/
int CImageListMgr::Count() const
{
	return m_nIconCount;
//	return MAX_X * MAX_Y;
}

/*!
 * @brief アイコンを追加してそのIDを返す
 */
int CImageListMgr::Add( const WCHAR* szPath )
{
	if (!m_hDC || !szPath) return -1;
	//アイコンを読み込む
	BitmapOwner bmpSrc{ static_cast<HBITMAP>(::LoadImageW(nullptr, szPath, IMAGE_BITMAP, 0, 0,
		LR_LOADFROMFILE | LR_CREATEDIBSECTION)) };
	if (!bmpSrc) return -1;

	// 仮想DCを生成して読込んだビットマップを展開する
	ImageDC hdcSrc{ ::CreateCompatibleDC(nullptr) };
	if (!hdcSrc || !::SelectObject(hdcSrc.get(), bmpSrc.get())) return -1;

	// DIBセクションからサイズを取得する
	LONG nWidth, nHeight;
	{
		// DIBセクションを取得する
		DIBSECTION di = {};
		if ( !::GetObject( bmpSrc.get(), sizeof( di ), &di ) ) {
			DEBUG_TRACE( L"GetObject() failed." );
			return -1;
		}

		nWidth = di.dsBm.bmWidth;
		nHeight = di.dsBm.bmHeight;
		if ( nWidth != nHeight ) {
			DEBUG_TRACE( L"tool bitmap size is unexpected." );
			return -1;
		}
	}

	// 作業DCの内容を出力DCに転送する。出力ビットマップは既に m_hDC で選択済み。
	const int imageNo = m_nIconCount;
	const int row = imageNo / MAX_X;
	if (row >= m_bmpHeight / m_cy) {
		Extend();
		if (row >= m_bmpHeight / m_cy) return -1;
	}

	const int left = imageNo % MAX_X * m_cx;
	const int top = row * m_cy;
	if (!::StretchBlt(m_hDC, left, top, m_cx, m_cy,
			hdcSrc.get(), 0, 0, nWidth, nHeight, SRCCOPY)) return -1;
	::GdiFlush();
	// 取得した画像の(0,0)の色を背景色として使う
	SetIconAlpha(m_pBits + static_cast<size_t>(top) * m_bmpWidth + left, m_bmpWidth, m_cx, m_cy);
	// 後始末はDC→ビットマップの順。登録数は転送完了後にのみ公開する。
	++m_nIconCount;
	return imageNo;
}

// ツールイメージをリサイズする
HBITMAP CImageListMgr::ResizeToolIcons(
	HBITMAP		bmpSrc,				//!< [in] 変換前Bmpのハンドル
	uint32_t*&  pBits,
	LONG&		bmpWidth,
	LONG&		bmpHeight,
	COLORREF&	clrTransparent		//!< [out] 透過色
) const noexcept
{
	// 変換前Bmpは成功・失敗のどちらでもこの関数が解放する。
	BitmapOwner source{ bmpSrc };
	if (!source || m_cx <= 0 || m_cy <= 0) return nullptr;

	// DIBセクションを取得する。内部ビットマップの列数/段数は固定。
	constexpr int sourceWidth = 16;
	constexpr int sourceHeight = sourceWidth;
	BITMAP original{};
	if (!::GetObject(source.get(), sizeof(original), &original) ||
		original.bmWidth < MAX_X * sourceWidth || original.bmHeight < MAX_Y * sourceHeight) {
		DEBUG_TRACE(L"tool bitmap size is unexpected.");
		return nullptr;
	}

	// まずbitmapを仮想DCにmapする。CreateCompatibleDC直後のモノクロBitmapは使わない。
	ImageDC hdcSrc{ ::CreateCompatibleDC(nullptr) };
	if (!hdcSrc || !::SelectObject(hdcSrc.get(), source.get())) return nullptr;
	// 仮想DC(=変換前Bmp)の(0,0)の色を背景色として使う
	const auto transparent = ::GetPixel(hdcSrc.get(), 0, 0);
	if (transparent == CLR_INVALID) return nullptr;

	// 等倍でも上から下へ並ぶ32bppに変換し、画素と寸法を必ず同時に取得する。
	const LONG width = m_cx * MAX_X;
	const LONG height = m_cy * MAX_Y;
	uint32_t* pixels = nullptr;
	auto result = CreateIconBitmap(width, height, pixels);
	if (!result) return nullptr;

	// 作業DCを削除して変換後Bmpを解放してから画素を書き換える。
	{
		ImageDC work{ ::CreateCompatibleDC(hdcSrc.get()) };
		if (!work || !::SelectObject(work.get(), result.get())) return nullptr;
		if (sourceWidth == m_cx && sourceHeight == m_cy) {
			if (!::BitBlt(work.get(), 0, 0, width, height, hdcSrc.get(), 0, 0, SRCCOPY)) return nullptr;
		} else {
			// 作業DCを透過色で塗りつぶす
			FillSolidRect(work.get(), 0, 0, width, height, transparent);
			// ざっくり拡大縮小すると位置がずれるので1個ずつ変換する
			for (int row = 0; row < MAX_Y; ++row) {
				for (int col = 0; col < MAX_X; ++col) {
					if (!::StretchBlt(work.get(), col * m_cx, row * m_cy, m_cx, m_cy, hdcSrc.get(),
							col * sourceWidth, row * sourceHeight, sourceWidth, sourceHeight, SRCCOPY)) return nullptr;
				}
			}
		}
		::GdiFlush();
	}

	SetIconAlpha(pixels, width, width, height);
	bmpWidth = width;
	bmpHeight = height;
	pBits = pixels;
	clrTransparent = transparent;
	return result.release();
}

// ビットマップを一行（MAX_X個）拡張する
void CImageListMgr::Extend(bool bExtend)
{
	if (!m_hDC || !m_pBits) return;
	const int rows = std::max(MAX_Y, m_nIconCount / MAX_X);
	const LONG copyHeight = rows * m_cy;
	const LONG height = copyHeight + (bExtend ? m_cy : 0);
	if (copyHeight > m_bmpHeight || height == m_bmpHeight) return;

	// 1行拡張したビットマップを作成。元画像と同じ上から下への32bppを保つ。
	uint32_t* pixels = nullptr;
	auto bitmap = CreateIconBitmap(m_bmpWidth, height, pixels);
	if (!bitmap) return;
	ImageDC dc{ ::CreateCompatibleDC(nullptr) };
	if (!dc || !::SelectObject(dc.get(), bitmap.get())) return;
	::GdiFlush();
	const auto copied = static_cast<size_t>(m_bmpWidth) * copyHeight;
	std::copy_n(m_pBits, copied, pixels);
	// 拡張した部分は透過色で塗る
	if (bExtend) std::fill_n(pixels + copied, static_cast<size_t>(m_bmpWidth) * m_cy, 0u);

	// ビットマップの差し替え。画素の借用先もここで交換する。
	::DeleteDC(m_hDC);
	::DeleteObject(m_hIconBitmap);
	m_hDC = dc.release();
	m_hIconBitmap = bitmap.release();
	m_pBits = pixels;
	m_bmpHeight = height;
}

void CImageListMgr::ResetExtend()
{
	m_nIconCount = MAX_TOOLBAR_ICON_COUNT;
	Extend(false);
}
