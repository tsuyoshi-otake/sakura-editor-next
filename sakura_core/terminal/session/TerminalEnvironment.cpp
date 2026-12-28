/*! @file @brief Bounded ConPTY child environment construction. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "terminal/session/TerminalEnvironment.h"

#include <algorithm>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <utility>
#include <windows.h>

namespace terminal {
namespace {

constexpr std::size_t kMaximumOverrides = 64;
constexpr std::size_t kMaximumPathDirectories = 16;
constexpr std::size_t kMaximumVariableNameCharacters = 128;
constexpr std::size_t kMaximumVariableValueCharacters = 16u * 1024u;
// CreateProcessW accepts at most 32,767 characters including the final NUL.
constexpr std::size_t kMaximumEnvironmentCharacters = 32767;

bool ContainsNul( std::wstring_view value ) noexcept
{
	return value.find(L'\0') != std::wstring_view::npos;
}

bool IsValidVariableName( std::wstring_view name ) noexcept
{
	return !name.empty() && name.size() <= kMaximumVariableNameCharacters
		&& name.find(L'=') == std::wstring_view::npos && !ContainsNul(name);
}

bool IsValidVariableValue( std::wstring_view value ) noexcept
{
	return value.size() <= kMaximumVariableValueCharacters && !ContainsNul(value);
}

bool IsHiddenDriveEntry( std::wstring_view value ) noexcept
{
	return value.size() >= 4 && value[0] == L'=' && value[2] == L':' && value[3] == L'=';
}

std::wstring_view EntryName( std::wstring_view entry ) noexcept
{
	if( IsHiddenDriveEntry(entry) ) return entry.substr(0, 3);
	const auto separator = entry.find(L'=');
	return separator == std::wstring_view::npos ? std::wstring_view{} : entry.substr(0, separator);
}

// Windows compares environment names independently of the host's CRT locale.
int CompareNames( std::wstring_view left, std::wstring_view right ) noexcept
{
	return ::CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
		right.data(), static_cast<int>(right.size()), TRUE);
}

bool EqualName( std::wstring_view left, std::wstring_view right ) noexcept
{
	return left.size() == right.size() && CompareNames(left, right) == CSTR_EQUAL;
}

std::vector<std::wstring>::iterator FindEntry(
	std::vector<std::wstring>& entries,
	std::wstring_view name ) noexcept
{
	return std::find_if(entries.begin(), entries.end(), [name](const std::wstring& entry) {
		return EqualName(EntryName(entry), name);
	});
}

std::vector<std::wstring>::const_iterator FindEntry(
	const std::vector<std::wstring>& entries,
	std::wstring_view name ) noexcept
{
	return std::find_if(entries.begin(), entries.end(), [name](const std::wstring& entry) {
		return EqualName(EntryName(entry), name);
	});
}

void SetEntry( std::vector<std::wstring>& entries, std::wstring_view name, std::wstring_view value )
{
	std::wstring entry;
	entry.reserve(name.size() + value.size() + 1);
	entry.append(name);
	entry.push_back(L'=');
	entry.append(value);
	const auto found = FindEntry(entries, name);
	if( found == entries.end() ) entries.emplace_back(std::move(entry));
	else *found = std::move(entry);
}

void RemoveEntry( std::vector<std::wstring>& entries, std::wstring_view name )
{
	entries.erase(std::remove_if(entries.begin(), entries.end(), [name](const std::wstring& entry) {
		return EqualName(EntryName(entry), name);
	}), entries.end());
}

bool ContainsOverrideName(
	std::span<const TerminalEnvironmentOverride> overrides,
	std::size_t before,
	std::wstring_view name ) noexcept
{
	return std::ranges::any_of(overrides.first(before), [name](const auto& mutation) {
		return EqualName(mutation.Name(), name);
	});
}

bool IsValidPathDirectory( std::wstring_view value )
{
	if( value.empty() || value.size() > kMaximumVariableValueCharacters || ContainsNul(value)
		|| value.find(L';') != std::wstring_view::npos ) return false;
	return std::filesystem::path(value).is_absolute();
}

std::wstring NormalizePathDirectory( std::wstring_view value )
{
	auto normalized = std::filesystem::path(value).lexically_normal().native();
	while( normalized.size() > 3 && (normalized.back() == L'\\' || normalized.back() == L'/') ) {
		normalized.pop_back();
	}
	return normalized;
}

bool PathContainsDirectory( std::wstring_view path, std::wstring_view directory )
{
	const auto wanted = NormalizePathDirectory(directory);
	for( std::size_t offset = 0; offset <= path.size(); ) {
		const auto separator = path.find(L';', offset);
		const auto length = separator == std::wstring_view::npos ? path.size() - offset : separator - offset;
		const auto segment = path.substr(offset, length);
		if( IsValidPathDirectory(segment) && EqualName(NormalizePathDirectory(segment), wanted) ) return true;
		if( separator == std::wstring_view::npos ) break;
		offset = separator + 1;
	}
	return false;
}

TerminalEnvironmentBuildResult Failure( TerminalEnvironmentBuildStatus status )
{
	return { status, {} };
}

} // namespace

TerminalEnvironmentBuildResult BuildTerminalEnvironmentBlock(
	const TerminalLaunchOptions& options,
	std::span<const std::wstring> inheritedEntries )
{
	if( options.EnvironmentOverrides().size() > kMaximumOverrides ) {
		return Failure(TerminalEnvironmentBuildStatus::InvalidOverride);
	}
	if( options.PrependPathDirectories().size() > kMaximumPathDirectories ) {
		return Failure(TerminalEnvironmentBuildStatus::InvalidPathDirectory);
	}

	std::vector<std::wstring> entries;
	entries.reserve(inheritedEntries.size() + options.EnvironmentOverrides().size() + 3);
	for( const auto& entry : inheritedEntries ) {
		if( entry.empty() || ContainsNul(entry) || entry.find(L'=') == std::wstring::npos ) continue;
		const auto name = EntryName(entry);
		if( name.empty() || FindEntry(entries, name) != entries.end() ) continue;
		entries.push_back(entry);
	}

	// An embedded terminal has real ConPTY capabilities even when Sakura itself
	// was launched by a color-disabled automation host.
	RemoveEntry(entries, L"NO_COLOR");
	const auto term = FindEntry(entries, L"TERM");
	if( term == entries.end() || term->size() <= 5 || _wcsicmp(term->c_str() + 5, L"dumb") == 0 ) {
		SetEntry(entries, L"TERM", L"xterm-256color");
	}
	const auto colorTerm = FindEntry(entries, L"COLORTERM");
	if( colorTerm == entries.end() || colorTerm->size() <= 10 ) SetEntry(entries, L"COLORTERM", L"truecolor");
	if( FindEntry(entries, L"TERM_PROGRAM") == entries.end() ) SetEntry(entries, L"TERM_PROGRAM", L"sakura-editor");

	for( std::size_t index = 0; index < options.EnvironmentOverrides().size(); ++index ) {
		const auto& mutation = options.EnvironmentOverrides()[index];
		if( !IsValidVariableName(mutation.Name())
			|| (mutation.Value() && !IsValidVariableValue(*mutation.Value()))
			|| ContainsOverrideName(options.EnvironmentOverrides(), index, mutation.Name()) ) {
			return Failure(TerminalEnvironmentBuildStatus::InvalidOverride);
		}
		if( mutation.Value() ) SetEntry(entries, mutation.Name(), *mutation.Value());
		else RemoveEntry(entries, mutation.Name());
	}

	if( !options.PrependPathDirectories().empty() ) {
		std::wstring prefix;
		const auto path = FindEntry(entries, L"PATH");
		const auto inheritedPath = path != entries.end() && path->size() > 5
			? std::wstring_view(*path).substr(5) : std::wstring_view{};
		for( const auto& directory : options.PrependPathDirectories() ) {
			if( !IsValidPathDirectory(directory) ) {
				return Failure(TerminalEnvironmentBuildStatus::InvalidPathDirectory);
			}
			if( PathContainsDirectory(inheritedPath, directory)
				|| (!prefix.empty() && PathContainsDirectory(prefix, directory)) ) continue;
			if( !prefix.empty() ) prefix.push_back(L';');
			prefix.append(NormalizePathDirectory(directory));
		}
		if( !prefix.empty() && !inheritedPath.empty() ) {
			prefix.push_back(L';');
			prefix.append(inheritedPath);
		}
		if( !prefix.empty() ) SetEntry(entries, L"PATH", prefix);
	}

	std::sort(entries.begin(), entries.end(), [](const std::wstring& left, const std::wstring& right) {
		return CompareNames(EntryName(left), EntryName(right)) == CSTR_LESS_THAN;
	});
	std::size_t characterCount = 1;
	for( const auto& entry : entries ) {
		if( entry.size() + 1 > kMaximumEnvironmentCharacters - characterCount ) {
			return Failure(TerminalEnvironmentBuildStatus::TooLarge);
		}
		characterCount += entry.size() + 1;
	}

	std::vector<wchar_t> block;
	block.reserve(characterCount);
	for( const auto& entry : entries ) {
		block.insert(block.end(), entry.begin(), entry.end());
		block.push_back(L'\0');
	}
	block.push_back(L'\0');
	return { TerminalEnvironmentBuildStatus::Succeeded, std::move(block) };
}

TerminalEnvironmentBuildResult BuildTerminalEnvironmentBlock(
	const TerminalLaunchOptions& options ) noexcept
{
	const std::unique_ptr<wchar_t, decltype(&::FreeEnvironmentStringsW)> raw(
		::GetEnvironmentStringsW(), &::FreeEnvironmentStringsW);
	if( raw == nullptr ) return Failure(TerminalEnvironmentBuildStatus::ReadFailed);
	return platform::foundation::CallbackBoundary::Invoke([&]() -> TerminalEnvironmentBuildResult {
		std::vector<std::wstring> entries;
		for( const wchar_t* entry = raw.get(); *entry != L'\0'; entry += std::wcslen(entry) + 1 ) {
			entries.emplace_back(entry);
		}
		return BuildTerminalEnvironmentBlock(options, entries);
	}, [&]() -> TerminalEnvironmentBuildResult {
		return Failure(TerminalEnvironmentBuildStatus::TooLarge);
	});
}

} // namespace terminal
