/*! @file */
/*
	Copyright (C) 2007, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <memory>
#include "charset/charcode.h"
#include <array>
#include "cxx/ResourceHolder.hpp"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include <atomic>
#include <mutex>

/*! キーワードキャラクタ */
const std::array<unsigned char, 128> gm_keyword_char = {
 /* 0         1         2         3         4         5         6         7         8         9         A         B         C         D         E         F             : 0123456789ABCDEF */
	CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_TAB,   CK_LF,    CK_CTRL,  CK_CTRL,  CK_CR,    CK_CTRL,  CK_CTRL,  /* 0: ................ */
	CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  CK_CTRL,  /* 1: ................ */
	CK_SPACE, CK_ETC,   CK_ETC,   CK_UDEF,  CK_UDEF,  CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   /* 2:  !"#$%&'()*+,-./ */
	CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   /* 3: 0123456789:;<=>? */
	CK_UDEF,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  /* 4: @ABCDEFGHIJKLMNO */
	CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_ETC,   CK_UDEF,  CK_ETC,   CK_ETC,   CK_CSYM,  /* 5: PQRSTUVWXYZ[\]^_ */
	CK_ETC,   CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  /* 6: `abcdefghijklmno */
	CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_CSYM,  CK_ETC,   CK_ETC,   CK_ETC,   CK_ETC,   CK_CTRL,   /* 7: pqrstuvwxyz{|}~. */
	/* 0: not-keyword, 1:__iscsym(), 2:user-define */
};

namespace WCODE
{
	//2007.08.30 kobake 追加
	bool IsHankaku(wchar_t wc, CCharWidthCache& cache)
	{
		//※ほぼ未検証。ロジックが確定したらインライン化すると良い。

		//参考：http://www.swanq.co.jp/blog/archives/000783.html
		if(
			   wc<=0x007E //ACODEとか
//			|| wc==0x00A5 //円マーク
//			|| wc==0x203E //にょろ
			|| (wc>=0xFF61 && wc<=0xFF9f)	// 半角カタカナ
		)return true;

		//0x7F ～ 0xA0 も半角とみなす
		//http://ja.wikipedia.org/wiki/Unicode%E4%B8%80%E8%A6%A7_0000-0FFF を見て、なんとなく
		if(wc<=0x00A0)return true;	// Control Code ISO/IEC 6429

		// 漢字はすべて同一幅とみなす	// 2013.04.07 aroka
		if ( (wc>=0x4E00 && wc<=0x9FBB)		// Unified Ideographs, CJK
		  || (wc>=0x3400 && wc<=0x4DB5)		// Unified Ideographs Extension A, CJK
		){
			wc = 0x4E00; // '一'(0x4E00)の幅で代用
		}
		// ハングルはすべて同一幅とみなす	// 2013.04.08 aroka
		else if ( wc>=0xAC00 && wc<=0xD7A3 )		// Hangul Syllables
		{
			wc = 0xAC00; // (0xAC00)の幅で代用
		}
		// 外字はすべて同一幅とみなす	// 2013.04.08 aroka
		else if (wc>=0xE000 && wc<=0xE8FF) // Private Use Area
		{
			wc = 0xE000; // (0xE000)の幅で代用
		}

		//$$ 仮。もう動的に計算しちゃえ。(初回のみ)
		return cache.CalcHankakuByFont(wc);
	}

	//!制御文字であるかどうか
	[[nodiscard]] bool IsControlCode(wchar_t wc)
	{
		return wc < gm_keyword_char.size() && gm_keyword_char[wc] == CK_CTRL;
	}
}

