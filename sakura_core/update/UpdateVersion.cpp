/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "update/UpdateVersion.h"

#include <tuple>

namespace update {
namespace {

//! `4294967295` is ten digits, so nine digits can never overflow and a longer
//! run is refused outright rather than saturated.
constexpr std::size_t kMaximumFieldDigits = 9;

//! Reads one decimal field and advances past it. Returns nothing for an empty
//! run, an over-long run, or a non-digit lead.
std::optional<std::uint32_t> ReadField(std::wstring_view text, std::size_t& index) noexcept
{
	const std::size_t begin = index;
	std::uint32_t value = 0;
	while (index < text.size() && text[index] >= L'0' && text[index] <= L'9') {
		value = value * 10U + static_cast<std::uint32_t>(text[index] - L'0');
		++index;
	}
	const std::size_t digits = index - begin;
	if (digits == 0 || digits > kMaximumFieldDigits) return std::nullopt;
	return value;
}

bool ConsumeLiteral(std::wstring_view text, std::size_t& index, std::wstring_view literal) noexcept
{
	if (text.size() - index < literal.size()) return false;
	if (text.substr(index, literal.size()) != literal) return false;
	index += literal.size();
	return true;
}

//! Both spellings require the same four fields. Publish the build identity
//! only after validating the separator and consuming the complete input.
std::optional<UpdateVersion> ParseFields(std::wstring_view text, std::size_t index, std::wstring_view separator) noexcept
{
	const auto major = ReadField(text, index);
	if (!major || !ConsumeLiteral(text, index, L".")) return std::nullopt;
	const auto minor = ReadField(text, index);
	if (!minor || !ConsumeLiteral(text, index, L".")) return std::nullopt;
	const auto patch = ReadField(text, index);
	if (!patch || !ConsumeLiteral(text, index, separator)) return std::nullopt;
	const auto revision = ReadField(text, index);
	if (!revision || index != text.size()) return std::nullopt;
	return UpdateVersion{ *major, *minor, *patch, *revision };
}

} // namespace

std::strong_ordering UpdateVersion::operator<=>(const UpdateVersion& other) const noexcept
{
	return std::tie(m_revision, m_major, m_minor, m_patch)
		<=> std::tie(other.m_revision, other.m_major, other.m_minor, other.m_patch);
}

std::wstring UpdateVersion::ToProductVersion() const
{
	return std::to_wstring(m_major) + L"." + std::to_wstring(m_minor) + L"."
		+ std::to_wstring(m_patch) + L"." + std::to_wstring(m_revision);
}

std::wstring UpdateVersion::ToReleaseTag() const
{
	return L"v" + std::to_wstring(m_major) + L"." + std::to_wstring(m_minor) + L"."
		+ std::to_wstring(m_patch) + L"-build." + std::to_wstring(m_revision);
}

std::optional<UpdateVersion> ParseProductVersion(std::wstring_view text)
{
	return ParseFields(text, 0, L".");
}

std::optional<UpdateVersion> ParseReleaseTag(std::wstring_view text)
{
	std::size_t index = 0;
	if (index < text.size() && (text[index] == L'v' || text[index] == L'V')) ++index;
	return ParseFields(text, index, L"-build.");
}

bool IsNewerBuild(const UpdateVersion& candidate, const UpdateVersion& current) noexcept
{
	return candidate > current;
}

} // namespace update
