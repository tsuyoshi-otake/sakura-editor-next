/*!	@file
	@brief Erlang アウトライン解析
	
	@author genta
	@date 2009.08.10 created
	
*/
/*
	Copyright (C) 2009, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib

*/

#include "StdAfx.h"
#include <algorithm>
#include <array>
#include <optional>
#include "doc/CDocOutline.h"
#include "outline/CFuncInfoArr.h"
#include "CSelectLang.h"

/** Erlang アウトライン解析 管理＆解析
*/
class COutlineErlang final {
public:
	struct Function final {
		Function(CLogicInt start, const wchar_t (&displayName)[64]) noexcept
			: line(start), name(std::to_array(displayName)) {}
		const CLogicInt line;
		const std::array<wchar_t, 64> name;
	};

	// A candidate may span lines. Only a complete head owns a display name
	// and start position that the caller can append to the outline.
	[[nodiscard]] std::optional<Function> Parse( const wchar_t* buf, int linelen, CLogicInt linenum );

private:
	enum {
		STATE_NORMAL,	//!< 解析中でない
		STATE_FUNC_CANDIDATE_FIN,	//!< 関数らしきもの(行頭のatom)を解析済み
		STATE_FUNC_ARGS1,	//!< 最初の引数確認中
		STATE_FUNC_ARGS,	//!< 2つめ以降の引数確認中
		STATE_FUNC_ARGS_FIN,//!< 関数の解析を完了
		STATE_FUNC_FOUND,	//!< 関数を発見．データの取得が可能
	} m_state = STATE_NORMAL;

	wchar_t m_func[64] = {};		//!< 関数名(Arity含む) = 表示名
	CLogicInt m_lnum{0};			//!< 関数の行番号
	unsigned m_argcount = 0;		//!< 発見した引数の数
	wchar_t m_parenthesis[32] = {};	//!< 括弧のネストを管理するもの
	unsigned m_parenthesis_ptr = 0;	//!< 括弧のネストレベル
	
	const wchar_t* ScanFuncName( const wchar_t* buf, const wchar_t* end, const wchar_t* p );
	const wchar_t* EnterArgs( const wchar_t* end, const wchar_t* p );
	const wchar_t* ScanArgs1( const wchar_t* end, const wchar_t* p );
	const wchar_t* ScanArgs( const wchar_t* end, const wchar_t* p );
	const wchar_t* EnterCond( const wchar_t* end, const wchar_t* p );

	// helper functions
	static bool IS_ATOM_HEAD( wchar_t wc )
	{
		return ( L'a' <= wc && wc <= L'z' )
			|| ( wc == L'_' ) || ( wc == L'@' );
	}

	static bool IS_ALNUM( wchar_t wc )
	{
		return IS_ATOM_HEAD(wc) || ( L'A' <= wc && wc <= L'Z' ) || ( L'0' <= wc && wc <= L'9' );
	}

	static bool IS_COMMENT( wchar_t wc )
	{
		return ( wc == L'%' );
	}

	static bool IS_SPACE( wchar_t wc )
	{
		return ( wcschr( L" \t\r\n", wc ) != nullptr );
	}
	
	void build_arity(int);
};

/** 関数名の取得

	@param[in] buf 行(先頭から)
	@param[in] end buf末尾
	@param[in] p 解析の現在位置
	
	関数名はatom．atomは 小文字アルファベット，_, @ のいずれかから始まる
	英数文字列か，あるいはシングルクォーテーションで囲まれた文字列．
*/
const wchar_t* COutlineErlang::ScanFuncName( const wchar_t* buf, const wchar_t* end, const wchar_t* p )
{
	assert( m_state == STATE_NORMAL );

	if( p >= end || p > buf || ! ( IS_ATOM_HEAD( *p ) || *p == L'\'' )) {
		return end;
	}
	
	if( *p == L'\'' ){
		do {
			++p;
		} while( p < end && *p != L'\'' );
		if( p >= end ){
			// invalid atom
			return p;
		}
		++p;
	}
	else {
		do {
			++p;
		} while( p < end && IS_ALNUM( *p ) );
	}
	
	auto len = p - buf;
	if( buf[0] == L'\'' ){
		++buf;
		len -= 2;
	}
	::wcsncpy_s( m_func, buf, (std::min)(static_cast<std::size_t>(len), std::size(m_func) - 1) );
	m_state = STATE_FUNC_CANDIDATE_FIN;
	return p;
}

