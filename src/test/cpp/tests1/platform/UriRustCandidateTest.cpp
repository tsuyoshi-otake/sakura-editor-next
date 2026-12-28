/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include "platform/uri/UriRustCandidate.h"
#include <sakura/uri/UriIdentity.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace platform::uri {
namespace {

SakuraUriCandidateStatus CandidateStatus(EUriParseError error) noexcept
{
	switch (error) {
	case EUriParseError::None: return SakuraUriCandidateStatus::Ok;
	case EUriParseError::EmptyInput: return SakuraUriCandidateStatus::EmptyInput;
	case EUriParseError::MissingScheme: return SakuraUriCandidateStatus::MissingScheme;
	case EUriParseError::InvalidScheme: return SakuraUriCandidateStatus::InvalidScheme;
	case EUriParseError::InvalidAuthority: return SakuraUriCandidateStatus::InvalidAuthority;
	case EUriParseError::InvalidPath: return SakuraUriCandidateStatus::InvalidPath;
	case EUriParseError::InvalidQuery: return SakuraUriCandidateStatus::InvalidQuery;
	case EUriParseError::InvalidFragment: return SakuraUriCandidateStatus::InvalidFragment;
	case EUriParseError::InvalidPercentEncoding: return SakuraUriCandidateStatus::InvalidPercentEncoding;
	case EUriParseError::InvalidUtf8: return SakuraUriCandidateStatus::InvalidUtf8;
	case EUriParseError::InvalidWindowsPath: return SakuraUriCandidateStatus::InvalidArgument;
	}
	return SakuraUriCandidateStatus::InternalError;
}

#if defined(SAKURA_UTF16_RUST_CANDIDATE)

void ExpectEquivalent(std::wstring_view text)
{
	const auto cpp = Uri::Parse(text);
	const auto rust = rust_candidate::Parse(text);
	ASSERT_EQ(static_cast<bool>(cpp), static_cast<bool>(rust));
	if (!cpp) {
		EXPECT_EQ(CandidateStatus(cpp.Error()), rust.status);
		return;
	}
	ASSERT_TRUE(rust.value);
	EXPECT_EQ(cpp.Value()->Scheme(), rust.value->scheme);
	EXPECT_EQ(cpp.Value()->Authority(), rust.value->authority);
	EXPECT_EQ(cpp.Value()->Path(), rust.value->path);
	EXPECT_EQ(cpp.Value()->Query(), rust.value->query);
	EXPECT_EQ(cpp.Value()->Fragment(), rust.value->fragment);
	EXPECT_EQ(cpp.Value()->HasAuthority(), rust.value->hasAuthority);
	EXPECT_EQ(cpp.Value()->ToString(), rust.value->serialized);
	EXPECT_EQ(SakuraUriCandidateStatus::Ok, rust.status);
}

void ExpectComponentsEquivalent(
	std::wstring scheme,
	std::wstring authority,
	std::wstring path,
	std::optional<std::wstring> query = std::nullopt,
	std::optional<std::wstring> fragment = std::nullopt,
	bool hasAuthority = false)
{
	const auto cpp = Uri::FromComponents(scheme, authority, path, query, fragment, hasAuthority);
	const auto rust = rust_candidate::FromComponents(
		std::move(scheme), std::move(authority), std::move(path),
		std::move(query), std::move(fragment), hasAuthority);
	ASSERT_EQ(static_cast<bool>(cpp), static_cast<bool>(rust));
	if (!cpp) {
		EXPECT_EQ(CandidateStatus(cpp.Error()), rust.status);
		return;
	}
	ASSERT_TRUE(rust.value);
	EXPECT_EQ(cpp.Value()->Scheme(), rust.value->scheme);
	EXPECT_EQ(cpp.Value()->Authority(), rust.value->authority);
	EXPECT_EQ(cpp.Value()->Path(), rust.value->path);
	EXPECT_EQ(cpp.Value()->Query(), rust.value->query);
	EXPECT_EQ(cpp.Value()->Fragment(), rust.value->fragment);
	EXPECT_EQ(cpp.Value()->HasAuthority(), rust.value->hasAuthority);
	EXPECT_EQ(cpp.Value()->ToString(), rust.value->serialized);
	EXPECT_EQ(SakuraUriCandidateStatus::Ok, rust.status);
}

SakuraUriCandidateSpanV1 Span(std::wstring_view value) noexcept
{
	SakuraUriCandidateSpanV1 span{};
	span.struct_size = sizeof(span);
	span.abi_version = SAKURA_URI_CANDIDATE_ABI_VERSION_V1;
	span.data = reinterpret_cast<const std::uint16_t*>(value.data());
	span.length = static_cast<std::uint64_t>(value.size());
	return span;
}

SakuraUriCandidateMeasureV1 Measure() noexcept
{
	SakuraUriCandidateMeasureV1 measure{};
	measure.struct_size = sizeof(measure);
	measure.abi_version = SAKURA_URI_CANDIDATE_ABI_VERSION_V1;
	return measure;
}

SakuraUriCandidateBufferV1 Buffer(std::vector<std::uint16_t>& storage) noexcept
{
	SakuraUriCandidateBufferV1 buffer{};
	buffer.struct_size = sizeof(buffer);
	buffer.abi_version = SAKURA_URI_CANDIDATE_ABI_VERSION_V1;
	buffer.data = storage.empty() ? nullptr : storage.data();
	buffer.capacity = static_cast<std::uint64_t>(storage.size());
	return buffer;
}

class OutputStorage final {
public:
	OutputStorage(const SakuraUriCandidateMeasureV1& measure, std::uint16_t fill)
		: m_scheme(static_cast<std::size_t>(measure.scheme_length), fill),
		  m_authority(static_cast<std::size_t>(measure.authority_length), fill),
		  m_path(static_cast<std::size_t>(measure.path_length), fill),
		  m_query(static_cast<std::size_t>(measure.query_length), fill),
		  m_fragment(static_cast<std::size_t>(measure.fragment_length), fill),
		  m_serialized(static_cast<std::size_t>(measure.serialized_length), fill),
		  m_fill(fill) {}

