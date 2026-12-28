/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace platform::serialization {

//! A bounded, UI-independent JSONC value. Object member order is deterministic.
class JsoncValue final {
public:
	using Array = std::vector<JsoncValue>;
	using Object = std::map<std::wstring, JsoncValue, std::less<>>;
	using Storage = std::variant<std::monostate, bool, std::int64_t, double, std::wstring, Array, Object>;

	JsoncValue() = default;
	JsoncValue(std::nullptr_t) noexcept : m_value(std::monostate{}) {}
	explicit JsoncValue(bool value) : m_value(value) {}
	explicit JsoncValue(std::int64_t value) : m_value(value) {}
	explicit JsoncValue(double value) : m_value(value) {}
	explicit JsoncValue(std::wstring value) : m_value(std::move(value)) {}
	explicit JsoncValue(Array value) : m_value(std::move(value)) {}
	explicit JsoncValue(Object value) : m_value(std::move(value)) {}

	[[nodiscard]] const Storage& Value() const noexcept { return m_value; }

private:
	Storage m_value;
};

//! A parse failure never returns a document value. Byte offsets always reference
//! the original caller-provided input, including an optional UTF-8 BOM.
enum class EJsoncDiagnosticCode : std::uint8_t {
	None,
	InputTooLarge,
	InvalidUtf8,
	UnexpectedToken,
	UnexpectedEndOfInput,
	InvalidEscape,
	InvalidNumber,
	DuplicateKey,
	MaximumDepthExceeded,
	MaximumNodesExceeded,
	MaximumStringLengthExceeded,
	MaximumKeyLengthExceeded,
};

class JsoncDiagnostic final {
public:
	JsoncDiagnostic(EJsoncDiagnosticCode error, std::size_t offset, std::string message)
		: code(error), byteOffset(offset), m_message(std::move(message)) {}

	const EJsoncDiagnosticCode code;
	const std::size_t byteOffset;
	[[nodiscard]] const std::string& Message() const noexcept { return m_message; }

private:
	std::string m_message;
};

//! A document and its rejection diagnostic are mutually exclusive. Readers
//! borrow the selected alternative. A consuming projection can move the DOM
//! directly without copying large arrays and strings.
class JsoncDocumentParseResult final {
public:
	explicit JsoncDocumentParseResult(JsoncValue value) : m_result(std::move(value)) {}
	explicit JsoncDocumentParseResult(JsoncDiagnostic error) : m_result(std::move(error)) {}

	[[nodiscard]] bool Succeeded() const noexcept { return Document() != nullptr; }
	[[nodiscard]] const JsoncValue* Document() const noexcept { return std::get_if<JsoncValue>(&m_result); }
	[[nodiscard]] const JsoncDiagnostic* Diagnostic() const noexcept { return std::get_if<JsoncDiagnostic>(&m_result); }
	[[nodiscard]] JsoncValue TakeDocument() && { return std::get<JsoncValue>(std::move(m_result)); }

private:
	std::variant<JsoncValue, JsoncDiagnostic> m_result;
};

//! Side-effect-free JSONC reader. It accepts line/block comments and trailing
//! commas, rejects duplicate object keys, and validates UTF-8 before parsing.
class CJsoncDocument final {
public:
	static constexpr std::size_t kMaximumInputBytes = 1024U * 1024U;
	static constexpr std::size_t kMaximumDepth = 64U;
	static constexpr std::size_t kMaximumNodes = 65536U;
	static constexpr std::size_t kMaximumStringLength = 1024U * 1024U;
	static constexpr std::size_t kMaximumObjectKeyLength = 64U * 1024U;

	[[nodiscard]] static JsoncDocumentParseResult Parse(std::string_view utf8);
	//! Strict IPC JSON: same limits and duplicate/Unicode checks, without BOM,
	//! comments or trailing commas. Configuration parsing retains JSONC behavior.
	[[nodiscard]] static JsoncDocumentParseResult ParseStrict(std::string_view utf8);
};

} // namespace platform::serialization
