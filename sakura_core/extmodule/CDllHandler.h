/*!	@file
	@brief DLLのロード、アンロード

	@author genta
	@date Jun. 10, 2001
*/
/*
	Copyright (C) 2001, genta
	Copyright (C) 2002, YAZAKI, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CDLLHANDLER_B27A5A93_E49F_4618_8958_6883D63BBABB_H_
#define SAKURA_CDLLHANDLER_B27A5A93_E49F_4618_8958_6883D63BBABB_H_
#pragma once

#include <Windows.h>
#include <string>
#include "_main/global.h"

//!結果定数
enum EDllResult{
	DLL_SUCCESS,		//成功
	DLL_LOADFAILURE,	//DLLロード失敗
	DLL_INITFAILURE,	//初期処理に失敗
	DLL_MACHINE_MISMATCH,	//x64 プロセスで 32-bit DLL を検出
};

//! DLLの動的なLoad/Unloadを行うためのクラス
/*!
	@author genta
	@date Jun. 10, 2001 genta
	@date 2001.07.05 genta InitDll: 引数追加。パスの指定などに使える
	@date Apr. 15, 2002 genta RegisterEntriesの追加。
	@date 2007.06.25 genta InitDll: GetDllNameImpを使うように実装を変更．
	@date 2001.07.05 genta GetDllName: 引数追加。パスの指定などに使える
	@date 2007.06.25 genta GetDllName: GetDllNameImpを使用する場合は必須ではないので，
										純粋仮想関数はやめてプレースホルダーを用意する．
	@date 2008.05.10 kobake 整理。派生クラスは、～Impをオーバーロードすれば良いという方式です。
*/
class CDllImp{

	using Me = CDllImp;

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                            型                               //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	/*!
		アドレスとエントリ名の対応表。RegisterEntriesで使われる。
		@author YAZAKI
		@date 2002.01.26
	*/
	struct ImportTable{
		void*		proc;
		const char*	name;
	};

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                        生成と破棄                           //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//コンストラクタ・デストラクタ
	CDllImp();
	CDllImp(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CDllImp(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	virtual ~CDllImp();

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         DLLロード                           //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//! DLLの関数を呼び出せるか状態どうか
	virtual bool IsAvailable() const { return m_hInstance != nullptr; }

	//! DLLロードと初期処理
	EDllResult InitDll(
		LPCWSTR pszSpecifiedDllName = nullptr	//!< [in] クラスが定義しているDLL名以外のDLLを読み込みたいときに、そのDLL名を指定。
	);

	//! 終了処理とDLLアンロード
	bool DeinitDll(
		bool force = false	//!< [in] 終了処理に失敗してもDLLを解放するかどうか
	) noexcept;

	//! インスタンスハンドルの取得
	HINSTANCE GetInstance() const { return m_hInstance; }

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           属性                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//! ロード済みDLLファイル名の取得。ロードされていない (またはロードに失敗した) 場合は NULL を返す。
	LPCWSTR GetLoadedDllName() const;

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                  オーバーロード可能実装                     //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
protected:
	//!	DLLの初期化
	/*!
		DLLのロードに成功した直後に呼び出される．エントリポイントの
		確認などを行う．

		@retval true 正常終了
		@retval false 異常終了

		@note falseを返した場合は、読み込んだDLLを解放する．
	*/
	virtual bool InitDllImp() = 0;

	//!	関数の初期化
	/*!
		DLLのアンロードを行う直前に呼び出される．メモリの解放などを
		行う．

		@retval true 正常終了
		@retval false 異常終了

		@note falseを返したときはDLLのUnloadは行われない．
		@par 注意
		派生クラス固有の終了処理は、派生クラスのデストラクタで DLL の
		有効性を確認してから行うこと。基底クラスのデストラクタは残った
		モジュールだけを解放する。明示的な DeinitDll は従来どおり
		仮想関数 DeinitDllImp を通じて終了処理の成否を確認する。

		@date 2002.04.15 genta 注意書き追加
	*/
	virtual bool DeinitDllImp();

	//! DLLファイル名の取得(複数を順次)
	/*!
		DLLファイル名として複数の可能性があり，そのうちの一つでも
		見つかったものを使用する場合に対応する．
		
		番号に応じてそれぞれ異なるファイル名を返すことができる．
		LoadLibrary()からはcounterを0から1ずつ増加させて順に呼びだされる．
		それはDLLのロードに成功する(成功)か，戻り値としてNULLを返す(失敗)
		まで続けられる．

		@param[in] nIndex インデックス．(0～)
		
		@return 引数に応じてDLL名(LoadLibraryに渡す文字列)，またはNULL．
	*/
	virtual LPCWSTR GetDllNameImp(int nIndex) = 0;

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         実装補助                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
protected:
	bool RegisterEntries(const ImportTable table[]);

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                        メンバ変数                           //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
private:
	void ReleaseModule() noexcept;
	HINSTANCE		m_hInstance;
	std::wstring	m_strLoadedDllName;
};
#endif /* SAKURA_CDLLHANDLER_B27A5A93_E49F_4618_8958_6883D63BBABB_H_ */
