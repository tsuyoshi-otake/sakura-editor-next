/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/commands/WorkbenchContextKeyService.h"

#include "workbench/layout/WorkbenchIds.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <limits>
#include <utility>
#include <vector>

namespace workbench::commands {
namespace {

bool IsBoundedValue(const WorkbenchContextValue& value) noexcept
{
	if (const auto* stringValue = std::get_if<std::string>(&value)) {
		return stringValue->size() <= kMaxWorkbenchContextValueLength;
	}
	return true;
}

bool IsTruthy(const std::optional<WorkbenchContextValue>& value) noexcept
{
	if (!value) {
		return false;
	}
	if (const auto* boolValue = std::get_if<bool>(&*value)) {
		return *boolValue;
	}
	if (const auto* integerValue = std::get_if<std::int64_t>(&*value)) {
		return *integerValue != 0;
	}
	return !std::get<std::string>(*value).empty();
}

struct RegexAtom {
	const char literal{};
	const bool any{};
	const bool zeroOrMore{};
};

//! A deliberately bounded regex subset avoids std::regex backtracking on a command hot path.
std::optional<bool> SafeRegexSearch(std::string_view subject, std::string_view expression)
{
	if (subject.size() > kMaxWorkbenchContextValueLength || expression.empty()
		|| expression.size() > 256) {
		return std::nullopt;
	}
	bool anchoredStart = expression.front() == '^';
	if (anchoredStart) expression.remove_prefix(1);
	bool anchoredEnd = !expression.empty() && expression.back() == '$'
		&& (expression.size() < 2 || expression[expression.size() - 2] != '\\');
	if (anchoredEnd) expression.remove_suffix(1);
	std::vector<RegexAtom> atoms;
	if (!anchoredStart) atoms.push_back({ {}, true, true });
	for (std::size_t index = 0; index < expression.size();) {
		char character = expression[index++];
		bool any = character == '.';
		if (character == '\\') {
			if (index >= expression.size()) return std::nullopt;
			character = expression[index++];
			any = false;
		} else if (character == '*' || character == '+' || character == '?' || character == '[' || character == ']'
			|| character == '(' || character == ')' || character == '|' || character == '{' || character == '}') {
			return std::nullopt;
		}
		bool zeroOrMore = index < expression.size() && expression[index] == '*';
		if (zeroOrMore) ++index;
		atoms.push_back({ character, any, zeroOrMore });
	}
	std::vector<bool> previous(atoms.size() + 1);
	std::vector<bool> current(atoms.size() + 1);
	previous[0] = true;
	for (std::size_t atom = 0; atom < atoms.size(); ++atom) {
		previous[atom + 1] = atoms[atom].zeroOrMore && previous[atom];
	}
	bool matched = previous.back();
	for (char character : subject) {
		current.assign(atoms.size() + 1, false);
		for (std::size_t atom = 0; atom < atoms.size(); ++atom) {
			const bool matches = atoms[atom].any || atoms[atom].literal == character;
			current[atom + 1] = atoms[atom].zeroOrMore
				? current[atom] || (matches && previous[atom + 1])
				: matches && previous[atom];
		}
		previous.swap(current);
		matched = matched || previous.back();
	}
	if (anchoredEnd) return static_cast<bool>(previous.back());
	return matched;
}

enum class EToken : std::uint8_t {
	End,
	Identifier,
	Boolean,
	Integer,
	String,
	Not,
	And,
	Or,
	Equal,
	NotEqual,
	Matches,
	Less,
	LessEqual,
	Greater,
	GreaterEqual,
	LeftParenthesis,
	RightParenthesis,
	Invalid,
};

class Token final {
public:
	Token() noexcept : m_kind(EToken::Invalid) {}
	Token(EToken kind, std::string value) noexcept
		: m_kind(kind), m_value(std::move(value)) {}
	[[nodiscard]] EToken Kind() const noexcept { return m_kind; }
	[[nodiscard]] std::string_view Text() const noexcept { return m_value; }
	[[nodiscard]] std::string TakeText() && noexcept { return std::move(m_value); }

private:
	EToken m_kind;
	std::string m_value;
};

class Lexer final {
public:
	explicit Lexer(std::string_view input)
		: m_input(input)
	{
	}

