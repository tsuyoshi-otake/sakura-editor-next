/*!	@file
	@brief インポート、エクスポートマネージャ

	@author Uchi
	@date 2010/4/22 新規作成
*/
/*
	Copyright (C) 2010, Uchi, Moca
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CIMPEXPMANAGER_12EC6C8E_1661_485E_8972_A7A9AE419BC8_H_
#define SAKURA_CIMPEXPMANAGER_12EC6C8E_1661_485E_8972_A7A9AE419BC8_H_
#pragma once

#include "cxx/WindowMessage.hpp"
#include "env/CDataProfile.h"
#include "env/CSakuraEnvironment.h"	//env::ShareDataClient
#include "env/DLLSHAREDATA.h"

class CImpExpManager
{
public:
	virtual ~CImpExpManager() = default;

	bool ImportUI(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent);
	bool ExportUI(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent);
	virtual bool ImportAscertain(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent, const std::wstring& sFileName, std::wstring& sErrMsg);
	virtual bool Import(const std::wstring& sFileName, std::wstring& sErrMsg) = 0;
	virtual bool Export(const std::wstring& sFileName, std::wstring& sErrMsg) = 0;
	// ファイル名の初期値を設定
	void SetBaseName(const std::wstring& sBase);
	[[nodiscard]] const std::wstring& GetFileName() const noexcept { return m_sOriginName; }

protected:
	// デフォルト拡張子の取得(「*.txt」形式)
	virtual const WCHAR* GetDefaultExtension();
	// デフォルト拡張子の取得(「txt」形式)
	virtual const wchar_t* GetOriginExtension();

private:
	std::wstring m_sOriginName;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          タイプ別設定                       //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpType : public CImpExpManager, private env::ShareDataClient
{
public:
	// Constructor
	CImpExpType( int nIdx, STypeConfig& types, cxx::WindowMessage::Handle hwndList )
		: m_nIdx( nIdx )
		, m_Types( types )
		, m_hwndList( hwndList )
	{
	}

	bool ImportAscertain( HINSTANCE, cxx::WindowMessage::Handle, const std::wstring&, std::wstring& ) override;
	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.ini"; }
	const wchar_t* GetOriginExtension() override	{ return L"ini"; }

	bool	IsAddType() const noexcept { return m_bAddType; }

private:
	// インターフェース用
	int 			m_nIdx;
	STypeConfig&	m_Types;
	const cxx::WindowMessage::Handle m_hwndList;

	// 内部使用
	int				m_nColorType = -1;
	std::wstring 	m_sColorFile;
	bool			m_bAddType = false;
	CDataProfile	m_cProfile;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          カラー                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpColors : public CImpExpManager
{
public:
	// Constructor
	explicit CImpExpColors( ColorInfo * psColorInfoArr )
		: m_ColorInfoArr( psColorInfoArr )
	{
	}

	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.col"; }
	const wchar_t* GetOriginExtension() override	{ return L"col"; }

private:
	ColorInfo*		m_ColorInfoArr;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                    正規表現キーワード                       //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpRegex : public CImpExpManager
{
public:
	// Constructor
	explicit CImpExpRegex( STypeConfig& types )
		: m_Types( types )
	{
	}

	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.rkw"; }
	const wchar_t* GetOriginExtension() override	{ return L"rkw"; }

private:
	STypeConfig&	m_Types;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     キーワードヘルプ                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpKeyHelp : public CImpExpManager
{
public:
	// Constructor
	explicit CImpExpKeyHelp( STypeConfig& types )
		: m_Types( types )
	{
	}

	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.txt"; }
	const wchar_t* GetOriginExtension() override	{ return L"txt"; }

private:
	STypeConfig&	m_Types;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     キー割り当て                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpKeybind : public CImpExpManager
{
public:
	// Constructor
	explicit CImpExpKeybind( CommonSetting& common )
		: m_Common( common )
	{
	}

	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.key"; }
	const wchar_t* GetOriginExtension() override	{ return L"key"; }

private:
	CommonSetting&		m_Common;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     カスタムメニュー                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpCustMenu : public CImpExpManager
{
public:
	// Constructor
	explicit CImpExpCustMenu( CommonSetting& common )
		: m_Common( common )
	{
	}

	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.mnu"; }
	const wchar_t* GetOriginExtension() override	{ return L"mnu"; }

private:
	CommonSetting&		m_Common;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     強調キーワード                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpKeyWord : public CImpExpManager
{
public:
	// Constructor
	CImpExpKeyWord( CommonSetting& common, int nKeyWordSetIdx, bool& bCase )
		: m_Common( common )
		, m_nIdx( nKeyWordSetIdx )
		, m_bCase( bCase )
	{
	}

	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.kwd"; }
	const wchar_t* GetOriginExtension() override	{ return L"kwd"; }

private:
	CommonSetting&		m_Common;
	int 				m_nIdx;
	bool&				m_bCase;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     メインメニュー                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpMainMenu : public CImpExpManager
{
public:
	// Constructor
	explicit CImpExpMainMenu( CommonSetting& common )
		: m_Common( common )
	{
	}

	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.ini"; }
	const wchar_t* GetOriginExtension() override	{ return L"ini"; }

private:
	CommonSetting&		m_Common;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     メインメニュー                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CImpExpFileTree : public CImpExpManager
{
public:
	// Constructor
	explicit CImpExpFileTree( std::vector<SFileTreeItem>& items )
		: m_aFileTreeItems( items )
	{
	}

	bool Import( const std::wstring&, std::wstring& ) override;
	bool Export( const std::wstring&, std::wstring& ) override;
	static void IO_FileTreeIni( CDataProfile&, std::vector<SFileTreeItem>& );

	// デフォルト拡張子の取得
	const WCHAR* GetDefaultExtension() override	{ return L"*.ini"; }
	const wchar_t* GetOriginExtension() override	{ return L"ini"; }

private:
	std::vector<SFileTreeItem>&		m_aFileTreeItems;
};

#endif /* SAKURA_CIMPEXPMANAGER_12EC6C8E_1661_485E_8972_A7A9AE419BC8_H_ */