/** パラメータの発見

	@param[in] end buf末尾
	@param[in] p 解析の現在位置
	
	関数名の取得が完了し，パラメータ先頭の括弧を探す．
*/
const wchar_t* COutlineErlang::EnterArgs( const wchar_t* end, const wchar_t* p )
{
	assert( m_state == STATE_FUNC_CANDIDATE_FIN );

	while( p < end && IS_SPACE( *p ) )
		p++;
	
	if( p >= end )
		return end;

	if( IS_COMMENT( *p )){
		return end;
	}
	else if( *p == L'(' ){ // )
		m_state = STATE_FUNC_ARGS1;
		m_argcount = 0;
		m_parenthesis_ptr = 1;
		m_parenthesis[0] = *p;
		++p;

		return p;
	}

	// not a function
	m_state = STATE_NORMAL;
	return end;
}

/** 先頭パラメータの発見

	@param[in] end buf末尾
	@param[in] p 解析の現在位置
	
	パラメータが0個と1個以上の判別のために状態を設けている．
*/
const wchar_t* COutlineErlang::ScanArgs1( const wchar_t* end, const wchar_t* p )
{
	assert( m_state == STATE_FUNC_ARGS1 );
	
	while( p < end && IS_SPACE( *p ) )
		p++;

	if( p >= end )
		return end;

	if( *p == /* ( */ L')' ){
		// no argument
		m_state = STATE_FUNC_ARGS_FIN;
		p++;
	}
	else if( IS_COMMENT( *p )){
		return end;
	}
	else {
		// argument found
		m_state = STATE_FUNC_ARGS;
		++m_argcount;
	}
	return p;
}

/** パラメータの解析とカウント

	@param[in] end buf末尾
	@param[in] p 解析の現在位置
	
	パラメータを解析する．パラメータの数と末尾の閉じ括弧を正しく判別するために，
	引用符，括弧，パラメータの区切りのカンマに着目する．
	引用符は改行を含むことができない．
*/
const wchar_t* COutlineErlang::ScanArgs( const wchar_t* end, const wchar_t* p )
{
	assert( m_state == STATE_FUNC_ARGS );

	constexpr auto parptr_max = std::size(m_parenthesis);
	wchar_t quote = L'\0'; // 先頭位置を保存
	for(const wchar_t* head = p ; p < end ; p++ ){
		if( quote ){
			if( *p == quote )
				quote = L'\0';
		}
		else {
			if( wcschr( L"([{", *p )){	//)
				// level up
				if( m_parenthesis_ptr < parptr_max ){
					m_parenthesis[ m_parenthesis_ptr ] = *p;
				}
				m_parenthesis_ptr++;
			}
			else if( wcschr( L")]}", *p )){	//)
				wchar_t op;
				switch( *p ){
					case L')': op = L'('; break;
					case L']': op = L'['; break;
					case L'}': op = L'{'; break;
					default:
						PleaseReportToAuthor(nullptr, LS(STR_OUTLINE_ERLANG_SCANARGS));
						op = 0;
						break;
				}
				// level down
				--m_parenthesis_ptr;
				while( 1 <= m_parenthesis_ptr && m_parenthesis_ptr < parptr_max ){
					if( m_parenthesis[ m_parenthesis_ptr ] != op ){
						// if unmatch then skip
						--m_parenthesis_ptr;
					}
					else{
						break;
					}
				}
				
				// check level
				if( m_parenthesis_ptr == 0 ){
					m_state = STATE_FUNC_ARGS_FIN;
					++p;
					return p;
				}
			}
			else if( *p == L',' && m_parenthesis_ptr == 1 ){
				++m_argcount;
			}
			else if( *p == L';' ){
				//	セミコロンは複数の文の区切り．
				//	パラメータ中には現れないので，解析が失敗している
				//	括弧の閉じ忘れが考えられるので，仕切り直し
				m_state = STATE_NORMAL;
				return end;
			}
			else if( *p == L'.' ){
				//	ピリオドは式の末尾か，小数点として使われる．
				if( p > head && ( L'0' <= p[-1] && p[-1] <= L'9' )){
					//	小数点かもしれないので，そのままにする
				}
				else {
					//	引数の途中で文末が現れたのは解析が失敗している
					//	括弧の閉じ忘れが考えられるので，仕切り直し
					m_state = STATE_NORMAL;
					return end;
				}
			}
			else if( *p == L'"' ){
				quote = L'"';
			}
			else if( *p == L'\'' ){
				quote = L'\'';
			}
			else if( IS_COMMENT( *p )){
				return end;
			}
		}
	}
	return p;
}

