/*! @file */
/*
	ObserverパターンのCEditDoc特化版。
	CDocSubjectは観察され、CDocListnerは観察を行う。
	観察の開始は CDocListener::Listen で行う。

	$Note:
		Listener (Observer) と Subject のリレーション管理は
		ジェネリックな汎用モジュールに分離できる。
*/
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2013, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CDOCLISTENER_BEF5B814_A5B8_4D07_9B2F_009A5CB29B2F_H_
#define SAKURA_CDOCLISTENER_BEF5B814_A5B8_4D07_9B2F_009A5CB29B2F_H_
#pragma once

#include "basis/CMyString.h"
#include "charset/charset.h"
#include "basis/CEol.h"
#include "types/CType.h"
#include "util/relation_tool.h"

class CDocListener;

//###
enum ESaveResult{
	SAVED_OK,
	SAVED_FAILURE,
	SAVED_INTERRUPT,//!< 中断された
	SAVED_LOSESOME,	//!< 文字の一部が失われた
};

//###
enum ELoadResult{
	LOADED_OK,
	LOADED_FAILURE,
	LOADED_INTERRUPT,	//!< 中断された
	LOADED_LOSESOME,	//!< 文字の一部が失われた

	//特殊
	LOADED_NOIMPLEMENT,	//!< 実装無し
};

//! Final projection/cleanup result reported after every listener has observed a load terminal.
//! This is separate from ELoadResult because native I/O can succeed while a higher-level
//! workbench projection fails.  Callers must not publish open events in that split state.
enum class ELoadFinalizationStatus : unsigned char {
	Succeeded,
	Failed,
};

//###
enum ECallbackResult{
	CALLBACK_CONTINUE,			//!< 続ける
	CALLBACK_INTERRUPT,			//!< 中断
};

enum class ELoadWindowDisposition : unsigned char {
	Default,
	//! The caller owns an accepted in-place editor replacement transaction.
	//! CLoadAgent must not redirect this load to a new editor process.
	ReplaceCurrentEditor,
};

//###
struct SLoadInfo
{
	//入力
	CFilePath	cFilePath;
	ECodeType	eCharCode = CODE_AUTODETECT;
	bool		bViewMode = false;
	bool		bWritableNoMsg = false; //!< 書き込み禁止メッセージを表示しない
	CTypeConfig	nType{ -1 };

	//モード
	bool		bRequestReload = false;	//リロード要求
	ELoadWindowDisposition eWindowDisposition = ELoadWindowDisposition::Default;

	//出力
	bool		bOpened = false;
	bool		bDelegated = false;	//!< A new editor accepted the open request. Distinct from activating an existing window.

	SLoadInfo() = default;
	SLoadInfo(const WCHAR* path, ECodeType encoding, bool readOnly, CTypeConfig type = CTypeConfig(-1))
		: SLoadInfo(CFilePath(path), encoding, readOnly, type) {}
	SLoadInfo(const CFilePath& _cFilePath, ECodeType _eCodeType, bool _bReadOnly, CTypeConfig _nType = CTypeConfig(-1))
	: cFilePath(_cFilePath)
	, eCharCode(_eCodeType)
	, bViewMode(_bReadOnly)
	, nType(_nType)
	{
	}

	//! ファイルパスの比較
	bool IsSamePath(LPCWSTR pszPath) const;
};

struct SSaveInfo final {
	enum class Target { SaveAs, Overwrite };

	SSaveInfo() = default;
	SSaveInfo(const WCHAR* path, ECodeType encoding, const CEol& eol, bool bom)
		: SSaveInfo(CFilePath(path), encoding, eol, bom) {}
	SSaveInfo(const CFilePath& path, ECodeType encoding, const CEol& eol, bool bom)
		: m_path(path), m_encoding(encoding), m_bom(bom), m_eol(eol) {}
	SSaveInfo(Target target, const CFilePath& path, ECodeType encoding, bool bom, bool encodingChanged)
		: m_path(path), m_encoding(encoding), m_bom(bom), m_encodingChanged(encodingChanged), m_target(target) {}

	[[nodiscard]] const CFilePath& Path() const noexcept { return m_path; }
	[[nodiscard]] ECodeType Encoding() const noexcept { return m_encoding; }
	[[nodiscard]] bool WriteBom() const noexcept { return m_bom; }
	[[nodiscard]] const CEol& LineEnding() const noexcept { return m_eol; }
	[[nodiscard]] bool IsOverwrite() const noexcept { return m_target == Target::Overwrite; }
	[[nodiscard]] bool IsSamePath(LPCWSTR pszPath) const;
	// An explicit EOL conversion or a pending document encoding change is a
	// reason to overwrite even if no text was edited.
	[[nodiscard]] bool IsUnmodifiedOverwrite(bool textChanged) const noexcept
	{
		return IsOverwrite() && !textChanged && m_eol.IsNone() && !m_encodingChanged;
	}

	void SelectPath(const CFilePath& path) { m_path = path; }
	void SelectPath(const WCHAR* path) { m_path = path; }
	void SelectFormat(ECodeType encoding, bool bom, const CEol& eol)
	{
		m_encoding = encoding;
		m_bom = bom;
		m_eol = eol;
	}
	void ConvertLineEndings(const CEol& eol) { m_eol = eol; }

private:
	CFilePath m_path{};
	ECodeType m_encoding = CODE_AUTODETECT;
	bool m_bom = false;
	bool m_encodingChanged = false;
	CEol m_eol{ EEolType::none };
	Target m_target = Target::SaveAs;
};