	[[nodiscard]] Token Next()
	{
		SkipWhitespace();
		if (++m_tokenCount > 256 || m_position >= m_input.size()) {
			return m_position >= m_input.size() && m_tokenCount <= 256 ? Token{ EToken::End, {} } : Token{};
		}

		const char current = m_input[m_position];
		if (std::isalpha(static_cast<unsigned char>(current)) || current == '_' || current == '$') {
			const std::size_t start = m_position++;
			while (m_position < m_input.size()) {
				const char character = m_input[m_position];
				if (!(std::isalnum(static_cast<unsigned char>(character)) || character == '_' || character == '.' || character == '-')) {
					break;
				}
				++m_position;
			}
			std::string value(m_input.substr(start, m_position - start));
			if (value == "true" || value == "false") {
				return { EToken::Boolean, std::move(value) };
			}
			return { EToken::Identifier, std::move(value) };
		}
		if (std::isdigit(static_cast<unsigned char>(current)) || (current == '-' && m_position + 1 < m_input.size()
			&& std::isdigit(static_cast<unsigned char>(m_input[m_position + 1])))) {
			const std::size_t start = m_position;
			if (current == '-') ++m_position;
			while (m_position < m_input.size()
				&& std::isdigit(static_cast<unsigned char>(m_input[m_position]))) {
				++m_position;
			}
			return { EToken::Integer, std::string(m_input.substr(start, m_position - start)) };
		}
		if (current == '\'' || current == '"') {
			const char quote = current;
			++m_position;
			std::string value;
			while (m_position < m_input.size() && value.size() <= kMaxWorkbenchContextValueLength) {
				const char character = m_input[m_position++];
				if (character == quote) {
					return { EToken::String, std::move(value) };
				}
				if (character == '\\') {
					if (m_position >= m_input.size()) {
						return {};
					}
					value.push_back(m_input[m_position++]);
				} else {
					value.push_back(character);
				}
			}
			return {};
		}
		++m_position;
		switch (current) {
		case '!':
			if (Take('=')) return { EToken::NotEqual, {} };
			return { EToken::Not, {} };
		case '&': return Take('&') ? Token{ EToken::And, {} } : Token{};
		case '|': return Take('|') ? Token{ EToken::Or, {} } : Token{};
		case '=':
			if (Take('=')) return { EToken::Equal, {} };
			if (Take('~')) return { EToken::Matches, {} };
			return {};
		case '<': return Take('=') ? Token{ EToken::LessEqual, {} } : Token{ EToken::Less, {} };
		case '>': return Take('=') ? Token{ EToken::GreaterEqual, {} } : Token{ EToken::Greater, {} };
		case '(': return { EToken::LeftParenthesis, {} };
		case ')': return { EToken::RightParenthesis, {} };
		default: return {};
		}
	}

private:
	void SkipWhitespace() noexcept
	{
		while (m_position < m_input.size() && std::isspace(static_cast<unsigned char>(m_input[m_position]))) {
			++m_position;
		}
	}
	[[nodiscard]] bool Take(char expected) noexcept
	{
		if (m_position < m_input.size() && m_input[m_position] == expected) {
			++m_position;
			return true;
		}
		return false;
	}

	std::string_view m_input;
	std::size_t m_position{};
	std::size_t m_tokenCount{};
};

class Parser final {
public:
	Parser(std::string_view input, const WorkbenchContextKeySnapshot& context)
		: m_lexer(input)
		, m_context(context)
	{
		Advance();
	}

	[[nodiscard]] bool Parse()
	{
		const auto result = ParseOr(0);
		return m_valid && result && m_current.Kind() == EToken::End;
	}

private:
	using Value = std::optional<WorkbenchContextValue>;

	void Advance() { m_current = m_lexer.Next(); }

	[[nodiscard]] bool ParseOr(std::size_t depth)
	{
		bool value = ParseAnd(depth + 1);
		while (m_current.Kind() == EToken::Or) {
			Advance();
			const bool right = ParseAnd(depth + 1);
			value = value || right;
		}
		return value;
	}

	[[nodiscard]] bool ParseAnd(std::size_t depth)
	{
		bool value = ParseNot(depth + 1);
		while (m_current.Kind() == EToken::And) {
			Advance();
			const bool right = ParseNot(depth + 1);
			value = value && right;
		}
		return value;
	}

	[[nodiscard]] bool ParseNot(std::size_t depth)
	{
		if (depth > 32) {
			m_valid = false;
			return false;
		}
		if (m_current.Kind() == EToken::Not) {
			Advance();
			return !ParseNot(depth + 1);
		}
		return ParseComparison(depth + 1);
	}

