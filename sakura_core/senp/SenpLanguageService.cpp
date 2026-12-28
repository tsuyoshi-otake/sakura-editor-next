/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "senp/SenpLanguageService.h"

#include "senp/SenpManagementService.h"
#include "textmate/OnigmoRegexEngine.h"
#include "textmate/TextMateJsonGrammarLoader.h"
#include "textmate/TextMatePlistGrammarLoader.h"
#include "textmate/TextMateUtf8.h"

#include <sakura/foundation/CallbackBoundary.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace senp {
namespace {

constexpr std::uintmax_t kMaximumGrammarBytes = 32U * 1024U * 1024U;

std::wstring Fold(std::wstring_view value)
{
	std::wstring folded(value);
	std::ranges::transform(folded, folded.begin(), [](wchar_t ch) {
		return static_cast<wchar_t>(::towlower(ch));
	});
	return folded;
}

// VS Code glob tokens: '*' stays inside one path segment, '?' matches one
// non-'/' character, and '**' is special only as a whole segment. A '**'
// segment not at the end absorbs its trailing '/' and matches zero or more
// complete segments; a trailing '**' absorbs its leading '/' and also matches
// the bare prefix. A '**' run that is not a whole segment degrades to '*'.
// Every other character is a literal: '{' and '[' carry no syntax here.
enum class GlobTokenKind { Literal, Single, Star, GlobStar, GlobStarSlash, SlashGlobStar };

struct GlobToken final {
	const GlobTokenKind kind;
	const wchar_t literal;
};

std::vector<GlobToken> TokenizeGlob(std::wstring_view pattern)
{
	std::vector<GlobToken> tokens;
	for (std::size_t index = 0; index < pattern.size();) {
		const wchar_t ch = pattern[index];
		if (ch == L'*' && index + 1 < pattern.size() && pattern[index + 1] == L'*'
			&& (index == 0 || pattern[index - 1] == L'/')
			&& (index + 2 == pattern.size() || pattern[index + 2] == L'/')) {
			if (index + 2 < pattern.size()) {
				tokens.push_back({ GlobTokenKind::GlobStarSlash, 0 });
				index += 3;
			} else if (tokens.empty() || tokens.back().kind == GlobTokenKind::GlobStarSlash) {
				tokens.push_back({ GlobTokenKind::GlobStar, 0 });
				index += 2;
			} else {
				tokens.pop_back(); // the preceding '/' literal belongs to '**'
				tokens.push_back({ GlobTokenKind::SlashGlobStar, 0 });
				index += 2;
			}
		} else if (ch == L'*') {
			tokens.push_back({ GlobTokenKind::Star, 0 });
			++index;
		} else if (ch == L'?') {
			tokens.push_back({ GlobTokenKind::Single, 0 });
			++index;
		} else {
			tokens.push_back({ GlobTokenKind::Literal,
				static_cast<wchar_t>(::towlower(ch)) });
			++index;
		}
	}
	return tokens;
}

bool GlobMatches(std::wstring_view pattern, std::wstring_view value)
{
	if (pattern.size() > 1024 || value.size() > 32768) return false;
	const auto tokens = TokenizeGlob(pattern);
	const std::size_t count = value.size();
	std::vector<bool> previous(count + 1, false);
	std::vector<bool> current(count + 1, false);
	std::vector<bool> open(count + 1, false);
	previous[0] = true;
	for (const auto& token : tokens) {
		std::fill(current.begin(), current.end(), false);
		std::fill(open.begin(), open.end(), false);
		current[0] = previous[0] && (token.kind == GlobTokenKind::Star
			|| token.kind == GlobTokenKind::GlobStar
			|| token.kind == GlobTokenKind::GlobStarSlash
			|| token.kind == GlobTokenKind::SlashGlobStar);
		for (std::size_t index = 1; index <= count; ++index) {
			const wchar_t valueChar = static_cast<wchar_t>(::towlower(value[index - 1]));
			switch (token.kind) {
			case GlobTokenKind::Literal:
				current[index] = previous[index - 1] && token.literal == valueChar;
				break;
			case GlobTokenKind::Single:
				current[index] = previous[index - 1] && valueChar != L'/';
				break;
			case GlobTokenKind::Star:
				current[index] = previous[index]
					|| (current[index - 1] && valueChar != L'/');
				break;
			case GlobTokenKind::GlobStar:
				current[index] = previous[index] || current[index - 1];
				break;
			case GlobTokenKind::GlobStarSlash:
				// '**/' consumes zero or more complete segments: an open run may
				// swallow any characters but may only close on a '/'.
				open[index] = previous[index - 1] || open[index - 1];
				current[index] = previous[index] || (open[index - 1] && valueChar == L'/');
				break;
			case GlobTokenKind::SlashGlobStar:
				// '/**' at the end consumes nothing or a '/' followed by anything.
				open[index] = open[index - 1] || (previous[index - 1] && valueChar == L'/');
				current[index] = previous[index] || open[index];
				break;
			}
		}
		previous.swap(current);
	}
	return previous[count];
}

bool HasPathPrefix(const std::filesystem::path& root, const std::filesystem::path& candidate)
{
	auto rootIt = root.begin();
	auto candidateIt = candidate.begin();
	for (; rootIt != root.end(); ++rootIt, ++candidateIt) {
		if (candidateIt == candidate.end() || Fold(rootIt->native()) != Fold(candidateIt->native())) return false;
	}
	return true;
}

std::optional<std::string> ReadGrammar(const ExtensionDescriptor& extension, std::wstring_view relative)
{
	if (extension.ExtensionPath().empty() || relative.empty()) return std::nullopt;
	std::error_code error;
	const auto root = std::filesystem::weakly_canonical(extension.ExtensionPath(), error);
	if (error || root.empty()) return std::nullopt;
	const auto path = std::filesystem::weakly_canonical(root / std::filesystem::path(relative), error);
	if (error || !HasPathPrefix(root, path) || !std::filesystem::is_regular_file(path, error)
		|| error) return std::nullopt;
	std::ifstream input(path, std::ios::binary);
	if (!input) return std::nullopt;
	// Read once in bounded chunks; no file_size call, so a concurrent resize
	// cannot change the limit decision or the buffer size midway.
	std::string source;
	constexpr std::size_t kChunkBytes = 64U * 1024U;
	while (input && source.size() <= kMaximumGrammarBytes) {
		const std::size_t offset = source.size();
		source.resize(offset + kChunkBytes);
		input.read(source.data() + offset, static_cast<std::streamsize>(kChunkBytes));
		source.resize(offset + static_cast<std::size_t>(input.gcount()));
	}
	if (input.bad() || source.size() > kMaximumGrammarBytes) return std::nullopt;
	return source;
}

std::shared_ptr<const textmate::Grammar> LoadGrammar(
	const ExtensionDescriptor& extension, const GrammarContribution& contribution)
{
	const auto source = ReadGrammar(extension, contribution.Path());
	if (!source) return {};
	const auto path = Fold(contribution.Path());
	auto result = path.ends_with(L".json")
		? textmate::TextMateJsonGrammarLoader::Load(*source)
		: textmate::TextMatePlistGrammarLoader::Load(*source);
	if (!result.Succeeded() || result.grammar->ScopeName() != contribution.ScopeName()) return {};
	return result.grammar;
}

class LanguageRegistration final {
public:
	LanguageRegistration(std::wstring extensionId, LanguageContribution language, std::wstring scopeName)
		: m_extensionId(std::move(extensionId)), m_language(std::move(language)), m_scopeName(std::move(scopeName)) {}

