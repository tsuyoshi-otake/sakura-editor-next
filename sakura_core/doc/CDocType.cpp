/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "CDocType.h"
#include <sakura/uri/UriIdentity.h>
#include "CEditDoc.h"
#include "window/CEditWnd.h"
#include "view/colors/CColorStrategy.h"
#include "view/figures/CFigureManager.h"
#include "env/DLLSHAREDATA.h"

std::wstring_view CDocType::LanguageResourceIdentity() const noexcept
{
	if (m_pcDocRef->IsRemoteDocument()) return m_pcDocRef->GetRemoteResourceUri();
	return m_pcDocRef->m_cDocFile.GetFilePath();
}

std::wstring CDocType::LanguageFileName() const
{
	if (!m_pcDocRef->IsRemoteDocument()) return m_pcDocRef->m_cDocFile.GetFilePath();
	const auto uri = platform::uri::Uri::Parse(m_pcDocRef->GetRemoteResourceUri());
	if (!uri || uri.Value()->Scheme() != L"vscode-remote") return {};
	const auto& path = uri.Value()->Path();
	return std::wstring(path.substr(path.rfind(L'/') + 1));
}

CTypeConfig CDocType::InferDocumentType() const
{
	const auto name = LanguageFileName();
	if (name.empty() && m_pcDocRef->IsRemoteDocument()) return CTypeConfig(0);
	return CDocTypeManager().GetDocumentTypeOfPath(name.c_str());
}

std::optional<EOutlineType> CDocType::ResolveOutlineType(EOutlineType requested) const
{
	const bool remote = m_pcDocRef->IsRemoteDocument();
	if (requested == OUTLINE_DEFAULT) {
		requested = m_typeConfig.Outline().DefaultParser();
		if (requested == OUTLINE_C_CPP) return GetCLangOutlineType(LanguageFileName().c_str());
	}
	if (!remote) return requested;

	// Only these parsers operate directly on the current document or its
	// immutable snapshot. Unknown IDs must not fall through to a local plugin.
	switch (requested) {
	case OUTLINE_C_CPP: return GetCLangOutlineType(LanguageFileName().c_str());
	case OUTLINE_C: case OUTLINE_CPP: case OUTLINE_JAVA: case OUTLINE_TEXT:
	case OUTLINE_PLSQL: case OUTLINE_COBOL: case OUTLINE_ASM: case OUTLINE_PERL:
	case OUTLINE_VB: case OUTLINE_WZTXT: case OUTLINE_HTML: case OUTLINE_TEX:
	case OUTLINE_PYTHON: case OUTLINE_ERLANG: case OUTLINE_XML: case OUTLINE_BOOKMARK:
		return requested;
	default:
		return std::nullopt;
	}
}

CDocType::CDocType(CEditDoc* pcDoc)
: m_pcDocRef(pcDoc)
, m_nSettingType( 0 )			// Sep. 11, 2002 genta
, m_typeConfig( legacy::shareddata::RequireSharedDataCapabilities().Settings().DefaultType() )
, m_nSettingTypeLocked( false )	//	設定値変更可能フラグ
{
}

//! 文書種別の設定
void CDocType::SetDocumentType(CTypeConfig type, bool force, bool bTypeOnly )
{
	if( !m_nSettingTypeLocked || force ){
		m_nSettingType = type;
		if( false == CDocTypeManager().GetTypeConfig( m_nSettingType, m_typeConfig ) ){
			// 削除されてる/不正
			m_nSettingType = InferDocumentType();
			CDocTypeManager().GetTypeConfig( m_nSettingType, m_typeConfig );
		}
		if( bTypeOnly ) return;	// bTypeOnly == true は特殊ケース（一時利用）に限定
		UnlockDocumentType();
	}else{
		// データは更新しておく
		CTypeConfig temp = CDocTypeManager().GetDocumentTypeOfId( m_typeConfig.Id() );
		if( temp.IsValidType() ){
			m_nSettingType = temp;
			CDocTypeManager().GetTypeConfig( m_nSettingType, m_typeConfig );
		}else{
			m_nSettingType = type;
			if( false == CDocTypeManager().GetTypeConfig( m_nSettingType, m_typeConfig ) ){
				m_nSettingType = InferDocumentType();
				CDocTypeManager().GetTypeConfig( m_nSettingType, m_typeConfig );
			}
		}
		if( bTypeOnly ) return;
	}

	// タイプ別設定更新を反映
	CColorStrategyPool::getInstance()->OnChangeSetting();
	CFigureManager::getInstance()->OnChangeSetting();
	this->SetDocumentIcon();	// Sep. 11, 2002 genta
	m_pcDocRef->SetBackgroundImage();
}

void CDocType::SetDocumentTypeIdx( int id, bool force )
{
	int setId = m_typeConfig.Id();
	if( !m_nSettingTypeLocked || force ){
		if( id != -1 ){
			setId = id;
		}
	}
	CTypeConfig temp = CDocTypeManager().GetDocumentTypeOfId( setId );
	if( temp.IsValidType() ){
		m_nSettingType = temp;
		m_typeConfig.SetIdentity(temp.GetIndex(), setId);
	}
}
/*!
	アイコンの設定
	
	タイプ別設定に応じてウィンドウアイコンをファイルに関連づけられた物，
	または標準のものに設定する．
	
	@author genta
	@date 2002.09.10
*/
void CDocType::SetDocumentIcon()
{
	if( m_pcDocRef->IsGrepMode() )	// Grepモードの時はアイコンを変更しない
		return;
	
	HICON	hIconBig, hIconSmall;
	const auto& editWnd = m_pcDocRef->RequireEditorWindow();
	if( this->GetDocumentAttribute().UsesDocumentIcon() )
		editWnd.GetRelatedIcon( m_pcDocRef->m_cDocFile.GetFilePath(), &hIconBig, &hIconSmall );
	else
		editWnd.GetDefaultIcon( &hIconBig, &hIconSmall );

	editWnd.SetWindowIcon( hIconBig, ICON_BIG );
	editWnd.SetWindowIcon( hIconSmall, ICON_SMALL );
}
