/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include <sakura/uri/UriIdentity.h>

#if __has_include("UriIdentityInternal.h") || __has_include("platform/uri/UriIdentityInternal.h")
#error "sakura_uri_tests consumer can reach the provider private header"
#endif

#include <array>
#include <clocale>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace platform::uri;

std::wstring CodeUnits(std::initializer_list<std::uint32_t> values)
{
	std::wstring result;
	result.reserve(values.size());
	for (const auto value : values) result.push_back(static_cast<wchar_t>(value));
	return result;
}

constexpr wchar_t kComparisonKeySeparator = static_cast<wchar_t>(0x1f);

class ScopedLocale final {
public:
	explicit ScopedLocale(const char* name)
	{
		if (const char* previous = std::setlocale(LC_ALL, nullptr)) {
			m_previous = previous;
			m_isSet = std::setlocale(LC_ALL, name) != nullptr;
		}
	}

	ScopedLocale(const ScopedLocale&) = delete;
	ScopedLocale& operator=(const ScopedLocale&) = delete;

	~ScopedLocale() { Restore(); }

	bool IsSet() const { return m_isSet; }

	bool Restore()
	{
		if (!m_isSet) return true;
		if (std::setlocale(LC_ALL, m_previous.c_str()) == nullptr) return false;
		m_isSet = false;
		return true;
	}

private:
	std::string m_previous;
	bool m_isSet = false;
};

std::wstring ExpectedKey(std::initializer_list<std::wstring_view> fields)
{
	std::wstring expected;
	for (const auto field : fields) {
		expected.append(field);
		expected.push_back(kComparisonKeySeparator);
	}
	return expected;
}

bool ConvertsDrivePathToCanonicalFileUriAndBackWithoutFilesystemResolution()
{
	auto uri = Uri::FromWindowsPath(L"C:\\Work Files\\\u65e5\u672c\u8a9e.txt");
	if (!uri || uri.Value()->ToString() != L"file:///C:/Work%20Files/%E6%97%A5%E6%9C%AC%E8%AA%9E.txt") return false;
	auto path = uri.Value()->ToWindowsPath();
	return path && *path.Value() == L"C:\\Work Files\\\u65e5\u672c\u8a9e.txt";
}

bool ConvertsUncPathToFileUriAndBack()
{
	auto uri = Uri::FromWindowsPath(L"\\\\server\\share\\folder\\note.txt");
	if (!uri || uri.Value()->ToString() != L"file://server/share/folder/note.txt") return false;
	auto path = uri.Value()->ToWindowsPath();
	return path && *path.Value() == L"\\\\server\\share\\folder\\note.txt";
}

bool ConvertsExtendedWindowsPathsToCanonicalFileUrisAndBack()
{
	auto driveUri = Uri::FromWindowsPath(L"\\\\?\\C:\\workspace\\file.txt");
	if (!driveUri || driveUri.Value()->ToString() != L"file:///C:/workspace/file.txt") return false;
	auto drivePath = driveUri.Value()->ToWindowsPath();
	if (!drivePath || *drivePath.Value() != L"C:\\workspace\\file.txt") return false;

	auto uncUri = Uri::FromWindowsPath(L"\\\\?\\UNC\\server\\share\\file.txt");
	if (!uncUri || uncUri.Value()->ToString() != L"file://server/share/file.txt") return false;
	auto uncPath = uncUri.Value()->ToWindowsPath();
	return uncPath && *uncPath.Value() == L"\\\\server\\share\\file.txt";
}

bool ParsesAndSerializesEncodedSpaceAndUnicode()
{
	auto uri = Uri::Parse(L"file:///C:/Work%20Files/%E6%97%A5%E6%9C%AC.txt");
	return uri && uri.Value()->Path() == L"/C:/Work Files/\u65e5\u672c.txt"
		&& uri.Value()->ToString() == L"file:///C:/Work%20Files/%E6%97%A5%E6%9C%AC.txt";
}

bool ParsesComponentsAndPreservesDecodedFields()
{
	const auto astral = CodeUnits({0xd801, 0xdc00});
	auto uri = Uri::Parse(L"DeMo://Example.Test/a%20b/%C3%A9?x=%2F#%F0%90%90%80");
	const auto expectedPath = std::wstring{L"/a b/"} + CodeUnits({0x00e9});
	if (!uri || uri.Value()->Path() != expectedPath || !uri.Value()->Fragment() || *uri.Value()->Fragment() != astral) return false;
	return uri && uri.Value()->Scheme() == L"demo"
		&& uri.Value()->Authority() == L"Example.Test"
		&& uri.Value()->HasAuthority()
		&& uri.Value()->Path() == expectedPath
		&& uri.Value()->Query() && *uri.Value()->Query() == L"x=/"
		&& uri.Value()->Fragment() && *uri.Value()->Fragment() == astral
		&& uri.Value()->ToString() == L"demo://Example.Test/a%20b/%C3%A9?x=/#%F0%90%90%80";
}

