/*!	@file
	@brief アウトライン解析  データ要素

	@author Norio Nakatani
	@date	1998/06/23 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2003, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CFUNCINFO_9A6DFB84_EFEE_4E20_8E60_9F6F4D83B93C_H_
#define SAKURA_CFUNCINFO_9A6DFB84_EFEE_4E20_8E60_9F6F4D83B93C_H_
#pragma once

class CFuncInfo;

#include "mem/CMemory.h"
#include "mem/CNativeW.h"

// CDlgFuncList::SetTree()用 m_Info
#define FUNCINFO_INFOMASK	0xFFFF
//	2003.06.27 Moca
#define FUNCINFO_NOCLIPTEXT 0x10000

//! アウトライン解析  データ要素
//@date 2002.04.01 YAZAKI 深さ導入
class CFuncInfo {
	public:
		CFuncInfo(CLogicInt line, CLogicInt column, CLayoutInt layoutLine, CLayoutInt layoutColumn,
			const WCHAR* name, const WCHAR* file, int info, int depth = 0);
		~CFuncInfo();	/* CFuncInfoクラス消滅 */

		//! クリップボードに追加する要素か？
		//	2003.06.27 Moca
		inline bool IsAddClipText( void ) const{
			return ( FUNCINFO_NOCLIPTEXT != ( m_nInfo & FUNCINFO_NOCLIPTEXT ) );
		}

		// 解析結果は深さを含めて構築時に確定し、公開後は変更しない。
		const CLogicInt	m_nFuncLineCRLF;	/*!< 関数のある行(CRLF単位) */
		const CLayoutInt	m_nFuncLineLAYOUT;	/*!< 関数のある行(折り返し単位) */
		const CLogicInt	m_nFuncColCRLF;		/*!< 関数のある桁(CRLF単位) */
		const CLayoutInt	m_nFuncColLAYOUT;	/*!< 関数のある桁(折り返し単位) */
		const CNativeW	m_cmemFuncName;	/*!< 関数名 */
		const CNativeW	m_cmemFileName;	/*!< ファイル名 */
		const int			m_nInfo;		/*!< 付加情報 */
		const int			m_nDepth;		/*!< 深さ */
};
#endif /* SAKURA_CFUNCINFO_9A6DFB84_EFEE_4E20_8E60_9F6F4D83B93C_H_ */