	[[nodiscard]] SakuraUriCandidateBuffersV1 Buffers() & noexcept
	{
		SakuraUriCandidateBuffersV1 buffers{};
		buffers.struct_size = sizeof(buffers);
		buffers.abi_version = SAKURA_URI_CANDIDATE_ABI_VERSION_V1;
		buffers.scheme = Buffer(m_scheme);
		buffers.authority = Buffer(m_authority);
		buffers.path = Buffer(m_path);
		buffers.query = Buffer(m_query);
		buffers.fragment = Buffer(m_fragment);
		buffers.serialized = Buffer(m_serialized);
		return buffers;
	}

	void ExpectUnchanged() const
	{
		const auto unchanged = [this](const auto& values) {
			return std::all_of(values.begin(), values.end(),
				[this](std::uint16_t value) { return value == m_fill; });
		};
		EXPECT_TRUE(unchanged(m_scheme));
		EXPECT_TRUE(unchanged(m_authority));
		EXPECT_TRUE(unchanged(m_path));
		EXPECT_TRUE(unchanged(m_query));
		EXPECT_TRUE(unchanged(m_fragment));
		EXPECT_TRUE(unchanged(m_serialized));
	}

private:
	std::vector<std::uint16_t> m_scheme;
	std::vector<std::uint16_t> m_authority;
	std::vector<std::uint16_t> m_path;
	std::vector<std::uint16_t> m_query;
	std::vector<std::uint16_t> m_fragment;
	std::vector<std::uint16_t> m_serialized;
	const std::uint16_t m_fill;
};

TEST(UriRustCandidate, MatchesFrozenParseAndSerializationCorpus)
{
	constexpr std::array cases{
		L"file:///C:/Work%20Files/%E6%97%A5%E6%9C%AC.txt",
		L"DeMo://Example.Test/a%20b/%C3%A9?x=%2F#%F0%90%90%80",
		L"untitled:Untitled-1",
		L"vscode-extension://publisher.extension/repository/item",
		L"demo://host/path",
		L"demo://host/path?",
		L"demo://host/path#",
		L"demo://host/path?#",
		L"demo://host/path#fragment?still-fragment",
		L"demo://host/%41%42%43",
		L"demo://host/\u65e5\u672c\u8a9e",
		L"demo:path",
		L"demo:///path",
	};
	for (const auto* text : cases) {
		SCOPED_TRACE(::testing::Message() << "input length=" << std::wstring_view(text).size());
		ExpectEquivalent(text);
	}
}

TEST(UriRustCandidate, MatchesFrozenMalformedInputAndErrorPrecedence)
{
	const std::array<std::wstring, 18> cases{
		L"",
		L"missing/scheme",
		L"1demo:path",
		L"C:\\not-a-uri",
		L"demo://bad\\host/path",
		L"demo://host/raw space",
		L"demo://host/path?raw space",
		L"demo://host/path#raw space",
		L"demo://host/%C0%AF",
		L"demo://host/%E0%80%AF",
		L"demo://host/%ED%A0%80",
		L"demo://host/%ED%A0%BD%ED%B8%8A",
		L"demo://host/%F0%80%80%80",
		L"demo://host/%F4%90%80%80",
		L"demo://host/%80",
		L"demo://host/%E6%97",
		L"demo://host/%ZZ raw",
		L"demo://host/%2",
	};
	for (const auto& text : cases) {
		SCOPED_TRACE(::testing::Message() << "input length=" << text.size());
		ExpectEquivalent(text);
	}

	std::wstring invalidUtf16 = L"demo://host/";
	invalidUtf16.push_back(static_cast<wchar_t>(0xd800));
	ExpectEquivalent(invalidUtf16);
}

TEST(UriRustCandidate, MatchesFrozenFromComponentsContract)
{
	ExpectComponentsEquivalent(L"demo", L"", L"/path");
	ExpectComponentsEquivalent(L"demo", L"host", L"/path", L"", L"", true);
	ExpectComponentsEquivalent(L"demo", L"\u0130", L"/a \u00e9?#", L"q= ?", L"f# \u00e9", true);
	ExpectComponentsEquivalent(L"1demo", L"", L"/path");
	ExpectComponentsEquivalent(L"demo", L"host", L"/path");
	ExpectComponentsEquivalent(L"demo", L"host", L"path", std::nullopt, std::nullopt, true);

	std::wstring control(1, static_cast<wchar_t>(0x1f));
	ExpectComponentsEquivalent(L"demo", L"", L"/path", control, std::nullopt, true);
	std::wstring surrogate(1, static_cast<wchar_t>(0xd800));
	ExpectComponentsEquivalent(L"demo", L"", L"/path", std::nullopt, surrogate, true);
}

TEST(UriRustCandidate, CapacityFailureDoesNotPartiallyWriteAnyDestination)
{
	const std::wstring text = L"demo://host/path?query#fragment";
	const auto input = Span(text);
	auto measure = Measure();
	ASSERT_EQ(SakuraUriCandidateStatus::Ok,
		sakura_uri_candidate_parse_measure_v1(&input, &measure));
	ASSERT_GT(measure.serialized_length, 0u);

	constexpr std::uint16_t poison = 0x5a5a;
	OutputStorage storage(measure, poison);
	auto buffers = storage.Buffers();
	--buffers.serialized.capacity;
	auto output = Measure();
	output.scheme_length = 77;
	EXPECT_EQ(SakuraUriCandidateStatus::InvalidCapacity,
		sakura_uri_candidate_parse_write_v1(&input, &buffers, &output));
	EXPECT_EQ(std::numeric_limits<std::uint64_t>::max(), output.scheme_length);
	EXPECT_EQ(std::numeric_limits<std::uint32_t>::max(), output.has_query);
	storage.ExpectUnchanged();
}

TEST(UriRustCandidate, InvalidAbiAndOverlappingOutputsFailClosed)
{
	const std::wstring text = L"demo://host/path";
	auto input = Span(text);
	auto output = Measure();
	input.reserved[0] = 1;
	EXPECT_EQ(SakuraUriCandidateStatus::InvalidArgument,
		sakura_uri_candidate_parse_measure_v1(&input, &output));
	EXPECT_EQ(std::numeric_limits<std::uint64_t>::max(), output.path_length);

	input = Span(text);
	auto measure = Measure();
	ASSERT_EQ(SakuraUriCandidateStatus::Ok,
		sakura_uri_candidate_parse_measure_v1(&input, &measure));
	OutputStorage storage(measure, 0x4242);
	auto buffers = storage.Buffers();
	ASSERT_GT(buffers.scheme.capacity, 0u);
	buffers.authority = buffers.scheme;
	output = Measure();
	EXPECT_EQ(SakuraUriCandidateStatus::InvalidArgument,
		sakura_uri_candidate_parse_write_v1(&input, &buffers, &output));
	storage.ExpectUnchanged();
	EXPECT_EQ(std::numeric_limits<std::uint64_t>::max(), output.serialized_length);
}

#else

TEST(UriRustCandidate, IsExplicitlyUnavailableWithoutNativeRustArchive)
{
	const auto result = rust_candidate::Parse(L"demo://host/path");
	EXPECT_FALSE(result);
	EXPECT_EQ(SakuraUriCandidateStatus::Unsupported, result.status);
}

#endif

} // namespace
} // namespace platform::uri