class CProgressListener;

//! 複数のCProgressSubjectからウォッチされる
class CProgressSubject : public CSubjectT<CProgressListener>{
public:
	~CProgressSubject() override = default;

	void NotifyProgress(int nPer);
};

//! 1つのCProgressSubjectをウォッチする
class CProgressListener : public CListenerT<CProgressSubject>{
public:
	~CProgressListener() override = default;

	virtual void OnProgress(int nPer)=0;
};

//Subjectは複数のListenerから観察される
class CDocSubject : public CSubjectT<CDocListener>{
public:
	~CDocSubject() override;

	//ロード前後
	ECallbackResult NotifyCheckLoad	(SLoadInfo* pLoadInfo);
	void NotifyBeforeLoad			(SLoadInfo* sLoadInfo);
	ELoadResult NotifyLoad			(const SLoadInfo& sLoadInfo);
	void NotifyLoading				(int nPer);
	void NotifyAfterLoad			(const SLoadInfo& sLoadInfo);
	[[nodiscard]] ELoadFinalizationStatus NotifyFinalLoad(ELoadResult eLoadResult) noexcept;

	//セーブ前後
	ECallbackResult NotifyCheckSave	(SSaveInfo* pSaveInfo);
	ECallbackResult NotifyPreBeforeSave(SSaveInfo* pSaveInfo);
	void NotifyBeforeSave			(const SSaveInfo& sSaveInfo);
	void NotifySave					(const SSaveInfo& sSaveInfo);
	void NotifySaving				(int nPer);
	void NotifyAfterSave			(const SSaveInfo& sSaveInfo);
	void NotifyFinalSave			(ESaveResult eSaveResult);

	//クローズ前後
	ECallbackResult NotifyBeforeClose();
};

//Listenerは1つのSubjectを観察する
class CDocListener : public CListenerT<CDocSubject>{
public:
	explicit CDocListener(CDocSubject* pcDoc = nullptr);
	~CDocListener() override;

	// -- -- 各種イベント -- -- //
	//ロード前後
	virtual ECallbackResult	OnCheckLoad	([[maybe_unused]] SLoadInfo* pLoadInfo)		 { return CALLBACK_CONTINUE; }	//!< 本当にロードを行うかの判定を行う
	virtual void			OnBeforeLoad([[maybe_unused]] SLoadInfo* sLoadInfo)       { return ; }					//!< ロード事前処理
	virtual ELoadResult		OnLoad		([[maybe_unused]] const SLoadInfo& sLoadInfo) { return LOADED_NOIMPLEMENT; }	//!< ロード処理
	virtual void			OnLoading	([[maybe_unused]] int nPer)					 { return ; }							//!< ロード処理の経過情報を受信
	virtual void			OnAfterLoad	([[maybe_unused]] const SLoadInfo& sLoadInfo) { return ; }					//!< ロード事後処理
	virtual ELoadFinalizationStatus OnFinalLoad([[maybe_unused]] ELoadResult eLoadResult)
	{
		return ELoadFinalizationStatus::Succeeded;
	}	//!< ロードフローの最後に必ず呼ばれる。全 listener が終端を返す。

	//セーブ前後
	virtual ECallbackResult OnCheckSave	([[maybe_unused]] SSaveInfo* pSaveInfo)		 { return CALLBACK_CONTINUE; }	//!< 本当にセーブを行うかの判定を行う
	virtual ECallbackResult OnPreBeforeSave	([[maybe_unused]] SSaveInfo* pSaveInfo)	 { return CALLBACK_CONTINUE; }	//!< セーブ事前おまけ処理 ($$ 仮)
	virtual void			OnBeforeSave([[maybe_unused]] const SSaveInfo& sSaveInfo) { return ; }					//!< セーブ事前処理
	virtual void			OnSave		([[maybe_unused]] const SSaveInfo& sSaveInfo) { return ; }					//!< セーブ処理
	virtual void			OnSaving	([[maybe_unused]] int nPer)					 { return ; }							//!< セーブ処理の経過情報を受信
	virtual void			OnAfterSave	([[maybe_unused]] const SSaveInfo& sSaveInfo) { return ; }					//!< セーブ事後処理
	virtual void			OnFinalSave	([[maybe_unused]] ESaveResult eSaveResult)	 { return ; }					//!< セーブフローの最後に必ず呼ばれる

	//クローズ前後
	virtual ECallbackResult OnBeforeClose()							 { return CALLBACK_CONTINUE; }
};

//GetListeningDocの利便性をアップ
class CEditDoc;
class CDocListenerEx : public CDocListener{
public:
	explicit CDocListenerEx(CEditDoc* pcDoc = nullptr);
	[[nodiscard]] CEditDoc* GetListeningDoc() const;

private:
	// The typed listener cannot be rebound to a plain CDocSubject.
	using CDocListener::Listen;
};

#include <exception>
class CFlowInterruption : public std::exception{
public:
	const char* what() const throw() override{ return "CFlowInterruption"; }
};

#endif /* SAKURA_CDOCLISTENER_BEF5B814_A5B8_4D07_9B2F_009A5CB29B2F_H_ */
