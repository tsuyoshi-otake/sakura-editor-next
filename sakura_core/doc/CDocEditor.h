/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CDOCEDITOR_87202DA6_D60E_4235_AD2F_02507F4E101A_H_
#define SAKURA_CDOCEDITOR_87202DA6_D60E_4235_AD2F_02507F4E101A_H_
#pragma once

#include "doc/CDocListener.h"
#include "cmd/COpeBuf.h"

#include <memory>
#include <string_view>

class CEditDoc;
class CDocLineMgr;
class CNativeW;

class CDocEditor : public CDocListenerEx{
public:
	explicit CDocEditor(CEditDoc& document);
	~CDocEditor() override;

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         イベント                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//ロード前後
	void OnBeforeLoad(SLoadInfo* sLoadInfo) override;
	void OnAfterLoad(const SLoadInfo& sLoadInfo) override;

	//セーブ前後
	void OnAfterSave(const SSaveInfo& sSaveInfo) override;

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           状態                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//	Jan. 22, 2002 genta Modified Flagの設定
	void SetModified( bool flag, bool redraw);
	//! ファイルが修正中かどうか
	bool IsModified() const { return m_bIsDocModified; }

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           設定                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//	Nov. 20, 2000 genta
	void SetImeMode(int mode);	//	IME状態の設定

	//	May 15, 2000 genta
	CEol  GetNewLineCode() const { return m_cNewLineCode; }
	void  SetNewLineCode( EEolType t ) noexcept { m_cNewLineCode = t; }
	void  SetNewLineCode( const CEol& cEol ) noexcept { SetNewLineCode( cEol.GetType() ); }

	//	Oct. 2, 2005 genta 挿入モードの設定
	bool IsInsMode() const { return m_bInsMode; }
	void SetInsMode(bool mode) { m_bInsMode = mode; }

	//! Undo(元に戻す)可能な状態か？ */
	bool IsEnableUndo( void ) const
	{
		return m_cOpeBuf.IsEnableUndo();
	}

	//! Redo(やり直し)可能な状態か？
	bool IsEnableRedo( void ) const
	{
		return m_cOpeBuf.IsEnableRedo();
	}

	//! クリップボードから貼り付け可能か？
	static bool IsEnablePaste( void );

	// The document owns the blocks. A replay borrows one until the next
	// history mutation and reports the dirty state only on success.
	enum class HistoryStep { Undo, Redo };
	[[nodiscard]] const COpeBuf& History() const noexcept { return m_cOpeBuf; }
	[[nodiscard]] COpeBlk* StepHistory(HistoryStep step, bool& modified);
	void ResetHistory() { m_cOpeBuf.ClearAll(); }
	void RecordSavedRevision() noexcept;
	void InvalidateSavedRevision() noexcept;
	// Applying and rolling back a prepared document are the same exchange.
	// Neither path publishes a redraw before the caller accepts the change.
	void SwapRevertState(COpeBuf& history, EEolType& eol, bool& modified) noexcept;

	// 編集中は文書が操作を所有し、最外の操作完了時にだけ履歴へ渡す。
	COpeBlk* CurrentOperation() const noexcept { return m_operation.get(); }
	COpeBlk& EnsureOperation();
	int FinishOperation();	//!< 履歴に移した操作数。ネスト中または空なら0。
	void ExcludeOperationFromRedraw() noexcept { ++m_redrawExclusions; }
	int RedrawExclusions() const noexcept { return m_redrawExclusions; }
private:
	CEditDoc& m_document;

	CEol 			m_cNewLineCode;				//!< Enter押下時に挿入する改行コード種別
	COpeBuf			m_cOpeBuf;					//!< アンドゥバッファ
	std::unique_ptr<COpeBlk> m_operation;
	int m_redrawExclusions = 0;
	bool			m_bInsMode;					//!< 挿入・上書きモード Oct. 2, 2005 genta
	bool			m_bIsDocModified;
};

class CDocEditAgent{
public:
	explicit CDocEditAgent(CDocLineMgr* pcDocLineMgr) : m_pcDocLineMgr(pcDocLineMgr) { }

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           操作                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//	May 15, 2000 genta
	void AddLineStrX( const wchar_t*, int );	/* 末尾に行を追加 Ver1.5 */
	//! Transfers a decoded line buffer into the logical document without a final copy.
	void AddLineStrXMove(CNativeW* pcData);
	//! Split decoded memory into a detached line list, preserving mixed EOL.
	//! A rejected or throwing append leaves staged lines for the caller to discard.
	[[nodiscard]] bool AppendDecodedLines(std::wstring_view content, std::size_t maxLines = 0);

private:
	CDocLineMgr* m_pcDocLineMgr;
};
#endif /* SAKURA_CDOCEDITOR_87202DA6_D60E_4235_AD2F_02507F4E101A_H_ */