	[[nodiscard]] bool ParseComparison(std::size_t depth)
	{
		Value left = ParsePrimary(depth + 1);
		if (!m_valid) {
			return false;
		}
		const EToken operation = m_current.Kind();
		if (operation != EToken::Equal && operation != EToken::NotEqual && operation != EToken::Matches
			&& operation != EToken::Less && operation != EToken::LessEqual
			&& operation != EToken::Greater && operation != EToken::GreaterEqual) {
			return IsTruthy(left);
		}
		Advance();
		Value right = ParsePrimary(depth + 1);
		if (!m_valid || !right) {
			m_valid = false;
			return false;
		}
		if (operation == EToken::Matches) {
			const auto* subject = left ? std::get_if<std::string>(&*left) : nullptr;
			const auto* pattern = std::get_if<std::string>(&*right);
			// A malformed pattern invalidates the entire clause, even under ! or ||.
			const auto match = pattern ? SafeRegexSearch(subject ? *subject : std::string_view{}, *pattern)
				: std::nullopt;
			if (!match) m_valid = false;
			return subject && match.value_or(false);
		}
		if (operation == EToken::Less || operation == EToken::LessEqual
			|| operation == EToken::Greater || operation == EToken::GreaterEqual) {
			const auto* leftInteger = left ? std::get_if<std::int64_t>(&*left) : nullptr;
			const auto* rightInteger = std::get_if<std::int64_t>(&*right);
			if (leftInteger == nullptr || rightInteger == nullptr) return false;
			switch (operation) {
			case EToken::Less: return *leftInteger < *rightInteger;
			case EToken::LessEqual: return *leftInteger <= *rightInteger;
			case EToken::Greater: return *leftInteger > *rightInteger;
			case EToken::GreaterEqual: return *leftInteger >= *rightInteger;
			default: break;
			}
		}
		const bool equal = left && *left == *right;
		return operation == EToken::Equal ? equal : !equal;
	}

	[[nodiscard]] Value ParsePrimary(std::size_t depth)
	{
		if (depth > 32) {
			m_valid = false;
			return std::nullopt;
		}
		switch (m_current.Kind()) {
		case EToken::Identifier: {
			const auto found = m_context.values.find(m_current.Text());
			Advance();
			if (found != m_context.values.end() && !IsBoundedValue(found->second)) {
				m_valid = false;
				return std::nullopt;
			}
			return found == m_context.values.end() ? std::nullopt : Value(found->second);
		}
		case EToken::Boolean: {
			const bool value = m_current.Text() == "true";
			Advance();
			return WorkbenchContextValue(value);
		}
		case EToken::Integer: {
			std::int64_t value{};
			const auto text = m_current.Text();
			const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
			if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
				m_valid = false;
				return std::nullopt;
			}
			Advance();
			return WorkbenchContextValue(value);
		}
		case EToken::String: {
			std::string value = std::move(m_current).TakeText();
			Advance();
			return WorkbenchContextValue(std::move(value));
		}
		case EToken::LeftParenthesis: {
			Advance();
			const bool value = ParseOr(depth + 1);
			if (m_current.Kind() != EToken::RightParenthesis) {
				m_valid = false;
				return std::nullopt;
			}
			Advance();
			return WorkbenchContextValue(value);
		}
		default:
			m_valid = false;
			return std::nullopt;
		}
	}

	Lexer m_lexer;
	const WorkbenchContextKeySnapshot& m_context;
	Token m_current;
	bool m_valid = true;
};

} // namespace

bool WorkbenchCommandOwner::IsValid() const noexcept
{
	return !ownerId.empty() && ownerId.size() <= kMaxWorkbenchContextKeyLength && ownerId.find('\0') == std::string::npos
		&& generation != 0;
}

bool WorkbenchContextKeyService::IsValidKey(std::string_view key) noexcept
{
	return !key.empty() && key.size() <= kMaxWorkbenchContextKeyLength && key.find('\0') == std::string_view::npos;
}

bool WorkbenchContextKeyService::IsReservedCoreKey(std::string_view key) noexcept
{
	return key == "workbenchReady" || key.starts_with("workbench.")
		|| key == "workbenchState" || key == "workspaceFolderCount"
		|| key == "editorHasActiveEditor" || key == "editorIsDirty"
		|| key == "isInDiffEditor" || key == "activeEditorCanRevert"
		|| key == "debugState" || key == "inDebugMode" || key == "remoteName"
		|| key == "gitOpenRepositoryCount"
		|| key == "updateState";
}

WorkbenchContextMutationResult WorkbenchContextKeyService::SetCoreProjection(
	const layout::WorkbenchLayoutStateSnapshot& snapshot)
{
	return SetCoreProjection(snapshot, {});
}

