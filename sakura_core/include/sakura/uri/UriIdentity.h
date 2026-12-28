/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

//! VS Code 互換の workbench 層で使う、Win32 UI 非依存の URI 値型。
namespace platform::uri {

//! URI の解釈に失敗した理由。値を持たない結果では必ず None 以外となる。
enum class EUriParseError : std::uint8_t {
	None,
	EmptyInput,
	MissingScheme,
	InvalidScheme,
	InvalidAuthority,
	InvalidPath,
	InvalidQuery,
	InvalidFragment,
	InvalidPercentEncoding,
	InvalidUtf8,
	InvalidWindowsPath,
};

//! Windows path への変換に失敗した理由。
enum class EUriWindowsPathError : std::uint8_t {
	None,
	NotFileUri,
	InvalidFileUri,
};

class Uri;

//! URI と Windows path の変換結果。値とエラーは変換処理だけが決定する。
//! 読み取り中は値を共有し、所有権の移動は消費側で明示する。
template<class T, class ErrorCode>
class UriConversionResult final {
public:
	explicit operator bool() const noexcept { return m_value.has_value(); }
	[[nodiscard]] ErrorCode Error() const noexcept { return m_error; }
	[[nodiscard]] const std::optional<T>& Value() const & noexcept { return m_value; }
	const std::optional<T>& Value() const && = delete;

	//! 成功を確認した呼び出し元へ値を移す。失敗時は bad_optional_access。
	[[nodiscard]] T TakeValue() && { return std::move(m_value).value(); }
	//! エラーの種類を区別しない境界では失敗を nullopt として渡す。
	[[nodiscard]] std::optional<T> ToOptional() && noexcept { return std::move(m_value); }

private:
	friend class Uri;
	explicit UriConversionResult(T&& value) noexcept : m_value(std::move(value)), m_error(ErrorCode::None) {}
	explicit UriConversionResult(ErrorCode error) noexcept : m_error(error) {}

	std::optional<T> m_value;
	ErrorCode m_error;
};

using UriParseResult = UriConversionResult<Uri, EUriParseError>;

//! 不変な URI 値。
//!
//! 各 component は percent decode 済みの Unicode 文字列として保持する。ToString は
//! RFC 3986 の区切りを壊さないよう UTF-8 の percent encoding を使って正規化する。
//! ファイルシステム照会や realpath 解決は一切行わない。
class Uri final {
public:
	//! URI/IRI を安全に解釈する。入力の raw space、raw backslash、壊れた %xx は拒否する。
	static UriParseResult Parse(std::wstring_view text);

	//! percent decode 済み component から URI を作る。空 query/fragment も保持できる。
	static UriParseResult FromComponents(
		std::wstring scheme,
		std::wstring authority,
		std::wstring path,
		std::optional<std::wstring> query = std::nullopt,
		std::optional<std::wstring> fragment = std::nullopt,
		bool hasAuthority = false
	);

	//! 絶対 Windows drive path または UNC path から file URI を作る。I/O は行わない。
	static UriParseResult FromWindowsPath(std::wstring_view windowsPath);

	const std::wstring& Scheme() const noexcept { return m_scheme; }
	const std::wstring& Authority() const noexcept { return m_authority; }
	const std::wstring& Path() const noexcept { return m_path; }
	const std::optional<std::wstring>& Query() const noexcept { return m_query; }
	const std::optional<std::wstring>& Fragment() const noexcept { return m_fragment; }
	bool HasAuthority() const noexcept { return m_hasAuthority; }

	//! 比較可能で安全に埋め込める percent-encoded URI を返す。
	std::wstring ToString() const;

	//! file URI を Windows drive/UNC path に変換する。I/O や正規化は行わない。
	using WindowsPathResult = UriConversionResult<std::wstring, EUriWindowsPathError>;
	WindowsPathResult ToWindowsPath() const;

private:
	Uri(
		std::wstring scheme,
		std::wstring authority,
		std::wstring path,
		std::optional<std::wstring> query,
		std::optional<std::wstring> fragment,
		bool hasAuthority
	) noexcept;

	std::wstring m_scheme;
	std::wstring m_authority;
	std::wstring m_path;
	std::optional<std::wstring> m_query;
	std::optional<std::wstring> m_fragment;
	bool m_hasAuthority = false;
};

//! non-file URI の path にだけ適用する文字大小の比較規則。
//!
//! CaseInsensitive と file URI では path 全体を小文字化する。
//! 既定の CaseSensitive では path の大小文字を保持する。
//! いずれの場合も http と https を除き、先頭の /C: または C: の ASCII ドライブ文字を小文字化する。
//! authority は最初の @ までの userinfo を保持し、それ以降を小文字化する。
//! @ がなければ authority 全体を小文字化する。query と fragment は大小文字を保持する。
//! Unicode の小文字化は Unicode 17.0.0 の既定規則（完全写像と Final_Sigma）を
//! Unicode スカラー値単位で適用し、CRT やプロセスのロケールに依存しない。
//! VS Code の toLowerCase と同じ規則を用いる（#436）。
enum class ENonFileUriCasePolicy : std::uint8_t {
	CaseSensitive,
	CaseInsensitive,
};

//! URI の identity key と比較を集中させる stateless service。
class UriIdentityService final {
public:
	//! 同値判定用の安定 key を返す。key は UI 表示用・永続 format ではない。
	static std::wstring MakeComparisonKey(
		const Uri& uri,
		ENonFileUriCasePolicy nonFilePolicy = ENonFileUriCasePolicy::CaseSensitive
	);

	static bool IsEqual(
		const Uri& left,
		const Uri& right,
		ENonFileUriCasePolicy nonFilePolicy = ENonFileUriCasePolicy::CaseSensitive
	);
};

} // namespace platform::uri
