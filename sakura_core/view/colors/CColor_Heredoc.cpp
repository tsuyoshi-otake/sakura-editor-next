/*! @file */
/*
	Copyright (C) 2011, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "view/CEditView.h" // SColorStrategyInfo
#include "CColor_Heredoc.h"
#include "doc/layout/CLayout.h"

class CLayoutColorHeredocInfo : public CLayoutColorInfo{
public:
	explicit CLayoutColorHeredocInfo(const std::wstring& id) : m_id(id) {}
	const std::wstring m_id;
	bool IsEqual(const CLayoutColorInfo* p) const override{
		if( !p ){
			return false;
		}
		const CLayoutColorHeredocInfo* info = dynamic_cast<const CLayoutColorHeredocInfo*>(p);
		if( info == nullptr ){
			return false;
		}
		return info->m_id == this->m_id;
	}
};

void CColor_Heredoc::SetStrategyColorInfo(const CLayoutColorInfo* colorInfo)
{
	if( colorInfo ){
		const CLayoutColorHeredocInfo* info = dynamic_cast<const CLayoutColorHeredocInfo*>(colorInfo);
		if( info == nullptr ){
			return;
		}
		m_id = info->m_id;
		m_nSize = m_id.size();
	}
}

std::unique_ptr<CLayoutColorInfo> CColor_Heredoc::GetStrategyColorInfo() const
{
	return std::make_unique<CLayoutColorHeredocInfo>(m_id);
}

bool CColor_Heredoc::BeginColor(const CStringRef& cStr, int nPos)
{
	if(!cStr.IsValid())return false;

	// ヒアドキュメント
	// <<<HEREDOC_ID
	// ...
	// HEREDOC_ID
	if( m_pTypeData->Syntax().HeredocType() == HEREDOC_PHP
	 && cStr.At(nPos) == '<' && nPos + 3 < cStr.GetLength()
	 && wmemcmp(cStr.GetPtr() + nPos + 1, L"<<", 2) == 0
	){
		// <<<[ \t]*((['"][_A-Za-z0-9]+['"])|[_A-Za-z0-9]+)[\r\n]+
		const int length = cStr.GetLength();
		int nPosIdStart = nPos + 3;
		for(; nPosIdStart < length; nPosIdStart++ ){
			if(cStr[nPosIdStart] != L'\t' && cStr[nPosIdStart] != L' '){
				break;
			}
		}
		wchar_t quote = L'\0';
		if( !(nPosIdStart < length) ){
			return false;
		}
		if (cStr[nPosIdStart] == L'\'' || cStr[nPosIdStart] == L'"') {
			quote = cStr[nPosIdStart];
			nPosIdStart++;
		}
		int i = nPosIdStart;
		for(; i < length; i++ ){
			if( !(WCODE::IsAZ(cStr[i]) || WCODE::Is09(cStr[i]) || cStr[i] == L'_') ){
				break;
			}
		}
		if( nPosIdStart == i ){
			return false;
		}
		const int k = i;
		if( quote != L'\0' ){
			if( i < length && cStr[i] == quote ){
				i++;
			}else{
				return false;
			}
		}
		if( i < length && IsLineDelimiter(cStr[i]) ){
			m_id = std::wstring(cStr.GetPtr()+nPosIdStart, k - nPosIdStart);
			m_nSize = m_id.size();
			this->m_nCOMMENTEND = length;
			return true;
		}
	}
	return false;
}

bool CColor_Heredoc::EndColor(const CStringRef& cStr, int nPos)
{
	if (!m_nCOMMENTEND) {
		const auto length = static_cast<size_t>(cStr.GetLength());
		if( m_pTypeData->Syntax().HeredocType() == HEREDOC_PHP
		 && nPos == 0 && m_nSize <= length
		 && wmemcmp(cStr.GetPtr(), m_id.data(), m_nSize) == 0 ){
			const auto remaining = length - m_nSize;
			if (remaining == 0  // ID at EOF
				|| (remaining >= 2 && cStr[m_nSize] == L';' && IsLineDelimiter(cStr[m_nSize + 1]))  // ID;
				|| IsLineDelimiter(cStr[m_nSize])) {  // ID
				m_nCOMMENTEND = m_nSize;
				return false;
			}
		}
		m_nCOMMENTEND = length;
	}
	else if (nPos == m_nCOMMENTEND) {
		return true;
	}
	return false;
}