bool EncodesComponentsWithComponentSpecificPercentRules()
{
	const auto authority = CodeUnits({0x0130});
	const auto path = std::wstring{L"/a "} + CodeUnits({0x00e9}) + L"?#";
	const auto query = std::wstring{L"q= ?"};
	const auto fragment = std::wstring{L"f# "} + CodeUnits({0x00e9});
	auto uri = Uri::FromComponents(L"demo", authority, path, query, fragment, true);
	return uri && uri.Value()->ToString() == L"demo://%C4%B0/a%20%C3%A9%3F%23?q=%20?#f%23%20%C3%A9";
}

bool SupportsUntitledAndArbitrarySchemes()
{
	auto untitled = Uri::Parse(L"untitled:Untitled-1");
	auto extension = Uri::Parse(L"git+demo://Example.Test/repository/item");
	return untitled && untitled.Value()->Scheme() == L"untitled" && untitled.Value()->Path() == L"Untitled-1"
		&& untitled.Value()->ToString() == L"untitled:Untitled-1" && extension
		&& extension.Value()->Scheme() == L"git+demo" && extension.Value()->Authority() == L"Example.Test"
		&& extension.Value()->Path() == L"/repository/item";
}

bool RejectsMalformedUtf8AndCesu8PercentRuns()
{
	struct InvalidUri {
		const wchar_t* text;
		const EUriParseError error;
	};
	const std::array cases{
		InvalidUri{L"demo://host/%C0%AF", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/%E0%80%AF", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/%ED%A0%80", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/%ED%A0%BD%ED%B8%8A", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/%F0%80%80%80", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/%F4%90%80%80", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/%80", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/%E6%97", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/%ZZ", EUriParseError::InvalidPercentEncoding},
		InvalidUri{L"demo://host/%2", EUriParseError::InvalidPercentEncoding},
		InvalidUri{L"demo://host/path?%C0%AF", EUriParseError::InvalidUtf8},
		InvalidUri{L"demo://host/path#%ED%A0%80", EUriParseError::InvalidUtf8},
	};
	for (const auto& item : cases) {
		auto uri = Uri::Parse(item.text);
		if (uri || uri.Error() != item.error) return false;
	}
	return true;
}

bool PreservesQueryAndFragmentAsDistinctComponents()
{
	auto uri = Uri::Parse(L"demo://host/path?line=3%20and%204#section%202");
	return uri && uri.Value()->Query() && uri.Value()->Fragment()
		&& *uri.Value()->Query() == L"line=3 and 4" && *uri.Value()->Fragment() == L"section 2"
		&& uri.Value()->ToString() == L"demo://host/path?line=3%20and%204#section%202";
}

bool PreservesAbsentAndEmptyQueryAndFragmentValues()
{
	auto absent = Uri::Parse(L"demo://host/path");
	auto emptyQuery = Uri::Parse(L"demo://host/path?");
	auto emptyFragment = Uri::Parse(L"demo://host/path#");
	auto emptyBoth = Uri::Parse(L"demo://host/path?#");
	return absent && emptyQuery && emptyFragment && emptyBoth
		&& !absent.Value()->Query() && !absent.Value()->Fragment()
		&& emptyQuery.Value()->Query() && emptyQuery.Value()->Query()->empty() && !emptyQuery.Value()->Fragment()
		&& !emptyFragment.Value()->Query() && emptyFragment.Value()->Fragment() && emptyFragment.Value()->Fragment()->empty()
		&& emptyBoth.Value()->Query() && emptyBoth.Value()->Query()->empty()
		&& emptyBoth.Value()->Fragment() && emptyBoth.Value()->Fragment()->empty()
		&& absent.Value()->ToString() == L"demo://host/path"
		&& emptyQuery.Value()->ToString() == L"demo://host/path?"
		&& emptyFragment.Value()->ToString() == L"demo://host/path#"
		&& emptyBoth.Value()->ToString() == L"demo://host/path?#";
}

bool FileIdentityIsCaseInsensitiveWithoutRealPathResolution()
{
	auto first = Uri::Parse(L"file:///C:/Workspace/ReadMe.md");
	auto second = Uri::Parse(L"FILE:///c:/workspace/readme.md");
	auto changedQuery = Uri::Parse(L"file:///c:/workspace/readme.md?view=Preview");
	return first && second && changedQuery && UriIdentityService::IsEqual(*first.Value(), *second.Value())
		&& !UriIdentityService::IsEqual(*first.Value(), *changedQuery.Value());
}

bool LocalhostAndAuthoritySyntaxShareLocalFileIdentity()
{
	auto canonical = Uri::Parse(L"file:///C:/Workspace/ReadMe.md");
	auto localhost = Uri::Parse(L"file://localhost/c:/workspace/readme.md");
	auto authorityLess = Uri::Parse(L"file:/c:/workspace/readme.md");
	return canonical && localhost && authorityLess
		&& UriIdentityService::IsEqual(*canonical.Value(), *localhost.Value())
		&& UriIdentityService::IsEqual(*canonical.Value(), *authorityLess.Value());
}

