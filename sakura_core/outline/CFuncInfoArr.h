/*!	@file
	@brief アウトライン解析 データ配列

	@author Norio Nakatani
	@date	1998/06/23 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CFUNCINFOARR_6E07CB18_7314_42F8_BA10_7C20E5ADCB76_H_
#define SAKURA_CFUNCINFOARR_6E07CB18_7314_42F8_BA10_7C20E5ADCB76_H_
#pragma once

class CFuncInfo;
#include <string>
#include <map>
#include <memory>
#include <vector>
#include "util/design_template.h"
#include "basis/SakuraBasis.h"
#include "basis/CMyString.h"

// 標準的な付加情報定数
#define FL_OBJ_DEFINITION	0	// 親クラスの定義位置
#define FL_OBJ_DECLARE		1	// 関数プロトタイプ宣言
#define FL_OBJ_FUNCTION		2	// 関数
#define FL_OBJ_CLASS		3	// クラス
#define FL_OBJ_STRUCT		4	// 構造体
#define FL_OBJ_ENUM			5	// 列挙体
#define FL_OBJ_UNION		6	// 共用体
#define FL_OBJ_NAMESPACE	7	// 名前空間
#define FL_OBJ_INTERFACE	8	// インターフェース
#define FL_OBJ_GLOBAL		9	// グローバル（組み込み解析では使用しない）
#define FL_OBJ_ELEMENT_MAX	30	// プラグインで追加可能な定数の上限

//! アウトライン解析 データ配列
class CFuncInfoArr {
public:
	CFuncInfoArr();	/* CFuncInfoArrクラス構築 */
	~CFuncInfoArr();	/* CFuncInfoArrクラス消滅 */
	// 追加で既存要素の参照は無効にならない。Empty または所有者の破棄で失効する。
	const CFuncInfo* GetAt(size_t nIdx) const noexcept;
	// 挿入に失敗した場合も渡された要素を解放し、既存の要素を維持する。
	void AppendData(std::unique_ptr<CFuncInfo> entry);
	void AppendData(CLogicInt line, CLogicInt column, CLayoutInt layoutLine, CLayoutInt layoutColumn,
		const WCHAR* name, const WCHAR* file, int info, int depth = 0);
	// 行単位の解析では先頭桁を使う。未変換のレイアウト位置は (0, 0)。
	void AppendData(CLogicInt line, CLayoutInt layoutLine, const WCHAR* name, int info, int depth = 0)
	{
		AppendData(line, CLogicInt(1), layoutLine, CLayoutInt(1), name, nullptr, info, depth);
	}
	void AppendDataLogical(CLogicInt line, const WCHAR* name, int info, int depth = 0)
	{
		AppendData(line, CLogicInt(1), CLayoutInt(0), CLayoutInt(0), name, nullptr, info, depth);
	}
	int GetNum() const noexcept { return static_cast<int>(m_funcInfoArr.size()); }
	void Empty( void );
	void DUMP( void );
	void SetAppendText( int info, std::wstring s, bool overwrite );
	std::wstring GetAppendText(int info) const;
	int AppendTextLenMax() const noexcept { return m_nAppendTextLenMax; }

	void SetSourcePath(const WCHAR* path) { m_szFilePath = path; }
	const WCHAR* SourcePath() const { return m_szFilePath.c_str(); }

private:
	SFilePath	m_szFilePath;	/*!< 解析対象ファイル名 */
	std::vector<std::unique_ptr<CFuncInfo>>	m_funcInfoArr;	/*!< 配列 */
	std::map<int, std::wstring>	m_AppendTextArr;	// 追加文字列のリスト
	int			m_nAppendTextLenMax = 0;

	DISALLOW_COPY_AND_ASSIGN(CFuncInfoArr);
};
#endif /* SAKURA_CFUNCINFOARR_6E07CB18_7314_42F8_BA10_7C20E5ADCB76_H_ */
