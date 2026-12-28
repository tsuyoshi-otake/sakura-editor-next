/*!	@file
	@brief ジャック管理クラス

*/
/*
	Copyright (C) 2009, syat
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <algorithm>
#include "plugin/CJackManager.h"

#include "env/CPropertyManager.h"
#include "typeprop/CPropTypes.h"

namespace {

// Only the registrations are per-manager state. Readers of plug-in definitions
// use this process-lifetime catalogue without copying a live plug list.
constexpr JackDef kJackDefinitions[] = {
	{ PP_COMMAND				, PP_COMMAND_STR		},
//		{ PP_INSTALL				, L"Install"			},
//		{ PP_UNINSTALL				, L"Uninstall"			},
//		{ PP_APP_START				, L"AppStart"			},
//		{ PP_APP_END				, L"AppEnd"				},
	{ PP_EDITOR_START			, L"EditorStart"		},
	{ PP_EDITOR_END				, L"EditorEnd"			},
	{ PP_DOCUMENT_OPEN			, L"DocumentOpen"		},
	{ PP_DOCUMENT_CLOSE			, L"DocumentClose"		},
	{ PP_DOCUMENT_BEFORE_SAVE	, L"DocumentBeforeSave"	},
	{ PP_DOCUMENT_AFTER_SAVE	, L"DocumentAfterSave"	},
	{ PP_OUTLINE				, L"Outline"			},
	{ PP_SMARTINDENT			, L"SmartIndent"		},
	{ PP_COMPLEMENT				, L"Complement"			},
	{ PP_COMPLEMENTGLOBAL		, L"ComplementGlobal"	},
};
static_assert(std::size(kJackDefinitions) == PP_BUILTIN_JACK_COUNT);
constexpr bool JackDefinitionsFollowIdOrder() noexcept
{
	for (size_t index = 0; index < std::size(kJackDefinitions); ++index) {
		if (kJackDefinitions[index].ppId != static_cast<EJack>(index)) return false;
	}
	return true;
}
static_assert(JackDefinitionsFollowIdOrder());

CPlug* FindCommand(const CPlug::Array& commands, int id)
{
	const auto match = std::ranges::find_if(commands, [id](const CPlug* plug) {
		return plug->GetFunctionCode() == id;
	});
	return match == commands.end() ? nullptr : *match;
}

} // namespace

std::span<const JackDef> CJackManager::GetJackDef() noexcept
{
	return kJackDefinitions;
}

//プラグをジャックに関連付ける
ERegisterPlugResult CJackManager::RegisterPlug(
	std::wstring_view pszJack,
	CPlug* plug
)
{
	EJack ppId = GetJackFromName( pszJack );
	if( ppId == PP_NONE ){
		return PPMGR_INVALID_NAME;
	}

	//機能IDの昇順になるようにプラグを登録する
	auto& plugs = m_plugs[ppId];
	if (const auto plugid = plug->GetFunctionCode();
		plugs.empty() || plugs.back()->GetFunctionCode() < plugid) {
		// 末尾に追加
		plugs.push_back( plug );
	} else if (const auto it = std::ranges::find_if(plugs, [plugid] (const CPlug* p) { return plugid < p->GetFunctionCode(); }); it != plugs.end()) {
		// 見付かった位置に挿入
		const auto index = std::distance(plugs.begin(), it);
				plugs.insert( plugs.begin() + index, plug );
	}

	switch( ppId ){
	case PP_OUTLINE:					//アウトライン解析方法を追加
		{
			int nMethod = CPlug::GetOutlineType( plug->GetFunctionCode() );	// 2011/8/20 syat プラグ複数化のためGetOutlineType仕様変更// 2010/5/1 Uchi 関数化
			CPropTypesScreen::AddOutlineMethod( nMethod, plug->m_sLabel.c_str() );
		}
		break;
	case PP_SMARTINDENT:				//スマートインデント方法を追加
		{
			int nMethod = CPlug::GetSmartIndentType( plug->GetFunctionCode() );	// 2011/8/20 syat プラグ複数化のためGetOutlineType仕様変更// 2010/5/1 Uchi 関数化
			CPropTypesScreen::AddSIndentMethod( nMethod, plug->m_sLabel.c_str() );
		}
		break;
	case PP_COMPLEMENT:
		{
			int nMethod = CPlug::GetPluginFunctionCode( plug->m_cPlugin.m_id, 0 );
			CPropTypesSupport::AddHokanMethod( nMethod, plug->m_sLabel.c_str() );
		}
		break;
	default:
		break;
	}
	return PPMGR_REG_OK;
}

//プラグの関連付けを解除する
bool CJackManager::UnRegisterPlug(
	std::wstring_view pszJack,
	const CPlug* plug
)
{
	const EJack ppId = GetJackFromName( pszJack );
	if (ppId == PP_NONE) return false;

	switch( ppId ){
	case PP_OUTLINE:					//アウトライン解析方法を追加
		{
			int nMethod = CPlug::GetOutlineType( plug->GetFunctionCode() );
			CPropTypesScreen::RemoveOutlineMethod( nMethod, plug->m_sLabel.c_str() );
		}
		break;
	case PP_SMARTINDENT:				//スマートインデント方法を追加
		{
			int nMethod = CPlug::GetSmartIndentType( plug->GetFunctionCode() );
			CPropTypesScreen::RemoveSIndentMethod( nMethod, plug->m_sLabel.c_str() );
		}
		break;
	case PP_COMPLEMENT:
		{
			int nMethod = CPlug::GetPluginFunctionCode( plug->m_cPlugin.m_id, 0 );
			CPropTypesSupport::RemoveHokanMethod( nMethod, plug->m_sLabel.c_str() );
		}
		break;
	default:
		break;
	}

	for( unsigned int index=0; index<m_plugs[ppId].size(); index++ ){
		if( m_plugs[ppId][index] == plug ){
			m_plugs[ppId].erase( m_plugs[ppId].begin() + index );
			break;
		}
	}

	return true;
}

//ジャック名をジャック番号に変換する
EJack CJackManager::GetJackFromName(std::wstring_view sName)
{
	const auto definitions = GetJackDef();
	const auto match = std::ranges::find_if(definitions, [sName](const JackDef& jack) {
		return jack.szName == sName;
	});
	return match == definitions.end() ? PP_NONE : match->ppId;
}

//利用可能なプラグを検索する
bool CJackManager::GetUsablePlug(
	EJack			jack,		//!< [in] ジャック番号
	PlugId			plugId,		//!< [in] プラグID
	CPlug::Array*	plugs		//!< [out] 利用可能プラグのリスト
)
{
	for( auto it = m_plugs[jack].begin(); it != m_plugs[jack].end(); it++ ){
		if( plugId == 0 || plugId == (*it)->GetFunctionCode() ){
			plugs->push_back( *it );
		}
	}
	return true;
}

//プラグインを列挙して呼び出し
void CJackManager::InvokePlugins(EJack jack, CEditView* view)
{
	CPlug::Array plugs;
	CWSHIfObj::List params;
	GetUsablePlug( jack, 0, &plugs );
	for (auto* plug : plugs) {
		plug->Invoke(view, params);
	}
}

//プラグインコマンドの機能番号を返す
EFunctionCode CJackManager::GetCommandCode( int index ) const
{
	const auto& commands = m_plugs[PP_COMMAND];

	if( (unsigned int)index < commands.size() ){
		return ( commands[index] )->GetFunctionCode();
	}else{
		return F_INVALID;
	}
}

//プラグインコマンドの名前を返す
int CJackManager::GetCommandName( int funccode, WCHAR* buf, int size ) const
{
	const auto* command = FindCommand(GetPlugs(PP_COMMAND), funccode);
	if (!command) return -1;
	auto_strcpy_s(buf, size, command->m_sLabel);
	return 1;
}

//プラグインコマンドの数を返す
int CJackManager::GetCommandCount() const noexcept
{
	return int(m_plugs[PP_COMMAND].size());
}

//IDに合致するコマンドプラグを返す
CPlug* CJackManager::GetCommandById( int id ) const
{
	if (auto* command = FindCommand(GetPlugs(PP_COMMAND), id)) return command;
	assert_warning(false);	//IDに合致するプラグが登録されていない
	return nullptr;
}

//プラグを返す
const CPlug::Array& CJackManager::GetPlugs( EJack jack ) const
{
	return m_plugs[jack];
}