//! One device-dependent pair of selected fonts. A miss or surrogate pair
//! takes the lock only while using GDI. A cached glyph never enters GDI.
class CCharWidthCache::FontMeasurements final {
	class Face final {
	public:
		[[nodiscard]] bool Create(const LOGFONT& font, HDC source) noexcept
		{
			m_dc = ::CreateCompatibleDC(source);
			if (!m_dc) return false;
			m_font = ::CreateFontIndirectW(&font);
			if (!m_font) return false;
			const auto previous = ::SelectObject(m_dc, m_font);
			if (!previous || previous == HGDI_ERROR) return false;
			m_previous.updateBound(m_dc);
			m_previous = previous;
			return true;
		}

		[[nodiscard]] HDC Dc() const noexcept { return m_previous ? m_dc.get() : nullptr; }

		[[nodiscard]] LOGFONT Font() const noexcept
		{
			LOGFONT lf{};
			if (m_font) (void)::GetObjectW(m_font, sizeof(lf), &lf);
			return lf;
		}

	private:
		// Restore the original selection before destroying the font and its DC.
		cxx::ResourceHolder<&::DeleteDC> m_dc{ nullptr };
		cxx::ResourceHolder<&::DeleteObject, HFONT> m_font{ nullptr };
		cxx::ResourceHolder<&::SelectObject> m_previous{ m_dc };
	};

public:
	FontMeasurements(const LOGFONT& half, const LOGFONT& full, HDC source)
	{
		const bool multi = &half != &full && 0 != memcmp(&half, &full, sizeof(half));
		if (!m_half.Create(half, source) || (multi && !m_full.Create(full, source))) return;

		// CTextMetrics::Update と同じ基準にする。tmAveCharWidth は
		// 半角と全角のどちらを表すかが分からないため使用しない。
		for (const HDC dc : { m_half.Dc(), m_full.Dc() }) {
			if (!dc) continue;
			SIZE size{};
			if (!::GetTextExtentPoint32W(dc, L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz", 52, &size)) {
				return;
			}
			m_halfWidth = std::max<int>(m_halfWidth, (size.cx / 26 + 1) / 2);
		}
		m_fixedPitch = (m_half.Font().lfPitchAndFamily & FIXED_PITCH) != 0;
		m_ready = true;
	}

	[[nodiscard]] bool Ready() const noexcept { return m_ready; }
	[[nodiscard]] int HalfWidth() const noexcept { return m_halfWidth; }
	[[nodiscard]] bool MultiFont() const noexcept { return m_full.Dc() != nullptr; }

	void ResetTable(SCharWidthCache& cache) const
	{
		cache.ResetForFonts(m_half.Font().lfFaceName, m_full.Font().lfFaceName);
	}

	[[nodiscard]] int Measure(wchar_t c)
	{
		std::lock_guard lock(m_mutex);
		SIZE size{ m_halfWidth * 2, 0 };
		::GetTextExtentPoint32W(SelectHDC(c), &c, 1, &size);
		if (WCODE::IsControlCode(c)) {
			// NUL は空白、その他の制御文字は半角中点の幅を下限にする。
			const int width = size.cx;
			const wchar_t proxy = (c == L'\0') ? L' ' : L'･';
			::GetTextExtentPoint32W(SelectHDC(proxy), &proxy, 1, &size);
			return t_max<int>(width, size.cx);
		}
		// 等幅フォントでは半角より少しでも広い文字を半角の2倍に揃える。
		if (m_fixedPitch && m_halfWidth < size.cx) size.cx = 2 * m_halfWidth;
		return std::max<int>(1, size.cx);
	}

	[[nodiscard]] int MeasurePair(const wchar_t* pair)
	{
		std::lock_guard lock(m_mutex);
		SIZE size{ m_halfWidth * 2, 0 };
		::GetTextExtentPoint32W(MultiFont() ? m_full.Dc() : m_half.Dc(), pair, 2, &size);
		return t_max<int>(1, size.cx);
	}

private:
	[[nodiscard]] HDC SelectHDC(wchar_t c) const noexcept
	{
		return MultiFont() && c >= 0x0080 ? m_full.Dc() : m_half.Dc();
	}

	Face m_half;
	Face m_full;
	std::mutex m_mutex;
	int m_halfWidth = 1;
	bool m_fixedPitch = false;
	bool m_ready = false;
};

CCharWidthCache::CCharWidthCache() = default;
CCharWidthCache::~CCharWidthCache() = default;

void CCharWidthCache::SelectCache(SCharWidthCache* cache) noexcept
{
	if (m_pCache == cache) return;
	m_pCache = cache;
	m_tableInitialized = false;
}

void CCharWidthCache::Init(const LOGFONT& lf, const LOGFONT& lfFull, HDC hdcOrg)
{
	m_measurements = std::make_unique<FontMeasurements>(lf, lfFull, hdcOrg);
	Clear();
}

void CCharWidthCache::Clear()
{
	m_tableInitialized = false;
	if (!m_pCache) return;
	if (m_measurements) m_measurements->ResetTable(*m_pCache);
	else m_pCache->ResetForFonts(L"", L"");
	m_tableInitialized = m_measurements && m_measurements->Ready();
}

bool CCharWidthCache::IsInitialized() const noexcept
{
	return m_tableInitialized;
}

bool CCharWidthCache::GetMultiFont() const noexcept
{
	return m_measurements && m_measurements->MultiFont();
}

bool CCharWidthCache::CalcHankakuByFont(wchar_t c)
{
	const int width = CalcPxWidthByFont(c);
	return m_measurements && width <= m_measurements->HalfWidth();
}

int CCharWidthCache::CalcPxWidthByFont(wchar_t c)
{
	// SelectCache can precede Init, including after a failed device setup.
	// Never inspect storage allocated for overwrite until it is initialized.
	if (!m_measurements) return 1;
	if (!m_tableInitialized) return m_measurements->Measure(c);
	// The mapped representation must stay an array of shorts. Layout workers
	// may fill the same entry concurrently with the same measured value.
	static_assert(std::atomic_ref<short>::is_always_lock_free);
	static_assert(std::atomic_ref<short>::required_alignment <= alignof(short));
	std::atomic_ref<short> cell(m_pCache->m_nCharPxWidthCache[c]);
	if (const auto cached = cell.load(std::memory_order_relaxed)) return cached;
	const auto width = static_cast<short>(m_measurements->Measure(c));
	cell.store(width, std::memory_order_relaxed);
	return width;
}

int CCharWidthCache::CalcPxWidthByFont2(const wchar_t* pc2) const
{
	return m_measurements ? m_measurements->MeasurePair(pc2) : 1;
}

namespace WCODE {
	class CacheSelector{
	public:
		CacheSelector() : pcache(m_localcache.data()) {}
		[[nodiscard]] bool CanReuseLocal(const LOGFONT& lf, ECharWidthFontMode fMode) const noexcept
		{
			return m_eCacheMode[fMode] == CWM_CACHE_LOCAL
				&& m_localcache[fMode].IsInitialized()
				&& m_localInitValid[fMode]
				&& 0 == memcmp(&m_localInitFont[fMode], &lf, sizeof(lf));
		}
		bool Init(const LOGFONT& lf, ECharWidthFontMode fMode, HDC hdc)
		{
			// ローカル・キャッシュだけは、同じ論理フォントで連続して初期化される
			// Create -> OnLoad のケースで 64K 要素の Clear を避けられる。共有キャッシュは
			// 他プロセスとの整合性を保つため、同じフォントでも常に再初期化する。
			if (CanReuseLocal(lf, fMode)) {
				return false;
			}

			// Fontface、サイズ、HDC のいずれが変わってもキャッシュをクリアする。
			m_localcache[fMode].Init(lf, lf, hdc);

			if (m_eCacheMode[fMode] == CWM_CACHE_LOCAL) {
				m_localInitFont[fMode] = lf;
				m_localInitValid[fMode] = true;
			} else {
				// A shared-mode Init replaces this process's HDC/font objects too.  A
				// later switch back to LOCAL must therefore rebuild them, even when
				// the last remembered local LOGFONT happens to match.
				m_localInitValid[fMode] = false;
			}
			return true;
		}
		void InitFromDC(const LOGFONT* lfs, ECharWidthFontMode fMode, HDC hdc)
		{
			// DC の DPI / デバイス特性は LOGFONT だけでは表せない。通常の Init と
			// 同一視せず、次の通常初期化も必ず実行する。
			m_localInitValid[fMode] = false;
			m_localcache[fMode].Init(lfs[0], lfs[1], hdc);
		}
		void Select( ECharWidthFontMode fMode, ECharWidthCacheMode cMode )
		{
			ECharWidthCacheMode cmode = (cMode==CWM_CACHE_NEUTRAL)?m_eLastEditCacheMode:cMode;

			auto& selected = m_localcache[fMode];
			if( cmode == CWM_CACHE_SHARE ){
				legacy::shareddata::RequireSharedDataCapabilities().BindCharacterWidths(selected);
			}else{
				if( !m_parCache[fMode] ){
					m_parCache[fMode] = std::make_unique_for_overwrite<SCharWidthCache>();
				}
				selected.SelectCache(m_parCache[fMode].get());
			}
			pcache = &selected;
			if( fMode==CWM_FONT_EDIT ){ m_eLastEditCacheMode = cmode; }
			m_eCacheMode[fMode] = cmode;
		}
		[[nodiscard]] CCharWidthCache* GetCache(){ return pcache; }
	private:
		std::array<CCharWidthCache, CWM_FONT_MAX> m_localcache;
		std::array<std::unique_ptr<SCharWidthCache>, CWM_FONT_MAX> m_parCache;
		std::array<ECharWidthCacheMode, CWM_FONT_MAX> m_eCacheMode{};
		std::array<LOGFONT, CWM_FONT_MAX> m_localInitFont{};
		std::array<bool, CWM_FONT_MAX> m_localInitValid{};
		ECharWidthCacheMode m_eLastEditCacheMode = CWM_CACHE_NEUTRAL;
		CCharWidthCache* pcache;
		DISALLOW_COPY_AND_ASSIGN(CacheSelector);
	};