bool ComparisonKeyIsByteExactAndTracksComponentPresence()
{
	auto canonical = Uri::Parse(L"file:///C:/Workspace/ReadMe.md");
	auto alias = Uri::Parse(L"FILE://localhost/c:/workspace/readme.md");
	auto emptyQuery = Uri::Parse(L"file:///C:/Workspace/ReadMe.md?");
	if (!canonical || !alias || !emptyQuery) return false;
	std::wstring expected;
	expected.append(L"4:file");
	expected.push_back(kComparisonKeySeparator);
	expected.append(L"1");
	expected.push_back(kComparisonKeySeparator);
	expected.append(L"0:");
	expected.push_back(kComparisonKeySeparator);
	expected.append(L"23:/c:/workspace/readme.md");
	expected.push_back(kComparisonKeySeparator);
	expected.append(L"0");
	expected.push_back(kComparisonKeySeparator);
	expected.append(L"0:");
	expected.push_back(kComparisonKeySeparator);
	expected.append(L"0");
	expected.push_back(kComparisonKeySeparator);
	expected.append(L"0:");
	expected.push_back(kComparisonKeySeparator);
	return UriIdentityService::MakeComparisonKey(*canonical.Value()) == expected
		&& UriIdentityService::MakeComparisonKey(*alias.Value()) == expected
		&& UriIdentityService::IsEqual(*canonical.Value(), *alias.Value())
		&& !UriIdentityService::IsEqual(*canonical.Value(), *emptyQuery.Value());
}

bool NonFileCasePolicyIsExplicit()
{
	const auto original = Uri::Parse(L"demo://Host/Path?Name=Value#Anchor");
	const auto lowerHost = Uri::Parse(L"demo://host/Path?Name=Value#Anchor");
	const auto lowerPath = Uri::Parse(L"demo://Host/path?Name=Value#Anchor");
	const auto lowerQuery = Uri::Parse(L"demo://Host/Path?name=value#Anchor");
	const auto lowerFragment = Uri::Parse(L"demo://Host/Path?Name=Value#anchor");
	if (!original || !lowerHost || !lowerPath || !lowerQuery || !lowerFragment) return false;

	for (const auto policy : {ENonFileUriCasePolicy::CaseSensitive, ENonFileUriCasePolicy::CaseInsensitive}) {
		if (!UriIdentityService::IsEqual(*original.Value(), *lowerHost.Value(), policy)
			|| UriIdentityService::IsEqual(*original.Value(), *lowerQuery.Value(), policy)
			|| UriIdentityService::IsEqual(*original.Value(), *lowerFragment.Value(), policy)) return false;
	}
	return !UriIdentityService::IsEqual(*original.Value(), *lowerPath.Value(), ENonFileUriCasePolicy::CaseSensitive)
		&& UriIdentityService::IsEqual(*original.Value(), *lowerPath.Value(), ENonFileUriCasePolicy::CaseInsensitive);
}