	[[nodiscard]] const LanguageContribution& Language() const noexcept { return m_language; }
	[[nodiscard]] const std::wstring& ScopeName() const noexcept { return m_scopeName; }
	[[nodiscard]] bool Precedes(const LanguageRegistration& other) const noexcept
	{
		if (m_language.Id() != other.m_language.Id()) return m_language.Id() < other.m_language.Id();
		return m_extensionId < other.m_extensionId;
	}

private:
	std::wstring m_extensionId;
	LanguageContribution m_language;
	std::wstring m_scopeName;
};

class GrammarSet final {
public:
	using Grammars = std::map<std::wstring, std::shared_ptr<const textmate::Grammar>, std::less<>>;
	GrammarSet(Grammars grammars, std::vector<LanguageRegistration> languages)
		: m_grammars(std::move(grammars)), m_languages(std::move(languages))
	{
		std::ranges::sort(m_languages, [](const auto& left, const auto& right) { return left.Precedes(right); });
	}
	[[nodiscard]] const auto& Languages() const noexcept { return m_languages; }
	[[nodiscard]] const textmate::Grammar& Primary(const LanguageRegistration& registration) const {
		return *m_grammars.at(registration.ScopeName());
	}
	[[nodiscard]] const textmate::Grammar* Resolve(std::wstring_view name) const noexcept {
		const auto found = m_grammars.find(name);
		return found == m_grammars.end() ? nullptr : found->second.get();
	}
private:
	Grammars m_grammars;
	std::vector<LanguageRegistration> m_languages;
};

std::shared_ptr<const GrammarSet> BuildGrammarSet(const ManagementSnapshot& snapshot)
{
	// Each grammar is an independent bounded read and parse. Limit simultaneous
	// reads even when many extensions contribute their maximum count. Join all
	// workers before releasing the borrowed manifest or publishing the set.
	class GrammarLoad final {
	public:
		GrammarLoad(const ExtensionDescriptor& owner, const GrammarContribution& grammar)
			: m_owner(owner), m_grammar(grammar) {}
		void Load() { m_loaded = LoadGrammar(m_owner, m_grammar); }
		void Adopt(GrammarSet::Grammars& target) {
			if (m_loaded) target.try_emplace(m_grammar.ScopeName(), std::move(m_loaded));
		}
	private:
		const ExtensionDescriptor& m_owner;
		const GrammarContribution& m_grammar;
		std::shared_ptr<const textmate::Grammar> m_loaded;
	};
	std::vector<GrammarLoad> loads;
	for (const auto& extension : snapshot.Extensions()) {
		if (!extension.Installed() || !extension.Enabled()) continue;
		std::ranges::transform(extension.Grammars(), std::back_inserter(loads),
			[&extension](const auto& grammar) { return GrammarLoad(extension, grammar); });
	}
	constexpr std::size_t kMaximumReaders = 8;
	const auto count = (std::min)(loads.size(), kMaximumReaders);
	std::vector<std::future<void>> workers;
	workers.reserve(count);
	for (std::size_t start = 0; start < count; ++start) {
		workers.push_back(std::async(std::launch::async, [&, start] {
			for (std::size_t index = start; index < loads.size(); index += count) loads[index].Load();
		}));
	}
	for (auto& worker : workers) worker.get();
	// Adopt in declaration order so the first declaration of a scope wins.
	GrammarSet::Grammars grammars;
	std::vector<LanguageRegistration> languages;
	std::size_t next = 0;
	for (const auto& extension : snapshot.Extensions()) {
		if (!extension.Installed() || !extension.Enabled()) continue;
		for (std::size_t i = 0; i != extension.Grammars().size(); ++i) loads[next++].Adopt(grammars);
		for (const auto& language : extension.Languages()) {
			const auto grammar = std::ranges::find_if(extension.Grammars(), [&](const auto& candidate) {
				return candidate.Language() == language.Id() && candidate.InjectTo().empty()
					&& grammars.contains(candidate.ScopeName());
			});
			if (grammar != extension.Grammars().end())
				languages.emplace_back(extension.Id(), language, grammar->ScopeName());
		}
	}
	return std::make_shared<const GrammarSet>(std::move(grammars), std::move(languages));
}

bool FirstLineMatches(std::wstring_view pattern, std::wstring_view firstLine)
{
	if (pattern.empty() || firstLine.empty()) return false;
	std::wstring diagnostic;
	auto compiled = textmate::OnigmoPattern::Compile(textmate::EncodeUtf8(pattern), &diagnostic);
	if (!compiled) return false;
	return compiled->Search(textmate::EncodeLineForSearch(firstLine), 0).has_value();
}

int MatchScore(const LanguageContribution& language, std::wstring_view resourcePath,
	std::wstring_view firstLine)
{
	const std::filesystem::path path(resourcePath);
	const std::wstring filename = Fold(path.filename().native());
	std::optional<std::wstring> foldedSlashedPath;
	int score = 0;
	for (const auto& candidate : language.Filenames()) {
		if (Fold(candidate) == filename) score = (std::max)(score, 40'000 + static_cast<int>(candidate.size()));
	}
	for (const auto& candidate : language.Extensions()) {
		const auto extension = Fold(candidate);
		if (filename.ends_with(extension)) score = (std::max)(score, 20'000 + static_cast<int>(extension.size()));
	}
	for (const auto& candidate : language.FilenamePatterns()) {
		// VS Code's filepatternOnPath rule: a pattern containing '/' is matched
		// against the '/'-normalised full path, any other pattern only against
		// the basename.
		if (candidate.find(L'/') != std::wstring::npos) {
			if (!foldedSlashedPath) {
				foldedSlashedPath = Fold(resourcePath);
				std::ranges::replace(*foldedSlashedPath, L'\\', L'/');
			}
			if (GlobMatches(candidate, *foldedSlashedPath)) {
				score = (std::max)(score, 30'000 + static_cast<int>(candidate.size()));
			}
		} else if (GlobMatches(candidate, filename)) {
			score = (std::max)(score, 30'000 + static_cast<int>(candidate.size()));
		}
	}
	if (language.FirstLine().size() <= 4096 && FirstLineMatches(language.FirstLine(), firstLine)) {
		score = (std::max)(score, 10'000);
	}
	return score;
}

class CTextMateSession final : public ISenpTextMateSession, private textmate::IExternalGrammarResolver {
public:
	CTextMateSession(std::shared_ptr<const GrammarSet> set, const LanguageRegistration& registration)
		: m_set(std::move(set))
		, m_registration(registration)
		, m_tokenizer(m_set->Primary(m_registration), this)
	{
	}

	std::wstring_view LanguageId() const noexcept override { return m_registration.Language().Id(); }
	std::wstring_view ScopeName() const noexcept override { return m_registration.ScopeName(); }
	textmate::RuleStackHandle InitialState() const override { return m_tokenizer.InitialState(); }
	std::vector<textmate::TextMateToken> TokenizeLine(std::wstring_view line,
		const textmate::RuleStackHandle& previousState,
		textmate::RuleStackHandle& nextState) override
	{
		return m_tokenizer.TokenizeLine(line, previousState, nextState);
	}

private:
	const textmate::Grammar* ResolveGrammar(std::wstring_view scopeName) override
	{
		return m_set->Resolve(scopeName);
	}

	std::shared_ptr<const GrammarSet> m_set;
	// The pinned immutable set owns both the registration and all grammars.
	// The tokenizer and its cache are specific to this document.
	const LanguageRegistration& m_registration;
	textmate::TextMateTokenizer m_tokenizer;
};

class CSenpLanguageService final : public ISenpLanguageService {
public:
	explicit CSenpLanguageService(ISenpManagementService& management) : m_management(management) {}

	bool Start() override
	{
		const auto snapshot = m_management.Snapshot();
		if (snapshot.State() != EManagementState::Ready
			&& snapshot.State() != EManagementState::ReadyWithDiagnostics) return false;
		auto grammars = BuildGrammarSet(snapshot);
		std::lock_guard lock(m_mutex);
		++m_publication;
		m_grammars.swap(grammars);
		AdvanceRevisionLocked();
		m_stopped = false;
		return true;
	}

	void Stop() noexcept override
	{
		std::shared_ptr<const GrammarSet> retired;
		// Keep registration destruction out of the lock. Even if native lock
		// acquisition fails, close admission until the next successful Start.
		if (!platform::foundation::CallbackBoundary::Try([&] {
			std::lock_guard lock(m_mutex);
			m_stopped = true;
			retired.swap(m_grammars);
			AdvanceRevisionLocked();
		})) m_stopped = true;
	}

	void NotifyExtensionsChanged() noexcept override
	{
		// Snapshot and parsing may fail or re-enter the service. Never let a
		// late result replace a newer publication or revive a stopped service.
		const auto request = ++m_publication;
		if (m_stopped) return;
		auto next = platform::foundation::CallbackBoundary::Invoke([&] {
			return BuildGrammarSet(m_management.Snapshot());
		}, []() noexcept { return std::shared_ptr<const GrammarSet>{}; });
		if (!next) return;
		// A failed lock acquisition leaves the previous registration intact.
		platform::foundation::CallbackBoundary::Invoke([&] {
			std::lock_guard lock(m_mutex);
			if (m_stopped || m_publication.load() != request) return;
			m_grammars.swap(next);
			AdvanceRevisionLocked();
		}, [&]() noexcept { next.reset(); });
	}

	std::uint64_t Revision() const noexcept override { return m_revision.load(); }

	std::unique_ptr<ISenpTextMateSession> CreateSession(std::wstring_view resourcePath,
		std::wstring_view firstLine, std::wstring_view preferredLanguageId) override
	{
		std::shared_ptr<const GrammarSet> grammars;
		{
			std::lock_guard lock(m_mutex);
			if (m_stopped || !m_grammars) return {};
			grammars = m_grammars;
		}
		const auto& languages = grammars->Languages();
		if (!preferredLanguageId.empty()) {
			// Registration order is language id then extension id.
			const auto found = std::lower_bound(languages.begin(), languages.end(), preferredLanguageId,
				[](const auto& item, std::wstring_view id) { return item.Language().Id() < id; });
			if (found == languages.end() || found->Language().Id() != preferredLanguageId) return {};
			return std::make_unique<CTextMateSession>(std::move(grammars), *found);
		}
		const LanguageRegistration* best = nullptr;
		int bestScore = 0;
		for (const auto& registration : languages) {
			const int score = MatchScore(registration.Language(), resourcePath, firstLine);
			if (score > bestScore) {
				best = &registration;
				bestScore = score;
			}
		}
		return best == nullptr ? nullptr
			: std::make_unique<CTextMateSession>(std::move(grammars), *best);
	}

private:
	ISenpManagementService& m_management;
	void AdvanceRevisionLocked() noexcept {
		const auto revision = m_revision.load();
		if (revision < std::numeric_limits<std::uint64_t>::max()) m_revision = revision + 1;
	}
	std::mutex m_mutex;
	std::shared_ptr<const GrammarSet> m_grammars;
	std::atomic<std::uint64_t> m_publication{};
	std::atomic<std::uint64_t> m_revision{};
	std::atomic<bool> m_stopped{ true };
};

} // namespace

std::unique_ptr<ISenpLanguageService> CreateSenpLanguageService(ISenpManagementService& management)
{
	return std::make_unique<CSenpLanguageService>(management);
}

} // namespace senp
