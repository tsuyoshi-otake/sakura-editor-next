/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <sakura/foundation/CallbackBoundary.h>
#include "terminal/cli/SakuraCliTypes.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

namespace terminal::cli::detail {

// Opaque endpoint, target and capability values share the same wire alphabet.
[[nodiscard]] constexpr bool IsSafeEnvironmentValue(std::wstring_view value, std::size_t limit) noexcept
{
	return !value.empty() && value.size() <= limit && std::ranges::all_of(value, [](wchar_t character) {
		return character >= 0x21 && character <= 0x7e;
	});
}

//! Both tools consume native arguments synchronously. Each keeps its own exit
//! codes and only reports fixed diagnostic names, even if the bridge throws.
class SakuraCliInvocation final {
public:
	constexpr SakuraCliInvocation(std::string_view product, int invalid, int exhausted, int internal) noexcept
		: m_product(product), m_invalid(invalid), m_exhausted(exhausted), m_internal(internal) {}

	[[nodiscard]] std::string Diagnostic(const std::string_view code) const
	{
		std::string result(m_product);
		result.append(": ");
		result.append(code);
		result.push_back('\n');
		return result;
	}

	template<class Command>
	[[nodiscard]] SakuraCliProcessResult Invoke(Command&& command) const noexcept
	{
		return platform::foundation::CallbackBoundary::Invoke(command, [this]() noexcept {
			return Failure(m_internal, "internal-error");
		});
	}

	template<std::size_t MaximumArgc, std::size_t MaximumChars, class Command>
	[[nodiscard]] SakuraCliProcessResult WithNativeArguments(
		int argc, wchar_t* const* argv, Command&& command) const noexcept
	{
		if (argc < 1 || argv == nullptr) return Failure(m_invalid, "invalid-usage");
		const auto count = static_cast<std::size_t>(argc - 1);
		if (count > MaximumArgc) return Failure(m_exhausted, "resource-exhausted");
		std::array<std::wstring_view, MaximumArgc> arguments{};
		for (std::size_t index = 0; index < count; ++index) {
			const auto* argument = argv[index + 1];
			if (argument == nullptr) return Failure(m_invalid, "invalid-argument");
			std::size_t length = 0;
			while (length <= MaximumChars && argument[length] != L'\0') ++length;
			if (length > MaximumChars) return Failure(m_exhausted, "resource-exhausted");
			arguments[index] = std::wstring_view(argument, length);
		}
		const std::span<const std::wstring_view> values(arguments.data(), count);
		static_assert(noexcept(command(values)));
		return command(values);
	}

private:
	[[nodiscard]] SakuraCliProcessResult Failure(int exitCode, std::string_view code) const noexcept
	{
		// Formatting can itself exhaust memory. The exit code remains available
		// even when no complete, content-free diagnostic can be produced.
		return platform::foundation::CallbackBoundary::Invoke([&] {
			return SakuraCliProcessResult{ exitCode, {}, Diagnostic(code) };
		}, [exitCode]() noexcept { return SakuraCliProcessResult{ exitCode, {}, {} }; });
	}

	const std::string_view m_product;
	const int m_invalid;
	const int m_exhausted;
	const int m_internal;
};

//! Start ownership before Connect, which may leave partially initialized state.
template<class Bridge>
class CliConnectionScope final {
public:
	explicit CliConnectionScope(Bridge& client) noexcept : m_client(client) {}
	CliConnectionScope(const CliConnectionScope&) = delete;
	CliConnectionScope& operator=(const CliConnectionScope&) = delete;
	~CliConnectionScope() { m_client.Close(); }

private:
	Bridge& m_client;
};

} // namespace terminal::cli::detail
