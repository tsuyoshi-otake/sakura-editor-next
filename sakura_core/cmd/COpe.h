/*!	@file
	@brief 編集操作要素

	@author Norio Nakatani
	@date 1998/06/09 新規作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_COPE_45A75845_2C52_4602_9236_743A423DF1DB_H_
#define SAKURA_COPE_45A75845_2C52_4602_9236_743A423DF1DB_H_
#pragma once

#include <utility>
#include <vector>

#include "mem/CNativeW.h"

//! アンドゥバッファ用 操作コード
enum EOpeCode {
	OPE_UNKNOWN		= 0, //!< 不明(未使用)
	OPE_INSERT		= 1, //!< 挿入
	OPE_DELETE		= 2, //!< 削除
	OPE_REPLACE		= 3, //!< 置換
	OPE_MOVECARET	= 4, //!< キャレット移動
};

class CDocLine;

// 行の内容と変更番号は一緒に採取し、行ごとに復元する。
class CLineData final {
public:
	CLineData(const wchar_t* text, size_t length, int sequence)
		: m_text(text, length), m_sequence(sequence) {}
	CLineData(const wchar_t* text, int sequence)
		: m_text(text), m_sequence(sequence) {}
	CLineData(CNativeW&& text, int sequence)
		: m_sequence(sequence) { m_text.swap(text); }

	const CNativeW& Text() const noexcept { return m_text; }
	int Sequence() const noexcept { return m_sequence; }
	void RestoreTo(CDocLine& line, bool enableExtEol);

private:
	CNativeW m_text;
	int m_sequence;
};

typedef std::vector<CLineData> COpeLineData;

/*!
	編集操作要素
	
	Undoのためにに操作手順を記録するために用いる。
	1オブジェクトが１つの操作を表す。
*/
//2007.10.17 kobake 解放漏れを防ぐため、データをポインタではなくインスタンス実体で持つように変更
class COpe {
public:
	explicit COpe(EOpeCode eCode);		/* COpeクラス構築 */
	virtual ~COpe();	/* COpeクラス消滅 */

	virtual void DUMP( void );	/* 編集操作要素のダンプ */

	EOpeCode	GetCode() const{ return m_nOpe; }

	const CLogicPoint& Before() const noexcept { return m_ptCaretPos_PHY_Before; }
	const CLogicPoint& After() const noexcept { return m_ptCaretPos_PHY_After; }

protected:
	void RecordCaret(const CLogicPoint& before, const CLogicPoint& after)
	{
		m_ptCaretPos_PHY_Before = before;
		m_ptCaretPos_PHY_After = after;
	}

private:
	EOpeCode	m_nOpe;						//!< 操作種別

	CLogicPoint	m_ptCaretPos_PHY_Before;	//!< キャレット位置。文字単位。			[共通]
	CLogicPoint	m_ptCaretPos_PHY_After;		//!< キャレット位置。文字単位。			[共通]
};

// Undo / Redo は操作で消えた行と変更番号を逆方向の操作のために採取する。
// 戻り値は再描画の要否。復元した行は通常復帰時に消費済みとなる。
//!削除
class CDeleteOpe final : public COpe{
public:
	CDeleteOpe() : COpe(OPE_DELETE) {}
	void DUMP( void ) override;

	void RecordDeletion(const CLogicPoint& from, const CLogicPoint& to,
	                    const CLogicPoint& after, COpeLineData removed)
	{
		RecordCaret(from, after);
		m_ptCaretPos_PHY_To = to;
		m_cOpeLineData = std::move(removed);
	}
	const CLogicPoint& RemovalEnd() const noexcept { return m_ptCaretPos_PHY_To; }

	template<class Replace> bool Undo(Replace&& replace)
	{
		if (m_cOpeLineData.empty()) return false;
		const bool redraw = replace(nullptr, &m_cOpeLineData, 0, &m_nOrgSeq);
		m_cOpeLineData.clear();
		return redraw;
	}
	template<class Replace> bool Redo(Replace&& replace)
	{
		return replace(&m_cOpeLineData, nullptr, m_nOrgSeq, nullptr);
	}

private:
	CLogicPoint m_ptCaretPos_PHY_To{ CLogicInt(0), CLogicInt(0) };
	COpeLineData m_cOpeLineData;
	int m_nOrgSeq = 0;
};

//!挿入
class CInsertOpe final : public COpe{
public:
	CInsertOpe() : COpe(OPE_INSERT) {}
	void DUMP( void ) override;

	void RecordInsertion(const CLogicPoint& before, const CLogicPoint& after, int sequence)
	{
		RecordCaret(before, after);
		m_nOrgSeq = sequence;
	}
	template<class Replace> bool Undo(Replace&& replace)
	{
		return replace(&m_cOpeLineData, nullptr, m_nOrgSeq, nullptr);
	}
	template<class Replace> bool Redo(Replace&& replace)
	{
		if (m_cOpeLineData.empty()) return false;
		const bool redraw = replace(nullptr, &m_cOpeLineData, 0, &m_nOrgSeq);
		m_cOpeLineData.clear();
		return redraw;
	}

private:
	COpeLineData m_cOpeLineData;
	int m_nOrgSeq = 0;
};

//!置換
class CReplaceOpe final : public COpe{
public:
	CReplaceOpe() : COpe(OPE_REPLACE) {}

	void RecordReplacement(const CLogicPoint& from, const CLogicPoint& to,
	                       const CLogicPoint& after, int sequence, COpeLineData removed)
	{
		RecordCaret(from, after);
		m_ptCaretPos_PHY_To = to;
		m_nOrgInsSeq = sequence;
		m_pcmemDataDel = std::move(removed);
	}
	const CLogicPoint& RemovalEnd() const noexcept { return m_ptCaretPos_PHY_To; }

	template<class Replace> bool Undo(Replace&& replace)
	{
		const bool redraw = replace(&m_pcmemDataIns, &m_pcmemDataDel, m_nOrgInsSeq, &m_nOrgDelSeq);
		m_pcmemDataDel.clear();
		return redraw;
	}
	template<class Replace> bool Redo(Replace&& replace)
	{
		const bool redraw = replace(&m_pcmemDataDel, &m_pcmemDataIns, m_nOrgDelSeq, &m_nOrgInsSeq);
		m_pcmemDataIns.clear();
		return redraw;
	}

private:
	CLogicPoint m_ptCaretPos_PHY_To{ CLogicInt(0), CLogicInt(0) };
	COpeLineData m_pcmemDataIns;
	COpeLineData m_pcmemDataDel;
	int m_nOrgInsSeq = 0;
	int m_nOrgDelSeq = 0;
};

//!キャレット移動
class CMoveCaretOpe final : public COpe{
public:
	CMoveCaretOpe() : COpe(OPE_MOVECARET) { }
	CMoveCaretOpe(const CLogicPoint& ptBefore, const CLogicPoint& ptAfter)
	: COpe(OPE_MOVECARET)
	{
		RecordCaret(ptBefore, ptAfter);
	}
	explicit CMoveCaretOpe(const CLogicPoint& ptCaretPos)
	: COpe(OPE_MOVECARET)
	{
		RecordCaret(ptCaretPos, ptCaretPos);
	}
};
#endif /* SAKURA_COPE_45A75845_2C52_4602_9236_743A423DF1DB_H_ */