WorkbenchContextMutationResult WorkbenchContextKeyService::SetCoreProjection(
	const layout::WorkbenchLayoutStateSnapshot& snapshot,
	const config::WorkspaceContextSnapshot& workspace)
{
	return SetCoreProjection(snapshot, workspace, {});
}

WorkbenchContextMutationResult WorkbenchContextKeyService::SetCoreProjection(
	const layout::WorkbenchLayoutStateSnapshot& snapshot,
	const config::WorkspaceContextSnapshot& workspace,
	const WorkbenchCommandProjection& context)
{
	const auto& editor = context.editor;
	WorkbenchContextKeyMap values;
	const auto sidebar = std::find_if(snapshot.Parts().begin(), snapshot.Parts().end(), [](const auto& part) {
		return part.PartId() == layout::ids::part::Sidebar;
	});
	values.emplace("workbenchReady", true);
	values.emplace("workbench.sidebarVisible", sidebar != snapshot.Parts().end() && sidebar->Visible());

	std::optional<std::string> activeView;
	const auto& activeSidebarId = snapshot.ActiveContainers().At(layout::EWorkbenchViewContainerLocation::SideBar);
	if (activeSidebarId) {
		const auto container = std::find_if(snapshot.Containers().begin(), snapshot.Containers().end(), [&](const auto& candidate) {
			return candidate.ContainerId() == *activeSidebarId;
		});
		if (container != snapshot.Containers().end() && container->ActiveViewId()) {
			activeView = *container->ActiveViewId();
		}
	}
	values.emplace("workbench.activeView", activeView.value_or(std::string()));
	values.emplace("workbench.explorerActive", activeSidebarId
		&& *activeSidebarId == layout::ids::viewContainer::Explorer);
	const char* workbenchState = "empty";
	switch (workspace.Kind()) {
	case config::EWorkspaceKind::Empty: break;
	case config::EWorkspaceKind::Folder: workbenchState = "folder"; break;
	case config::EWorkspaceKind::Workspace: workbenchState = "workspace"; break;
	}
	values.emplace("workbenchState", std::string(workbenchState));
	values.emplace("workspaceFolderCount", static_cast<std::int64_t>(workspace.Folders().size()));
	values.emplace("editorHasActiveEditor", editor.hasActiveEditor);
	values.emplace("editorIsDirty", editor.activeEditorDirty);
	values.emplace("isInDiffEditor", editor.inDiffEditor);
	values.emplace("activeEditorCanRevert", editor.hasActiveEditor && !editor.inDiffEditor && editor.activeEditorCanRevert);
	values.emplace("debugState", std::string(editor.debugState));
	values.emplace("remoteName", std::string(editor.remoteName));
	values.emplace("inDebugMode", editor.debugState == "initializing" || editor.debugState == "running"
		|| editor.debugState == "stopped");
	values.emplace("workbench.recentlyOpenedAvailable", context.recentlyOpenedAvailable);
	values.emplace("gitOpenRepositoryCount", context.scm.gitOpenRepositoryCount);
	// An absent value becomes upstream's `RawContextKey` default rather than an
	// empty string: every `update.*` surface is gated on an exact state match,
	// so publishing `""` would silently hide all of them instead of showing the
	// uninitialized surface, and the two are different facts.
	values.emplace("updateState", context.update.updateState.empty()
		? std::string("uninitialized") : context.update.updateState);

	std::lock_guard lock(m_writeMutex);
	const auto current = m_published.load();
	const auto revision = current ? current->revision : 0;
	if (current && current->values == values) {
		return { EWorkbenchContextMutationStatus::NotApplicable, revision };
	}
	if (revision == (std::numeric_limits<std::uint64_t>::max)()) {
		return { EWorkbenchContextMutationStatus::Conflict, revision };
	}
	m_published.store(std::make_shared<const WorkbenchContextKeySnapshot>(revision + 1, std::move(values)));
	return { EWorkbenchContextMutationStatus::Succeeded, revision + 1 };
}

WorkbenchContextKeySnapshot WorkbenchContextKeyService::Snapshot() const
{
	const auto snapshot = m_published.load();
	return snapshot ? *snapshot : WorkbenchContextKeySnapshot{};
}

bool WorkbenchWhenClauseEvaluator::Evaluate(std::string_view expression,
	const WorkbenchContextKeySnapshot& context) noexcept
{
	if (expression.empty()) {
		return true;
	}
	if (expression.size() > kMaxWorkbenchContextValueLength) {
		return false;
	}
	return platform::foundation::CallbackBoundary::Invoke([&]() -> bool {
		return Parser(expression, context).Parse();
	}, [&]() -> bool {
		return false;
	});
}

} // namespace workbench::commands