	static CacheSelector selector;

	// 文字の使用フォントを返す
	// @return 0:半角用 / 1:全角用
	[[nodiscard]] int GetFontNo( wchar_t c ){
		if (selector.GetCache()->GetMultiFont() && 0x0080 <= c){
			return 1;
		}
		return 0;
	}
	[[nodiscard]] int GetFontNo2( wchar_t, wchar_t ){
		if (selector.GetCache()->GetMultiFont()){
			return 1;
		}
		return 0;
	}
}

//	文字幅の動的計算用キャッシュの初期化。	2007/5/18 Uchi
bool InitCharWidthCache( const LOGFONT &lf, ECharWidthFontMode fMode )
{
	if (WCODE::selector.CanReuseLocal(lf, fMode)) {
		return false;
	}
	using MemDcHolder = cxx::ResourceHolder<&::DeleteDC>;
	MemDcHolder hdc{ ::CreateCompatibleDC(nullptr) };
	return WCODE::selector.Init(lf, fMode, hdc);
}

void InitCharWidthCacheFromDC( const LOGFONT* lfs, ECharWidthFontMode fMode, HDC hdcOrg )
{
	WCODE::selector.InitFromDC(lfs, fMode, hdcOrg);
}

 //	文字幅の動的計算用キャッシュの選択	2013.04.08 aroka
void SelectCharWidthCache( ECharWidthFontMode fMode, ECharWidthCacheMode cMode  )
{
	assert( fMode==CWM_FONT_EDIT || cMode==CWM_CACHE_LOCAL );

	WCODE::selector.Select( fMode, cMode );
}

[[nodiscard]] CCharWidthCache& GetCharWidthCache()
{
	return *WCODE::selector.GetCache();
}