bool FreezesUnicodeLowercaseSentinels()
{
	ScopedLocale locale("Japanese");
	if (!locale.IsSet()) return false;

	const auto deseretCapital = CodeUnits({0xd801, 0xdc00});
	const auto deseretSmall = CodeUnits({0xd801, 0xdc28});
	const auto dotted = Uri::FromComponents(L"demo", L"\u0130", L"/path", std::nullopt, std::nullopt, true);
	const auto dottedLower = Uri::FromComponents(L"demo", L"i\u0307", L"/path", std::nullopt, std::nullopt, true);
	const auto asciiI = Uri::FromComponents(L"demo", L"i", L"/path", std::nullopt, std::nullopt, true);
	const auto deseretUpper = Uri::FromComponents(L"demo", L"Host", std::wstring{L"/"} + deseretCapital, std::nullopt, std::nullopt, true);
	const auto deseretLower = Uri::FromComponents(L"demo", L"host", std::wstring{L"/"} + deseretSmall, std::nullopt, std::nullopt, true);

	constexpr auto policy = ENonFileUriCasePolicy::CaseInsensitive;
	const bool passed = dotted && dottedLower && asciiI && deseretUpper && deseretLower
		&& UriIdentityService::IsEqual(*dotted.Value(), *dottedLower.Value(), policy)
		&& !UriIdentityService::IsEqual(*dotted.Value(), *asciiI.Value(), policy)
		&& UriIdentityService::IsEqual(*deseretUpper.Value(), *deseretLower.Value(), policy)
		&& UriIdentityService::MakeComparisonKey(*dotted.Value(), policy) == ExpectedKey({
			L"4:demo", L"1", L"2:i\u0307", L"5:/path", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::MakeComparisonKey(*deseretUpper.Value(), policy) == ExpectedKey({
			L"4:demo", L"1", L"4:host", std::wstring{L"3:/"} + deseretSmall, L"0", L"0:", L"0", L"0:"});

	const bool restored = locale.Restore();
	return passed && restored;
}

bool FreezesFileAndNonFileKeyFields()
{
	ScopedLocale locale("Japanese");
	if (!locale.IsSet()) return false;

	const auto local = Uri::Parse(L"FILE://LocalHost/C:/ReadMe.TXT?Query#Frag");
	const auto unc = Uri::Parse(L"file://Server/Share/ReadMe.TXT");
	const auto nonFile = Uri::Parse(L"DeMo://Host/Path?Query#Frag");
	bool passed = local && unc && nonFile
		&& UriIdentityService::MakeComparisonKey(*local.Value()) == ExpectedKey({
			L"4:file", L"1", L"0:", L"14:/c:/readme.txt", L"1", L"5:Query", L"1", L"4:Frag"})
		&& UriIdentityService::MakeComparisonKey(*unc.Value()) == ExpectedKey({
			L"4:file", L"1", L"6:server", L"17:/share/readme.txt", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::MakeComparisonKey(*nonFile.Value(), ENonFileUriCasePolicy::CaseSensitive) == ExpectedKey({
			L"4:demo", L"1", L"4:host", L"5:/Path", L"1", L"5:Query", L"1", L"4:Frag"})
		&& UriIdentityService::MakeComparisonKey(*nonFile.Value(), ENonFileUriCasePolicy::CaseInsensitive) == ExpectedKey({
			L"4:demo", L"1", L"4:host", L"5:/path", L"1", L"5:Query", L"1", L"4:Frag"});

	const auto cyrillic = Uri::Parse(L"file:///C:/\u0414.txt");
	const auto latinCapital = Uri::Parse(L"file:///C:/\u00c9.txt");
	const auto latinSmall = Uri::Parse(L"file:///C:/\u00e9.txt");
	passed = passed && cyrillic && latinCapital && latinSmall
		&& UriIdentityService::MakeComparisonKey(*cyrillic.Value()) == ExpectedKey({
			L"4:file", L"1", L"0:", L"9:/c:/\u0434.txt", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::MakeComparisonKey(*latinCapital.Value()) == ExpectedKey({
			L"4:file", L"1", L"0:", L"9:/c:/\u00e9.txt", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::IsEqual(*latinCapital.Value(), *latinSmall.Value());

	const bool restored = locale.Restore();
	return passed && restored;
}

bool CheckNonFilePathFold(std::wstring_view input, std::wstring_view expectedFold)
{
	const auto uri = Uri::Parse(std::wstring{L"demo://host/"}.append(input));
	if (!uri) return false;
	const auto key = UriIdentityService::MakeComparisonKey(*uri.Value(), ENonFileUriCasePolicy::CaseInsensitive);
	const auto pathField = (std::to_wstring(1 + expectedFold.size()) + L":/").append(expectedFold);
	return key == ExpectedKey({L"4:demo", L"1", L"4:host", pathField, L"0", L"0:", L"0", L"0:"});
}

using Fold = std::array<std::wstring_view, 2>;

bool FreezesUnicodeLowercaseFoldTable()
{
	ScopedLocale locale("Japanese");
	if (!locale.IsSet()) return false;

	const auto deseretCapital = CodeUnits({0xd801, 0xdc00});
	const auto deseretSmall = CodeUnits({0xd801, 0xdc28});
	const std::array folds{
		Fold{L"I", L"i"},
		Fold{L"\u0178", L"\u00ff"},
		Fold{L"\u0391", L"\u03b1"},
		Fold{L"\u03a3", L"\u03c3"}, // The preceding slash is not Cased.
		Fold{L"\u0401", L"\u0451"},
		Fold{L"\u0414", L"\u0434"},
		Fold{L"\u2160", L"\u2170"},
		Fold{L"\u24b6", L"\u24d0"},
		Fold{L"\u10a0", L"\u2d00"},
		Fold{L"\uff21", L"\uff41"},
		Fold{L"\uff3a", L"\uff5a"},
		Fold{L"\u00c0", L"\u00e0"},
		Fold{L"\u00c9", L"\u00e9"},
		Fold{L"\u00d6", L"\u00f6"},
		Fold{L"\u00de", L"\u00fe"},
		Fold{L"\u00df", L"\u00df"},
		Fold{L"\u0130", L"i\u0307"},
		Fold{L"\u1e9e", L"\u00df"},
		Fold{L"\u2126", L"\u03c9"},
		Fold{L"\u212a", L"k"},
		Fold{L"\u01c5", L"\u01c6"},
		Fold{L"\u13a0", L"\uab70"},
		Fold{L"\uab70", L"\uab70"},
		Fold{L"\u1c90", L"\u10d0"},
		Fold{deseretCapital, deseretSmall},
	};
	bool passed = true;
	for (const auto& [input, expected] : folds) {
		if (!CheckNonFilePathFold(input, expected)) passed = false;
	}

	const bool restored = locale.Restore();
	return passed && restored;
}

bool FoldIgnoresTheProcessLocale()
{
	constexpr std::array folds{
		Fold{L"I", L"i"},
		Fold{L"\u0178", L"\u00ff"},
		Fold{L"\u0414", L"\u0434"},
		Fold{L"\uff21", L"\uff41"},
		Fold{L"\u00c9", L"\u00e9"},
	};

	for (const auto* localeName : {"C", "Japanese"}) {
		ScopedLocale locale(localeName);
		if (!locale.IsSet()) return false;
		bool passed = true;
		for (const auto& [input, expected] : folds) {
			if (!CheckNonFilePathFold(input, expected)) passed = false;
		}
		const bool restored = locale.Restore();
		if (!passed || !restored) return false;
	}
	return true;
}

bool AppliesFinalSigmaContextLikeVsCode()
{
	constexpr std::array folds{
		Fold{L"/\u0391\u03a3", L"/\u03b1\u03c2"},
		Fold{L"/\u0391\u03a3.txt", L"/\u03b1\u03c3.txt"},
		Fold{L"/\u0391\u03a3/x", L"/\u03b1\u03c2/x"},
		Fold{L"/\u03a3", L"/\u03c3"},
		Fold{L"/\u0391\u03a3\u0391", L"/\u03b1\u03c3\u03b1"},
		Fold{L"/\u0391'\u03a3", L"/\u03b1'\u03c2"},
		Fold{L"/\u0391\u0301\u03a3", L"/\u03b1\u0301\u03c2"},
		Fold{L"/\u0391\u03a3\u0301\u0391", L"/\u03b1\u03c3\u0301\u03b1"},
		Fold{L"/\u0391\u03a3\u0301", L"/\u03b1\u03c2\u0301"},
	};
	for (const auto& [path, expected] : folds) {
		const auto uri = Uri::FromComponents(L"demo", L"host", std::wstring{path}, std::nullopt, std::nullopt, true);
		if (!uri) return false;
		const auto pathField = (std::to_wstring(expected.size()) + L":").append(expected);
		const auto key = UriIdentityService::MakeComparisonKey(*uri.Value(), ENonFileUriCasePolicy::CaseInsensitive);
		if (key != ExpectedKey({L"4:demo", L"1", L"4:host", pathField, L"0", L"0:", L"0", L"0:"})) return false;
	}

	const auto file = Uri::Parse(L"file:///C:/\u0391\u03a3.txt");
	return file && UriIdentityService::MakeComparisonKey(*file.Value()) == ExpectedKey({
		L"4:file", L"1", L"0:", L"10:/c:/\u03b1\u03c3.txt", L"0", L"0:", L"0", L"0:"});
}

bool FileIdentityFoldsLatin1AndSupplementaryCapitals()
{
	// VS Code ExtUri.getComparisonKey uses uri.path.toLowerCase() (microsoft/vscode 733a99842b0e).
	const auto parseFile = [](std::wstring_view name) {
		return Uri::Parse(std::wstring{L"file:///C:/"}.append(name).append(L".txt"));
	};
	const auto deseretCapital = CodeUnits({0xd801, 0xdc00});
	const auto deseretSmall = CodeUnits({0xd801, 0xdc28});
	const std::array folds{
		Fold{L"\u00c9", L"\u00e9"},
		Fold{L"\u212a", L"k"},
		Fold{L"\u2126", L"\u03c9"},
		Fold{deseretCapital, deseretSmall},
		Fold{L"\u0130", L"i\u0307"},
		Fold{L"\u1e9e", L"\u00df"},
	};
	for (const auto& [input, expected] : folds) {
		const auto upper = parseFile(input);
		const auto lower = parseFile(expected);
		if (!upper || !lower || !UriIdentityService::IsEqual(*upper.Value(), *lower.Value())) return false;
	}

	const auto dotted = parseFile(L"\u0130");
	const auto asciiI = parseFile(L"i");
	const auto capitalSharpS = parseFile(L"\u1e9e");
	const auto doubleS = parseFile(L"ss");
	return dotted && asciiI && capitalSharpS && doubleS
		&& !UriIdentityService::IsEqual(*dotted.Value(), *asciiI.Value())
		&& !UriIdentityService::IsEqual(*capitalSharpS.Value(), *doubleS.Value());
}

bool NonFileHostIsLowercasedUnderEveryPathPolicy()
{
	const auto upperHost = Uri::Parse(L"demo://Host:8042/Path");
	const auto mixedHost = Uri::Parse(L"demo://hOSt:8042/Path");
	const auto lowerPath = Uri::Parse(L"demo://Host:8042/path");
	if (!upperHost || !mixedHost || !lowerPath) return false;

	const auto sensitiveKey = ExpectedKey({
		L"4:demo", L"1", L"9:host:8042", L"5:/Path", L"0", L"0:", L"0", L"0:"});
	return UriIdentityService::MakeComparisonKey(*upperHost.Value()) == sensitiveKey
		&& UriIdentityService::MakeComparisonKey(*mixedHost.Value()) == sensitiveKey
		&& !UriIdentityService::IsEqual(*upperHost.Value(), *lowerPath.Value())
		&& UriIdentityService::MakeComparisonKey(*upperHost.Value(), ENonFileUriCasePolicy::CaseInsensitive) == ExpectedKey({
			L"4:demo", L"1", L"9:host:8042", L"5:/path", L"0", L"0:", L"0", L"0:"});
}

bool UserinfoKeepsItsCaseWhileTheHostFolds()
{
	const auto upperUserinfo = Uri::Parse(L"file://User:Pass@Server/C:/X");
	const auto lowerUserinfo = Uri::Parse(L"file://user:pass@SERVER/C:/X");
	const auto userOnly = Uri::Parse(L"demo://User@Host/Path");
	const auto decodedAt = Uri::Parse(L"demo://User:p%40Ss@Host/Path");
	return upperUserinfo && lowerUserinfo && userOnly && decodedAt
		&& UriIdentityService::MakeComparisonKey(*upperUserinfo.Value()) == ExpectedKey({
			L"4:file", L"1", L"16:User:Pass@server", L"5:/c:/x", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::MakeComparisonKey(*lowerUserinfo.Value()) == ExpectedKey({
			L"4:file", L"1", L"16:user:pass@server", L"5:/c:/x", L"0", L"0:", L"0", L"0:"})
		&& !UriIdentityService::IsEqual(*upperUserinfo.Value(), *lowerUserinfo.Value())
		&& UriIdentityService::MakeComparisonKey(*userOnly.Value(), ENonFileUriCasePolicy::CaseInsensitive) == ExpectedKey({
			L"4:demo", L"1", L"9:User@host", L"5:/path", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::MakeComparisonKey(*decodedAt.Value()) == ExpectedKey({
			L"4:demo", L"1", L"14:User:p@ss@host", L"5:/Path", L"0", L"0:", L"0", L"0:"});
}

bool QueryAndFragmentCaseSurvivesEveryPathPolicy()
{
	const auto original = Uri::Parse(L"demo://host/Path?Name=Value#Anchor");
	const auto lowerQuery = Uri::Parse(L"demo://host/Path?name=value#Anchor");
	const auto lowerFragment = Uri::Parse(L"demo://host/Path?Name=Value#anchor");
	const auto file = Uri::Parse(L"file:///C:/X?Q#F");
	if (!original || !lowerQuery || !lowerFragment || !file) return false;

	for (const auto policy : {ENonFileUriCasePolicy::CaseSensitive, ENonFileUriCasePolicy::CaseInsensitive}) {
		if (UriIdentityService::IsEqual(*original.Value(), *lowerQuery.Value(), policy)
			|| UriIdentityService::IsEqual(*original.Value(), *lowerFragment.Value(), policy)) return false;
	}
	return UriIdentityService::MakeComparisonKey(*original.Value(), ENonFileUriCasePolicy::CaseInsensitive) == ExpectedKey({
		L"4:demo", L"1", L"4:host", L"5:/path", L"1", L"10:Name=Value", L"1", L"6:Anchor"})
		&& UriIdentityService::MakeComparisonKey(*file.Value()) == ExpectedKey({
			L"4:file", L"1", L"0:", L"5:/c:/x", L"1", L"1:Q", L"1", L"1:F"});
}

bool DriveLetterPrefixFoldsForNonHttpSchemesLikeVsCode()
{
	const auto matches = [](std::wstring_view input, std::initializer_list<std::wstring_view> fields) {
		const auto uri = Uri::Parse(input);
		return uri && UriIdentityService::MakeComparisonKey(*uri.Value()) == ExpectedKey(fields);
	};
	const auto upperDrive = Uri::Parse(L"demo://host/C:/Path");
	const auto lowerDrive = Uri::Parse(L"demo://host/c:/Path");
	const auto lowerPath = Uri::Parse(L"demo://host/c:/path");
	const auto https = Uri::Parse(L"https://host/C:/Path");
	return upperDrive && lowerDrive && lowerPath && https
		&& UriIdentityService::MakeComparisonKey(*upperDrive.Value()) == ExpectedKey({
			L"4:demo", L"1", L"4:host", L"8:/c:/Path", L"0", L"0:", L"0", L"0:"})
		&& matches(L"demo:C:Path", {L"4:demo", L"0", L"0:", L"6:c:Path", L"0", L"0:", L"0", L"0:"})
		&& matches(L"demo:/C:", {L"4:demo", L"0", L"0:", L"3:/c:", L"0", L"0:", L"0", L"0:"})
		&& matches(L"demo:/a/C:/Path", {L"4:demo", L"0", L"0:", L"10:/a/C:/Path", L"0", L"0:", L"0", L"0:"})
		&& matches(L"http://host/C:/Path", {L"4:http", L"1", L"4:host", L"8:/C:/Path", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::MakeComparisonKey(*https.Value()) == ExpectedKey({
			L"5:https", L"1", L"4:host", L"8:/C:/Path", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::MakeComparisonKey(*https.Value(), ENonFileUriCasePolicy::CaseInsensitive) == ExpectedKey({
			L"5:https", L"1", L"4:host", L"8:/c:/path", L"0", L"0:", L"0", L"0:"})
		&& UriIdentityService::IsEqual(*upperDrive.Value(), *lowerDrive.Value())
		&& !UriIdentityService::IsEqual(*upperDrive.Value(), *lowerPath.Value());
}

bool RejectsInvalidComponentConstructionExplicitly()
{
	auto invalidScheme = Uri::FromComponents(L"1demo", L"", L"/path");
	auto authorityWithoutMarker = Uri::FromComponents(L"demo", L"host", L"/path");
	auto pathWithoutLeadingSlash = Uri::FromComponents(L"demo", L"host", L"path", std::nullopt, std::nullopt, true);
	auto invalidQuery = Uri::FromComponents(L"demo", L"", L"/path", CodeUnits({0x1f}), std::nullopt, true);
	auto invalidFragment = Uri::FromComponents(L"demo", L"", L"/path", std::nullopt, CodeUnits({0xd800}), true);
	return !invalidScheme && invalidScheme.Error() == EUriParseError::InvalidScheme
		&& !authorityWithoutMarker && authorityWithoutMarker.Error() == EUriParseError::InvalidAuthority
		&& !pathWithoutLeadingSlash && pathWithoutLeadingSlash.Error() == EUriParseError::InvalidPath
		&& !invalidQuery && invalidQuery.Error() == EUriParseError::InvalidQuery
		&& !invalidFragment && invalidFragment.Error() == EUriParseError::InvalidFragment;
}

bool RejectsInvalidUriAndWindowsPathInputsExplicitly()
{
	auto noScheme = Uri::Parse(L"C:\\not-a-uri");
	auto malformedPercent = Uri::Parse(L"file:///C:/bad%2");
	auto malformedUtf8 = Uri::Parse(L"file:///C:/bad%E6%97");
	auto relativePath = Uri::FromWindowsPath(L"relative\\file.txt");
	auto devicePath = Uri::FromWindowsPath(L"\\\\.\\pipe\\sakura");
	auto emptyUncShare = Uri::FromWindowsPath(L"\\\\server\\\\file.txt");
	return !noScheme && noScheme.Error() == EUriParseError::InvalidPath
		&& !malformedPercent && malformedPercent.Error() == EUriParseError::InvalidPercentEncoding
		&& !malformedUtf8 && malformedUtf8.Error() == EUriParseError::InvalidUtf8
		&& !relativePath && relativePath.Error() == EUriParseError::InvalidWindowsPath
		&& !devicePath && devicePath.Error() == EUriParseError::InvalidWindowsPath
		&& !emptyUncShare && emptyUncShare.Error() == EUriParseError::InvalidWindowsPath;
}

bool TransfersOnlySuccessfulConversionsAndPreservesTypedErrors()
{
	auto uri = Uri::FromWindowsPath(L"C:\\Work\\a file.txt");
	if (!uri || uri.Error() != EUriParseError::None) return false;
	auto path = std::move(uri).TakeValue().ToWindowsPath();
	if (!path || path.Error() != EUriWindowsPathError::None
		|| std::move(path).TakeValue() != L"C:\\Work\\a file.txt") return false;

	auto nonFile = Uri::Parse(L"untitled:note");
	if (!nonFile) return false;
	auto unsupported = nonFile.Value()->ToWindowsPath();
	if (unsupported || unsupported.Error() != EUriWindowsPathError::NotFileUri
		|| std::move(unsupported).ToOptional()) return false;

	auto invalid = Uri::Parse(L"file:///no-drive");
	if (!invalid) return false;
	auto invalidPath = invalid.Value()->ToWindowsPath();
	return !invalidPath && !invalidPath.Value() && invalidPath.Error() == EUriWindowsPathError::InvalidFileUri
		&& !Uri::Parse(L"bad%").ToOptional();
}

struct TestCase {
	const std::string_view name;
	bool (*const run)();
};

constexpr std::array kTests{
	TestCase{"TransfersOnlySuccessfulConversionsAndPreservesTypedErrors", TransfersOnlySuccessfulConversionsAndPreservesTypedErrors},
	TestCase{"ConvertsDrivePathToCanonicalFileUriAndBackWithoutFilesystemResolution", ConvertsDrivePathToCanonicalFileUriAndBackWithoutFilesystemResolution},
	TestCase{"ConvertsUncPathToFileUriAndBack", ConvertsUncPathToFileUriAndBack},
	TestCase{"ConvertsExtendedWindowsPathsToCanonicalFileUrisAndBack", ConvertsExtendedWindowsPathsToCanonicalFileUrisAndBack},
	TestCase{"ParsesAndSerializesEncodedSpaceAndUnicode", ParsesAndSerializesEncodedSpaceAndUnicode},
	TestCase{"ParsesComponentsAndPreservesDecodedFields", ParsesComponentsAndPreservesDecodedFields},
	TestCase{"EncodesComponentsWithComponentSpecificPercentRules", EncodesComponentsWithComponentSpecificPercentRules},
	TestCase{"SupportsUntitledAndArbitrarySchemes", SupportsUntitledAndArbitrarySchemes},
	TestCase{"PreservesQueryAndFragmentAsDistinctComponents", PreservesQueryAndFragmentAsDistinctComponents},
	TestCase{"PreservesAbsentAndEmptyQueryAndFragmentValues", PreservesAbsentAndEmptyQueryAndFragmentValues},
	TestCase{"RejectsMalformedUtf8AndCesu8PercentRuns", RejectsMalformedUtf8AndCesu8PercentRuns},
	TestCase{"FileIdentityIsCaseInsensitiveWithoutRealPathResolution", FileIdentityIsCaseInsensitiveWithoutRealPathResolution},
	TestCase{"LocalhostAndAuthoritySyntaxShareLocalFileIdentity", LocalhostAndAuthoritySyntaxShareLocalFileIdentity},
	TestCase{"ComparisonKeyIsByteExactAndTracksComponentPresence", ComparisonKeyIsByteExactAndTracksComponentPresence},
	TestCase{"NonFileCasePolicyIsExplicit", NonFileCasePolicyIsExplicit},
	TestCase{"FreezesUnicodeLowercaseSentinels", FreezesUnicodeLowercaseSentinels},
	TestCase{"FreezesFileAndNonFileKeyFields", FreezesFileAndNonFileKeyFields},
	TestCase{"FreezesUnicodeLowercaseFoldTable", FreezesUnicodeLowercaseFoldTable},
	TestCase{"FoldIgnoresTheProcessLocale", FoldIgnoresTheProcessLocale},
	TestCase{"AppliesFinalSigmaContextLikeVsCode", AppliesFinalSigmaContextLikeVsCode},
	TestCase{"FileIdentityFoldsLatin1AndSupplementaryCapitals", FileIdentityFoldsLatin1AndSupplementaryCapitals},
	TestCase{"NonFileHostIsLowercasedUnderEveryPathPolicy", NonFileHostIsLowercasedUnderEveryPathPolicy},
	TestCase{"UserinfoKeepsItsCaseWhileTheHostFolds", UserinfoKeepsItsCaseWhileTheHostFolds},
	TestCase{"QueryAndFragmentCaseSurvivesEveryPathPolicy", QueryAndFragmentCaseSurvivesEveryPathPolicy},
	TestCase{"DriveLetterPrefixFoldsForNonHttpSchemesLikeVsCode", DriveLetterPrefixFoldsForNonHttpSchemesLikeVsCode},
	TestCase{"RejectsInvalidComponentConstructionExplicitly", RejectsInvalidComponentConstructionExplicitly},
	TestCase{"RejectsInvalidUriAndWindowsPathInputsExplicitly", RejectsInvalidUriAndWindowsPathInputsExplicitly},
};

bool Matches(std::string_view fullName, std::string_view filter)
{
	if (filter.empty() || filter == "*") return true;
	const auto star = filter.find('*');
	if (star == std::string_view::npos) return fullName == filter;
	const auto prefix = filter.substr(0, star);
	const auto suffix = filter.substr(star + 1);
	return fullName.starts_with(prefix) && fullName.ends_with(suffix)
		&& fullName.size() >= prefix.size() + suffix.size();
}

} // namespace

int main(int argc, char** argv)
{
	std::string_view filter = "UriIdentity.*";
	for (int index = 1; index < argc; ++index) {
		const std::string_view argument = argv[index];
		if (argument == "--gtest_list_tests") {
			std::cout << "UriIdentity.\n";
			for (const auto& test : kTests) std::cout << "  " << test.name << '\n';
			return 0;
		}
		constexpr std::string_view prefix = "--gtest_filter=";
		if (argument.starts_with(prefix)) filter = argument.substr(prefix.size());
	}

	int selected = 0;
	int failed = 0;
	for (const auto& test : kTests) {
		const std::string fullName = "UriIdentity." + std::string(test.name);
		if (!Matches(fullName, filter)) continue;
		++selected;
		const bool passed = test.run();
		std::cout << (passed ? "[       OK ] " : "[  FAILED  ] ") << fullName << '\n';
		if (!passed) ++failed;
	}
	std::cout << "[==========] " << selected << " tests ran; " << failed << " failed.\n";
	return failed == 0 && selected > 0 ? 0 : 1;
}
