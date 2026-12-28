/*!	@file
	@brief プラグイン管理クラス

*/
/*
	Copyright (C) 2009, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "cxx/ResourceHolder.hpp"
#include <algorithm>
#include <span>
#include "env/DLLSHAREDATA.h"
#include "plugin/CPluginManager.h"
#include "plugin/CJackManager.h"
#include "plugin/CWSHPlugin.h"
#include "plugin/CDllPlugin.h"
#include "util/module.h"
#include "io/CZipFile.h"
#include "CSelectLang.h"

//コンストラクタ
CPluginManager::CPluginManager()
{
	//pluginsフォルダーの場所を取得
	WCHAR szPluginPath[_MAX_PATH];
	GetInidir( szPluginPath, L"plugins\\" );	//iniと同じ階層のpluginsフォルダーを検索
	m_sBaseDir.append(szPluginPath);

	//Exeフォルダー配下pluginsフォルダーのパスを取得
	WCHAR	szPath[_MAX_PATH];
	WCHAR	szFolder[_MAX_PATH];
	WCHAR	szFname[_MAX_PATH];

	::GetModuleFileName( nullptr, szPath, int(std::size(szPath))	);
	SplitPath_FolderAndFile(szPath, szFolder, szFname);
	Concat_FolderAndFile(szFolder, L"plugins\\", szPluginPath);

	m_sExePluginDir.append(szPluginPath);
}

//全プラグインを解放する
void CPluginManager::UnloadAllPlugin()
{
	for (const auto& plugin : m_plugins) {
		UnRegisterPlugin(plugin.get());
	}
	m_plugins.clear();
}

namespace {

// Prompts may run nested UI. Keep the page, its draft plugin table and the
// cancellation decision local to one search or explicit archive selection.
class PluginInstallation final {
public:
	PluginInstallation(CommonSetting& common, cxx::WindowMessage::Handle owner,
		const std::wstring& base, const std::wstring& executable)
		: m_plugins(common.m_sPlugin.m_PluginTable)
		, m_owner(owner), m_base(base), m_executable(executable) {}

	bool Search();
	bool InstallSelected(const std::wstring& archive);

private:
	enum class Source { Search, Selection };
	// モーダル応答や展開処理から戻る度に確認し、破棄された親へは再接続しない。
	[[nodiscard]] bool OwnerAvailable() noexcept
	{
		if (!m_owner) return true;
		if (!::IsWindow(m_owner)) m_ownerClosed = true;
		return !m_ownerClosed;
	}
	[[nodiscard]] bool CanScan() noexcept { return !m_cancelled && OwnerAvailable(); }
	[[nodiscard]] bool HasFolder(const wchar_t* name) const
	{
		return std::any_of(m_plugins.begin(), m_plugins.end(), [name](const PluginRec& record) {
			return wmemicmp(name, record.m_szName) == 0;
		});
	}

	[[nodiscard]] bool BaseExists() const
	{
		WIN32_FIND_DATAW data{};
		const auto find = ::FindFirstFileW((m_base + L"*").c_str(), &data);
		if (find == INVALID_HANDLE_VALUE) return false;
		::FindClose(find);
		return true;
	}

	template<typename Visit>
	bool Scan(const std::wstring& pattern, Visit visit)
	{
		if (!CanScan()) return false;
		WIN32_FIND_DATAW entry{};
		const auto first = ::FindFirstFileW(pattern.c_str(), &entry);
		if (first == INVALID_HANDLE_VALUE) return false;
		cxx::ResourceHolder<&::FindClose> find(first);
		bool found = false;
		do {
			if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) found |= visit(entry);
		} while (CanScan() && ::FindNextFileW(find.get(), &entry));
		return found;
	}

	bool ScanDirectories(const std::wstring& directory);
	bool ScanArchives(const std::wstring& directory);
	bool InstallArchive(const std::wstring& archive, const std::wstring& displayName, Source source);
	int Register(const wchar_t* name, std::wstring& error, bool update);

	std::span<PluginRec, MAX_PLUGIN> m_plugins;
	const cxx::WindowMessage::Handle m_owner;
	const std::wstring& m_base;
	const std::wstring& m_executable;
	bool m_cancelled = false;
	bool m_ownerClosed = false;
};

bool PluginInstallation::Search()
{
	if (!OwnerAvailable()) return false;
	CZipFile zip;
	if (!BaseExists() && !::CreateDirectoryW(m_base.c_str(), nullptr)) {
		InfoMessage(m_owner, L"%s", LS(STR_PLGMGR_FOLDER));
		return true;
	}

	// Check unpacked folders before archives. Cancellation applies across
	// both roots, even when the first search already found a plugin.
	bool found = ScanDirectories(m_base);
	if (m_base != m_executable) found |= ScanDirectories(m_executable);
	if (zip.IsOk()) {
		found |= ScanArchives(m_base);
		if (m_base != m_executable) found |= ScanArchives(m_executable);
	}
	if (!OwnerAvailable()) return false;
	if (m_cancelled) {
		InfoMessage(m_owner, L"%s", LS(STR_PLGMGR_CANCEL));
	} else if (!found) {
		InfoMessage(m_owner, L"%s", LS(STR_PLGMGR_NEWPLUGIN));
	}
	return true;
}

bool PluginInstallation::ScanDirectories(const std::wstring& directory)
{
	return Scan(directory + L"*", [&](const WIN32_FIND_DATAW& entry) {
		const auto* name = entry.cFileName;
		if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			|| wcscmp(name, L".") == 0 || wcscmp(name, L"..") == 0
			|| wmemicmp(name, L"unuse") == 0 || HasFolder(name)) return false;
		if (!IsFileExists((directory + name + L"\\" + PII_FILENAME).c_str(), true)) return false;
		const int answer = Select3Message(m_owner, LS(STR_PLGMGR_INSTALL), name);
		if (answer == IDCANCEL) {
			m_cancelled = true;
		} else if (answer == IDYES && OwnerAvailable()) {
			std::wstring error;
			if (Register(name, error, false) < 0 && OwnerAvailable()) {
				WarningMessage(m_owner, LS(STR_PLGMGR_INSTALL_ERR), name, error.c_str());
			}
		}
		return true;
	});
}

bool PluginInstallation::ScanArchives(const std::wstring& directory)
{
	return Scan(directory + L"*.zip", [&](const WIN32_FIND_DATAW& entry) {
		if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
		return InstallArchive(directory + entry.cFileName, entry.cFileName, Source::Search);
	});
}

bool PluginInstallation::InstallSelected(const std::wstring& archive)
{
	if (!OwnerAvailable()) return false;
	CZipFile zip;
	if (!zip.IsOk()) {
		InfoMessage(m_owner, L"%s", LS(STR_PLGMGR_ERR_ZIP));
		return false;
	}
	if (!BaseExists()) {
		if (m_base == m_executable) {
			InfoMessage(m_owner, LS(STR_PLGMGR_ERR_FOLDER));
			return false;
		}
		if (!::CreateDirectoryW(m_base.c_str(), nullptr)) {
			WarningMessage(m_owner, LS(STR_PLGMGR_ERR_CREATEDIR));
			return false;
		}
	}
	return InstallArchive(archive, archive, Source::Selection);
}

bool PluginInstallation::InstallArchive(
	const std::wstring& archive, const std::wstring& displayName, Source source)
{
	CZipFile zip;
	std::wstring folder;
	const bool searching = source == Source::Search;
	if (!zip.SetZip(archive)) {
		if (!searching && OwnerAvailable()) {
			WarningMessage(m_owner, LS(STR_PLGMGR_INST_ZIP_ACCESS), displayName.c_str());
		}
		return false;
	}
	if (!zip.ChkPluginDef(PII_FILENAME, folder)) {
		if (!searching && OwnerAvailable()) {
			WarningMessage(m_owner, LS(STR_PLGMGR_INST_ZIP_DEF), displayName.c_str());
		}
		return false;
	}
	if (!OwnerAvailable()) return false;

	// Existing callers count newly discovered candidates, including a
	// declined archive. An explicit update is not a new candidate.
	bool discovered = true;
	if (searching) {
		if (fexist((m_base + folder).c_str()) || fexist((m_executable + folder).c_str())) return false;
		const int answer = Select3Message(m_owner, LS(STR_PLGMGR_INST_ZIP_INST),
			displayName.c_str(), folder.c_str());
		if (answer == IDCANCEL) m_cancelled = true;
		if (answer == IDNO || m_cancelled) return discovered;
	} else if (HasFolder(folder.c_str())) {
		discovered = false;
		if (ConfirmMessage(m_owner, LS(STR_PLGMGR_INST_ZIP_ALREADY), displayName.c_str()) != IDYES) {
			return false;
		}
	}
	if (!OwnerAvailable()) return false;
	if (!zip.Unzip(m_base)) {
		if (OwnerAvailable()) WarningMessage(m_owner, LS(STR_PLGMGR_INST_ZIP_UNZIP), displayName.c_str());
		return discovered;
	}
	if (!OwnerAvailable()) return false;
	std::wstring error;
	if (Register(folder.c_str(), error, true) < 0 && OwnerAvailable()) {
		WarningMessage(m_owner, LS(STR_PLGMGR_INST_ZIP_ERR), displayName.c_str(), error.c_str());
	}
	return discovered;
}

int PluginInstallation::Register(const wchar_t* pszPluginName, std::wstring& errorMsg, bool bUpdate)
{
	CDataProfile cProfDef;				//プラグイン定義ファイル

	//プラグイン定義ファイルを読み込む
	cProfDef.SetReadingMode();
	if( !cProfDef.ReadProfile( (m_base + pszPluginName + L"\\" + PII_FILENAME).c_str() )
		&& !cProfDef.ReadProfile( (m_executable + pszPluginName + L"\\" + PII_FILENAME).c_str() ) ){
		errorMsg = LS(STR_PLGMGR_INST_DEF);
		return -1;
	}

	std::wstring sId;
	cProfDef.IOProfileData( PII_PLUGIN, PII_PLUGIN_ID, sId );
	if( sId.length() == 0 ){
		errorMsg = LS(STR_PLGMGR_INST_ID);
		return -1;
	}
	//2010.08.04 ID使用不可の文字を確認
	//  後々ファイル名やiniで使うことを考えていくつか拒否する
	static const WCHAR szReservedChars[] = L"/\\,[]*?<>&|;:=\" \t";
	for( int x = 0; x < int(std::size(szReservedChars)); ++x ){
		if( sId.npos != sId.find(szReservedChars[x]) ){
			errorMsg = LS(STR_PLGMGR_INST_RESERVE1);
			errorMsg += szReservedChars;
			errorMsg += LS(STR_PLGMGR_INST_RESERVE2);
			return -1;
		}
	}
	if( WCODE::Is09(sId[0]) ){
		errorMsg = LS(STR_PLGMGR_INST_IDNUM);
		return -1;
	}

	//ID重複・テーブル空きチェック
	int nEmpty = -1;
	bool isDuplicate = false;
	for( int iNo=0; iNo < MAX_PLUGIN; iNo++ ){
		if( nEmpty == -1 && m_plugins[iNo].m_state == PLS_NONE ){
			nEmpty = iNo;
			// break してはいけない。後ろで同一IDがあるかも
		}
		if( wcscmp( sId.c_str(), m_plugins[iNo].m_szId ) == 0 ){	//ID一致
			if (!bUpdate) {
				const WCHAR* msg = LS(STR_PLGMGR_INST_NAME);
				// 2010.08.04 削除中のIDは元の位置へ追加(復活させる)
				if( m_plugins[iNo].m_state != PLS_DELETED &&
				  ConfirmMessage( m_owner, msg, static_cast<const WCHAR*>(pszPluginName), static_cast<const WCHAR*>(m_plugins[iNo].m_szName) ) != IDYES ){
					errorMsg = LS(STR_PLGMGR_INST_USERCANCEL);
					return -1;
				}
			}
			if (!OwnerAvailable()) return -1;
			nEmpty = iNo;
			isDuplicate = m_plugins[iNo].m_state != PLS_DELETED;
			break;
		}
	}

	if( nEmpty == -1 ){
		errorMsg = LS(STR_PLGMGR_INST_MAX);
		return -1;
	}

	auto_strcpy_s(m_plugins[nEmpty].m_szName, pszPluginName);
	m_plugins[nEmpty].m_szName[ MAX_PLUGIN_NAME-1 ] = '\0';
	auto_strcpy_s(m_plugins[nEmpty].m_szId, sId);
	m_plugins[nEmpty].m_szId[ MAX_PLUGIN_ID-1 ] = '\0';
	m_plugins[nEmpty].m_state = isDuplicate ? PLS_UPDATED : PLS_INSTALLED;

	// コマンド数の設定	2010/7/11 Uchi
	int			i;
	WCHAR		szPlugKey[10];
	std::wstring		sPlugCmd;

	m_plugins[nEmpty].m_nCmdNum = 0;
	for (i = 1; i < MAX_PLUG_CMD; i++) {
		auto_sprintf( szPlugKey, L"C[%d]", i);
		sPlugCmd.clear();
		cProfDef.IOProfileData( PII_COMMAND, szPlugKey, sPlugCmd );
		if (sPlugCmd.empty()) {
			break;
		}
		m_plugins[nEmpty].m_nCmdNum = i;
	}

	return nEmpty;
}

} // namespace

bool CPluginManager::SearchNewPlugin(CommonSetting& common, cxx::WindowMessage::Handle owner)
{
	return PluginInstallation(common, owner, m_sBaseDir, m_sExePluginDir).Search();
}

bool CPluginManager::InstZipPlugin(
	CommonSetting& common, cxx::WindowMessage::Handle owner, const std::wstring& archive)
{
	return PluginInstallation(common, owner, m_sBaseDir, m_sExePluginDir).InstallSelected(archive);
}

//全プラグインを読み込む
bool CPluginManager::LoadAllPlugin(CommonSetting* common)
{
	DEBUG_TRACE(L"Enter LoadAllPlugin\n");

	// The dialog may supply its draft plugin table. Localization always
	// follows the active language in the mapping borrowed by this manager.
	const auto& activeSettings = m_pShareData->CommonSettings();
	auto& pluginSetting = common ? common->m_sPlugin : m_pShareData->EditCommonSettings().m_sPlugin;

	if( ! pluginSetting.m_bEnablePlugin ) return true;

	std::wstring szLangName;
	{
		const std::wstring szDllName = activeSettings.m_sWindow.m_szLanguageDll;
		if( szDllName.empty() ){
			szLangName = L"ja_JP";
		}else{
			// "sakura_lang_*.dll"
			int nStartPos = 0;
			auto nEndPos = int(szDllName.length());
			if( szDllName.substr( 0, 12 ) == L"sakura_lang_" ){
				nStartPos = 12;
			}
			if( 4 < szDllName.length() && szDllName.substr( szDllName.length() - 4, 4 ) == L".dll" ){
				nEndPos = int(szDllName.length() - 4);
			}
			szLangName = szDllName.substr( nStartPos, nEndPos - nStartPos );
		}
		DEBUG_TRACE( L"lang = %s\n", szLangName.c_str() );
	}

	//プラグインテーブルに登録されたプラグインを読み込む
	PluginRec* plugin_table = pluginSetting.m_PluginTable;
	for( int iNo=0; iNo < MAX_PLUGIN; iNo++ ){
		if( plugin_table[iNo].m_szName[0] == '\0' ) continue;
		// 2010.08.04 削除状態を見る(今のところ保険)
		if( plugin_table[iNo].m_state == PLS_DELETED ) continue;
		if( nullptr != GetPlugin( iNo ) ) continue; // 2013.05.31 読み込み済み
		std::wstring name = plugin_table[iNo].m_szName;
		auto plugin = LoadPlugin( m_sBaseDir.c_str(), name.c_str(), szLangName.c_str() );
		if( !plugin ){
			plugin = LoadPlugin( m_sExePluginDir.c_str(), name.c_str(), szLangName.c_str() );
		}
		if( plugin ){
			// 要検討：plugin.defのidとsakuraw.iniのidの不一致処理
			assert_warning( 0 == wcscmp( plugin_table[iNo].m_szId, plugin->m_sId.c_str() ) );
			plugin->m_id = iNo;		//プラグインテーブルの行番号をIDとする
			auto& loaded = m_plugins.emplace_back(std::move(plugin));
			plugin_table[iNo].m_state = PLS_LOADED;
			// コマンド数設定
			plugin_table[iNo].m_nCmdNum = loaded->GetCommandCount();

			RegisterPlugin( loaded.get() );
		}
	}
	
	return true;
}

//プラグインを読み込む
std::unique_ptr<CPlugin> CPluginManager::LoadPlugin( const WCHAR* pszPluginDir, const WCHAR* pszPluginName, const WCHAR* pszLangName )
{
	WCHAR pszBasePath[_MAX_PATH];
	WCHAR pszPath[_MAX_PATH];
	CDataProfile cProfDef;				//プラグイン定義ファイル
	CDataProfile cProfDefMLang;			//プラグイン定義ファイル(L10N)
	CDataProfile* pcProfDefMLang = &cProfDefMLang; 
	CDataProfile cProfOption;			//オプションファイル
	std::unique_ptr<CPlugin> plugin;

	DEBUG_TRACE(L"Load Plugin %s\n",  pszPluginName );

	//プラグイン定義ファイルを読み込む
	Concat_FolderAndFile( pszPluginDir, pszPluginName, pszBasePath );
	Concat_FolderAndFile( pszBasePath, PII_FILENAME, pszPath );
	cProfDef.SetReadingMode();
	if( !cProfDef.ReadProfile( pszPath ) ){
		//プラグイン定義ファイルが存在しない
		return nullptr;
	}
	DEBUG_TRACE(L"  定義ファイル読込 %s\n",  pszPath );

	//L10N定義ファイルを読む
	//プラグイン定義ファイルを読み込む base\pluginname\local\plugin_en_us.def
	std::wstring strMlang(pszBasePath);
	strMlang.append(L"\\").append(PII_L10NDIR).append(L"\\");
	strMlang.append(PII_L10NFILEBASE).append(pszLangName).append(PII_L10NFILEEXT);
	cProfDefMLang.SetReadingMode();
	if( !cProfDefMLang.ReadProfile( strMlang.c_str() ) ){
		//プラグイン定義ファイルが存在しない
		pcProfDefMLang = nullptr;
		DEBUG_TRACE(L"  L10N定義ファイル読込 %s Not Found\n",  strMlang.c_str() );
	}else{
		DEBUG_TRACE(L"  L10N定義ファイル読込 %s\n",  strMlang.c_str() );
	}

	std::wstring sPlugType;
	cProfDef.IOProfileData( PII_PLUGIN, PII_PLUGIN_PLUGTYPE, sPlugType );

	if( _wcsicmp( sPlugType.c_str(), L"wsh" ) == 0 ){
		plugin = std::make_unique<CWSHPlugin>( std::wstring(pszBasePath) );
	}else if( _wcsicmp( sPlugType.c_str(), L"dll" ) == 0 ){
		plugin = std::make_unique<CDllPlugin>( std::wstring(pszBasePath) );
	}else{
		return nullptr;
	}
	plugin->m_sOptionDir = m_sBaseDir + pszPluginName;
	plugin->m_sLangName = pszLangName;
	plugin->ReadPluginDef( &cProfDef, pcProfDefMLang );
	DEBUG_TRACE(L"  プラグインタイプ %ls\n", sPlugType.c_str() );

	//オプションファイルを読み込む
	cProfOption.SetReadingMode();
	if( cProfOption.ReadProfile( plugin->GetOptionPath().c_str() ) ){
		//オプションファイルが存在する場合、読み込む
		plugin->ReadPluginOption( &cProfOption );
	}
	DEBUG_TRACE(L"  オプションファイル読込 %s\n",  plugin->GetOptionPath().c_str() );

	return plugin;
}

//プラグインをCJackManagerに登録する
bool CPluginManager::RegisterPlugin( const CPlugin* plugin )
{
	CJackManager* pJackMgr = CJackManager::getInstance();
	for (const auto& plug : plugin->GetPlugs()) {
		pJackMgr->RegisterPlug(plug->m_sJack.c_str(), plug.get());
	}

	return true;
}

//プラグインのCJackManagerの登録を解除する
bool CPluginManager::UnRegisterPlugin( const CPlugin* plugin )
{
	CJackManager* pJackMgr = CJackManager::getInstance();
	for (const auto& plug : plugin->GetPlugs()) {
		pJackMgr->UnRegisterPlug(plug->m_sJack.c_str(), plug.get());
	}

	return true;
}

//プラグインを取得する
CPlugin* CPluginManager::GetPlugin( int id )
{
	const auto found = std::find_if(m_plugins.begin(), m_plugins.end(),
		[id](const auto& plugin) { return plugin->m_id == id; });
	return found == m_plugins.end() ? nullptr : found->get();
}

//プラグインを削除する
void CPluginManager::UninstallPlugin( CommonSetting& common, int id )
{
	PluginRec* plugin_table = common.m_sPlugin.m_PluginTable;

	// 2010.08.04 ここではIDを保持する。後で再度追加するときに同じ位置に追加
	// PLS_DELETEDのm_szId/m_szNameはiniを保存すると削除されます
//	plugin_table[id].m_szId[0] = '\0';
	plugin_table[id].m_szName[0] = '\0';
	plugin_table[id].m_state = PLS_DELETED;
	plugin_table[id].m_nCmdNum = 0;
}