/** 関数本体の区切り，または条件文の検出

	@param[in] end buf末尾
	@param[in] p 解析の現在位置
	
	パラメータ本体を表す記号(->)か条件文の開始キーワード(when)を
	見つけたら，関数発見とする．
	それ以外の場合は関数ではなかったと考える．
*/
const wchar_t* COutlineErlang::EnterCond( const wchar_t* end, const wchar_t* p )
{
	while( p < end && IS_SPACE( *p ) )
		p++;

	if( p >= end )
		return end;

	if( (end - p >= 2 && wcsncmp_literal( p, L"->" ) == 0)
		|| (end - p >= 4 && wcsncmp_literal( p, L"when" ) == 0) ){
		m_state = STATE_FUNC_FOUND;
	}
	else if( IS_COMMENT( *p )){
		return end;
	}
	else {
		m_state = STATE_NORMAL;
	}
	return end;
}

/** 行の解析

	@param[in] buf 行(先頭から)
	@param[in] linelen 行の長さ
	@param[in] linenum 行番号
*/
std::optional<COutlineErlang::Function> COutlineErlang::Parse( const wchar_t* buf, int linelen, CLogicInt linenum )
{
	const wchar_t* pos = buf;
	const wchar_t* const end = buf + linelen;
	if( m_state == STATE_NORMAL ){
		pos = ScanFuncName( buf, end, pos );
		if( m_state != STATE_NORMAL ){
			m_lnum = linenum;
		}
	}
	while( pos < end ){
		switch( m_state ){
			case STATE_FUNC_CANDIDATE_FIN:
				pos = EnterArgs( end, pos ); break;
			case STATE_FUNC_ARGS1:
				pos = ScanArgs1( end, pos ); break;
			case STATE_FUNC_ARGS:
				pos = ScanArgs( end, pos ); break;
			case STATE_FUNC_ARGS_FIN:
				pos = EnterCond( end, pos ); break;
			default:
				PleaseReportToAuthor(nullptr, L"COutlineErlang::Parse Unknown State: %d", m_state );
				m_state = STATE_NORMAL;
				return std::nullopt;
		}
		if( m_state == STATE_FUNC_FOUND ){
			build_arity( m_argcount );
			m_state = STATE_NORMAL;
			return Function{m_lnum, m_func};
		}
	}
	return std::nullopt;
}

/** 関数名の後ろに Arity (引数の数)を付加する

	@param[in] arity 引数の数
	
	関数名の後ろに /パラメータ数 の形で文字列を追加する．
	バッファが不足する場合はできるところまで書き込む．
	そのため，10個以上の引数がある場合に，引数の数の下位桁が欠けることがある．
*/ 
void COutlineErlang::build_arity( int arity )
{
	wchar_t numstr[12];
	::_snwprintf_s( numstr, _TRUNCATE, L"/%d", arity );
	::wcsncat_s(m_func, std::size(m_func), numstr, _TRUNCATE );
}

/** Erlang アウトライン解析

	@par 主な仮定と方針
	関数宣言は1カラム目から記載されている．
	
	@par 解析アルゴリズム
	1カラム目がアルファベットの場合: 関数らしいとして解析開始 / 関数名を保存
	スペースは読み飛ばす
	( を発見したら ) まで引数を数える．その場合入れ子の括弧と文字列を考慮
	-> または when があれば関数定義と見なす(次の行にまたがっても良い)
	途中 % (コメント) が現れたら行末まで読み飛ばす
*/
void CDocOutline::MakeFuncList_Erlang( CFuncInfoArr* pcFuncInfoArr )
{
	COutlineErlang parser;
	const auto lineCount = GetLineCount();
	for( CLogicInt line{0}; line < lineCount; ++line ){
		CLogicInt length;
		const auto* text = GetLine(line, &length);
		if( !text || IsCancellationRequested() ) return;
		const auto function = parser.Parse(text, length, line);
		if( !function ) continue;

		// The logical and wrapped positions refer to the start of the head,
		// which may be several lines before its guard or body.
		CLayoutPoint position;
		if( !TryLogicToLayout(CLogicPoint(CLogicInt(0), function->line), &position) ) continue;
		pcFuncInfoArr->AppendData(
			function->line + CLogicInt(1),
			position.GetY2() + CLayoutInt(1),
			function->name.data(),
			0,
			0
		);
	}
}
