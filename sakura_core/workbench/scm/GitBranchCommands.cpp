/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/scm/GitBranchCommands.h"

#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/scm/GitFailureText.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>
#include <variant>

namespace workbench::scm {

namespace {

using platform::foundation::CallbackBoundary;

//! Upstream's input box strings, from `promptForBranchName`.
constexpr std::wstring_view kBranchNamePrompt = L"Please provide a new branch name";
constexpr std::wstring_view kBranchNamePlaceholder = L"Branch name";
//! Upstream's `git.branchFrom` ref picker placeholder.
constexpr std::wstring_view kBranchFromPlaceholder = L"Select a ref to create the branch from";

[[nodiscard]] std::wstring ResolveText(const GitBranchCommandContext& context, std::string_view key,
	std::wstring_view fallback, std::wstring_view argument = {})
{
	std::wstring result;
	if (context.text) {
		result = context.text(key, argument);
	}
	if (result.empty()) result = fallback;
	std::size_t position = 0;
	while (!argument.empty() && (position = result.find(L"{0}", position)) != std::wstring::npos) {
		result.replace(position, 3, argument);
		position += argument.size();
	}
	return result;
}

[[nodiscard]] GitBranchCommandResult Cancelled()
{
	return { EGitBranchCommandStatus::Cancelled, {} };
}

[[nodiscard]] GitBranchCommandResult Succeeded()
{
	return { EGitBranchCommandStatus::Succeeded, {} };
}

[[nodiscard]] GitBranchCommandResult Failed(std::wstring message)
{
	return { EGitBranchCommandStatus::Failed, std::move(message) };
}

//! `DescribeGitFailure` under the name this file's call sites already use.
[[nodiscard]] std::wstring DescribeFailure(const GitExecutionResult& result, const GitBranchCommandContext& context)
{
	return DescribeGitFailure(result, context.text);
}

[[nodiscard]] bool HasPresenters(const GitBranchCommandContext& context) noexcept
{
	return static_cast<bool>(context.run) && static_cast<bool>(context.quickPick)
		&& static_cast<bool>(context.inputBox);
}

void Notify(const GitBranchCommandContext& context, std::wstring_view message)
{
	if (context.message) {
		context.message(message);
	}
}

//! Reads every ref once. Both commands need the full listing: `git.checkout` to
//! populate its Quick Pick, `git.branch` to reject a name that already exists.
[[nodiscard]] std::variant<std::vector<GitRef>, GitBranchCommandResult> ListRefs(
	const GitBranchCommandContext& context)
{
	const auto result = context.run(BuildForEachRefArguments());
	if (!result.ExitedWithZero()) {
		return Failed(DescribeFailure(result, context));
	}
	const std::string_view bytes(result.OutputBytes());
	return ParseForEachRef(bytes);
}

//! `git rev-parse HEAD`, for the description upstream's `HEADItem` shows. A
//! repository with no commit yet has no HEAD, and that is not an error here:
//! the row is still offered, just without its object name.
[[nodiscard]] std::wstring ReadHeadCommit(const GitBranchCommandContext& context)
{
	const auto result = context.run({ L"rev-parse", L"HEAD" });
	if (!result.ExitedWithZero()) {
		return {};
	}
	const std::string_view bytes(result.OutputBytes());
	auto commit = DecodeGitOutput(bytes);
	while (!commit.empty() && (commit.back() == L'\n' || commit.back() == L'\r')) {
		commit.pop_back();
	}
	return commit;
}

//! Runs one git command whose only interesting outcome is success or a reason.
[[nodiscard]] GitBranchCommandResult RunAction(
	const GitBranchCommandContext& context, const std::vector<std::wstring>& arguments)
{
	const auto result = context.run(arguments);
	if (!result.ExitedWithZero()) {
		return Failed(DescribeFailure(result, context));
	}
	return Succeeded();
}

//! Synchronous callers observe a failure directly from the presenter. The
//! non-modal flow also has a terminal observer, even if presenting the reason fails.
[[nodiscard]] GitBranchCommandResult Report(
	const GitBranchCommandContext& context, GitBranchCommandResult result)
{
	if (result.Status() == EGitBranchCommandStatus::Failed) Notify(context, result.Message());
	return result;
}

//! Reproduces `CheckoutRemoteHeadItem.run`: a local branch that already tracks
//! this remote ref is checked out by name; otherwise git creates the tracking
//! branch. Checking the remote ref out directly would detach HEAD.
[[nodiscard]] GitBranchCommandResult CheckoutRemoteHead(
	const GitBranchCommandContext& context, std::wstring_view refName)
{
	const auto tracking = context.run(BuildTrackingBranchArguments());
	if (tracking.ExitedWithZero()) {
		const std::string_view bytes(tracking.OutputBytes());
		const auto branches = ParseTrackingBranches(bytes, refName);
		if (!branches.empty()) {
			return RunAction(context, BuildCheckoutArguments(branches.front(), false));
		}
	}
	return RunAction(context, BuildCheckoutTrackingArguments(refName));
}

//! Reproduces `promptForBranchName`'s loop. Upstream validates while the user
//! types and keeps the box open on a collision; the native input box has no
//! live validation callback, so the equivalent is to report the collision and
//! ask again with the rejected text still in the field.
[[nodiscard]] bool PromptForBranchName(
	const GitBranchCommandContext& context, const std::vector<GitRef>& refs, std::wstring& branchName)
{
	std::wstring value;
	std::wstring prompt = ResolveText(context, "GitBranchNamePrompt", kBranchNamePrompt);
	while (true) {
		auto typed = context.inputBox(prompt,
			ResolveText(context, "GitBranchNamePlaceholder", kBranchNamePlaceholder), value);
		if (!typed.has_value()) {
			return false;
		}
		const auto validation = ValidateBranchName(*typed, refs, kGitBranchWhitespaceChar, context.text);
		switch (validation.state) {
		case EGitBranchNameValidation::Empty:
			// Upstream's OK button is simply disabled for an empty name, so an
			// empty accept is a cancel rather than an error.
			return false;
		case EGitBranchNameValidation::AlreadyExists:
			// The collision replaces the prompt rather than going to a separate
			// surface, which is the closest reachable equivalent of upstream
			// rendering it inside the still-open input box.
			prompt = validation.message;
			value = std::move(*typed);
			continue;
		case EGitBranchNameValidation::Sanitized:
			// Upstream shows this as an informational notice and still accepts
			// the sanitized name, so it is not a re-prompt.
			Notify(context, validation.message);
			branchName = validation.sanitizedName;
			return true;
		case EGitBranchNameValidation::Valid:
		default:
			branchName = validation.sanitizedName;
			return true;
		}
	}
}

//! `git.branch`'s tail, shared with the `Create new branch...` rows of
//! `git.checkout`'s own Quick Pick.
[[nodiscard]] GitBranchCommandResult CreateBranch(
	const GitBranchCommandContext& context, const std::vector<GitRef>& refs, bool from)
{
	std::wstring target = L"HEAD";
	if (from) {
		const auto items = BuildBranchFromItems(refs, ReadHeadCommit(context), context.text);
		const auto chosen = context.quickPick(items,
			ResolveText(context, "GitBranchFromPlaceholder", kBranchFromPlaceholder));
		if (!chosen.has_value() || *chosen >= items.size()) {
			return Cancelled();
		}
		const auto& item = items[*chosen];
		if (item.Kind() == EGitCheckoutItemKind::Separator) {
			return Cancelled();
		}
		if (!item.RefName().empty()) {
			target = item.RefName();
		}
	}
	std::wstring branchName;
	if (!PromptForBranchName(context, refs, branchName)) {
		return Cancelled();
	}
	return Report(context, RunAction(context, BuildCreateBranchArguments(branchName, target)));
}

//! Continuation form of the branch commands.  The synchronous presenters stay
//! the compatibility boundary for headless callers, while this small state
//! machine lets the native Quick Input surface return to the editor's message
//! loop after each user decision.
class AsyncBranchFlow final : public std::enable_shared_from_this<AsyncBranchFlow> {
public:
	enum class Command { Checkout, CheckoutDetached, Branch, BranchFrom };

	static void Start(const GitBranchCommandContext& context, Command command,
		GitBranchCommandCompletion completion) noexcept
	{
		// Copying an injected presenter can fail. Keep the terminal observer
		// outside the flow until construction (including the context copy) succeeds.
		std::shared_ptr<AsyncBranchFlow> flow;
		if (!CallbackBoundary::Try([&] { flow = std::make_shared<AsyncBranchFlow>(context); })) {
			Deliver(std::move(completion), Failure(L"The branch command could not be started."));
			return;
		}
		flow->m_completion = std::move(completion);
		flow->Begin(command);
	}

	explicit AsyncBranchFlow(const GitBranchCommandContext& context) : m_context(context) {}

private:
	//! The presenter and its answer compete for one handoff. Consuming it
	//! releases the flow from any stale callback copies.
	class Decision final {
	public:
		explicit Decision(std::shared_ptr<AsyncBranchFlow> owner) : m_owner(std::move(owner)) {}

		[[nodiscard]] auto Take() noexcept { return m_owner.exchange(nullptr); }
		[[nodiscard]] bool SearchFailed() const noexcept { return m_searchFailed.load(); }

		static constexpr std::wstring_view kSearchFailure = L"The branch list could not be filtered.";

		template<class Build>
		[[nodiscard]] std::vector<GitCheckoutItem> Search(Build build) noexcept
		{
			const auto flow = m_owner.load();
			if (!flow) return {};
			return CallbackBoundary::Invoke([&] {
				auto items = build(flow->m_context);
				m_searchFailed = false;
				return items;
			}, [&]() noexcept {
				// Search is non-terminal: completion would clear the host's active
				// search callback. A later successful query can restore the list.
				if (m_owner.load() && !m_searchFailed.exchange(true)) {
					(void)CallbackBoundary::Try([&] { Notify(flow->m_context, kSearchFailure); });
				}
				return std::vector<GitCheckoutItem>{};
			});
		}

	private:
		std::atomic<std::shared_ptr<AsyncBranchFlow>> m_owner;
		std::atomic_bool m_searchFailed{ false };
	};
	using Pending = std::shared_ptr<Decision>;

	[[nodiscard]] static GitBranchCommandResult Failure(std::wstring_view reason) noexcept
	{
		// Even an allocation failure while describing the error is terminal.
		return CallbackBoundary::Invoke([&] { return Failed(std::wstring(reason)); },
			[]() noexcept { return GitBranchCommandResult{}; });
	}

	static void Deliver(GitBranchCommandCompletion completion, GitBranchCommandResult result) noexcept
	{
		// Delivery consumes the observer. A throwing observer cannot replay a
		// completed mutation or unwind through the native input callback.
		if (completion) (void)CallbackBoundary::Try([&] { completion(std::move(result)); });
	}

	void Complete(GitBranchCommandResult result) noexcept
	{
		Deliver(std::exchange(m_completion, {}), std::move(result));
	}

	void CompleteGit(GitBranchCommandResult result) noexcept
	{
		if (result.Status() == EGitBranchCommandStatus::Failed) {
			// The result still carries Git's reason if the message surface failed.
			(void)CallbackBoundary::Try([&] { Notify(m_context, result.Message()); });
		}
		Complete(std::move(result));
	}

	template<class Open>
	void Present(std::wstring_view failure, Open open) noexcept
	{
		Pending pending;
		const bool opened = CallbackBoundary::Try([&] {
			pending = std::make_shared<Decision>(shared_from_this());
			open(pending);
		});
		// A presenter may answer synchronously, opening the next input before
		// throwing. Only a still-unanswered presentation can fail this command.
		if (!opened && (!pending || pending->Take())) Complete(Failure(failure));
	}

	template<class Answer, class Action>
	static void Resume(const Pending& pending, std::optional<Answer>& answer,
		std::wstring_view failure, Action action) noexcept
	{
		const auto flow = pending->Take();
		if (!flow) return;
		if (!answer) {
			flow->Complete(Cancelled());
			return;
		}
		if (pending->SearchFailed()) {
			flow->Complete(Failure(Decision::kSearchFailure));
			return;
		}
		if (!CallbackBoundary::Try([&] { action(*flow, *answer); })) flow->Complete(Failure(failure));
	}

	void Begin(Command command) noexcept
	{
		const bool checkout = command == Command::Checkout || command == Command::CheckoutDetached;
		if (!m_context.run || !m_context.quickPickAsync || !m_context.inputBoxAsync) {
			const auto reason = checkout ? L"The checkout command has no presenter."
				: L"The branch command has no presenter.";
			Complete(CallbackBoundary::Invoke([&] {
				return Failed(ResolveText(m_context, checkout ? "GitCheckoutNoPresenter" : "GitBranchNoPresenter",
					reason));
			}, [&]() noexcept { return Failure(reason); }));
			return;
		}
		if (!CallbackBoundary::Try([&] {
			auto listing = ListRefs(m_context);
			if (auto* failure = std::get_if<GitBranchCommandResult>(&listing)) {
				CompleteGit(std::move(*failure));
				return;
			}
			m_refs = std::make_shared<const std::vector<GitRef>>(std::get<std::vector<GitRef>>(std::move(listing)));
			if (checkout) BeginCheckoutPicker(command == Command::CheckoutDetached);
			else BeginCreateBranchFromRefs(command == Command::BranchFrom);
		})) {
			Complete(Failure(L"The branch references could not be read."));
		}
	}

	void BeginCheckoutPicker(bool detached) noexcept
	{
		Present(L"The checkout Quick Pick could not be opened.", [&](const Pending& pending) {
			const auto items = BuildCheckoutItems(*m_refs, detached, true, m_context.text);
			const auto search = [weak = std::weak_ptr(pending), refs = m_refs, detached](std::wstring_view query) {
				// The overlay owns text matching. Only row ordering depends on the query.
				const auto decision = weak.lock();
				if (!decision) return std::vector<GitCheckoutItem>{};
				return decision->Search([refs, detached, query](const GitBranchCommandContext& context) {
					return BuildCheckoutItems(*refs, detached, query.empty(), context.text);
				});
			};
			m_context.quickPickAsync(items, CheckoutPlaceholder(detached, m_context.text), search,
				[pending, detached](std::optional<GitCheckoutItem> selected) {
					Resume(pending, selected, L"The checkout command could not be completed.",
						[detached](auto& flow, const GitCheckoutItem& item) { flow.OnCheckoutPicked(detached, item); });
				});
		});
	}

	void OnCheckoutPicked(bool detached, const GitCheckoutItem& item)
	{
		switch (item.Kind()) {
		case EGitCheckoutItemKind::CreateBranch:
			BeginCreateBranchFromRefs(false);
			return;
		case EGitCheckoutItemKind::CreateBranchFrom:
			BeginCreateBranchFromRefs(true);
			return;
		case EGitCheckoutItemKind::CheckoutDetached:
			// Like the synchronous flow, refresh refs when opening the detached picker.
			Begin(Command::CheckoutDetached);
			return;
		case EGitCheckoutItemKind::Separator:
			Complete(Cancelled());
			return;
		case EGitCheckoutItemKind::Ref:
		default:
			break;
		}
		if (item.RefName().empty()) {
			Complete(Cancelled());
			return;
		}
		if (item.RefKind() == EGitRefKind::RemoteHead && !detached) {
			CompleteGit(CheckoutRemoteHead(m_context, item.RefName()));
		}
		else {
			CompleteGit(RunAction(m_context, BuildCheckoutArguments(item.RefName(), detached)));
		}
	}

	void BeginCreateBranchFromRefs(bool from) noexcept
	{
		if (!from) {
			BeginBranchNamePrompt({}, {});
			return;
		}
		Present(L"The branch-from Quick Pick could not be opened.", [&](const Pending& pending) {
			// HEAD's description is optional, including when the probe throws.
			const auto headCommit = CallbackBoundary::Invoke([&] { return ReadHeadCommit(m_context); },
				[]() noexcept { return std::wstring{}; });
			const auto items = BuildBranchFromItems(*m_refs, headCommit, m_context.text);
			const auto search = [weak = std::weak_ptr(pending), items](std::wstring_view) {
				const auto decision = weak.lock();
				if (!decision) return std::vector<GitCheckoutItem>{};
				return decision->Search([&](const GitBranchCommandContext&) { return items; });
			};
			m_context.quickPickAsync(items, ResolveText(m_context, "GitBranchFromPlaceholder",
				kBranchFromPlaceholder), search, [pending](std::optional<GitCheckoutItem> selected) {
					Resume(pending, selected, L"The branch could not be created.",
						[](auto& flow, const GitCheckoutItem& item) {
							if (item.Kind() == EGitCheckoutItemKind::Separator) {
								flow.Complete(Cancelled());
								return;
							}
							if (!item.RefName().empty()) flow.m_target = item.RefName();
							flow.BeginBranchNamePrompt({}, {});
						});
				});
		});
	}

	void BeginBranchNamePrompt(std::wstring_view value, std::wstring_view collision) noexcept
	{
		Present(L"The branch name input could not be opened.", [&](const Pending& pending) {
			const auto prompt = collision.empty() ? ResolveText(m_context, "GitBranchNamePrompt",
				kBranchNamePrompt) : std::wstring(collision);
			m_context.inputBoxAsync(prompt,
				ResolveText(m_context, "GitBranchNamePlaceholder", kBranchNamePlaceholder),
				value, [pending](std::optional<std::wstring> typed) {
					Resume(pending, typed, L"The branch could not be created.",
						[](auto& flow, const std::wstring& name) { flow.OnBranchNameTyped(name); });
				});
		});
	}

	void OnBranchNameTyped(const std::wstring& typed)
	{
		const auto validation = ValidateBranchName(typed, *m_refs, kGitBranchWhitespaceChar, m_context.text);
		switch (validation.state) {
		case EGitBranchNameValidation::Empty:
			Complete(Cancelled());
			return;
		case EGitBranchNameValidation::AlreadyExists:
			BeginBranchNamePrompt(typed, validation.message);
			return;
		case EGitBranchNameValidation::Sanitized:
			Notify(m_context, validation.message);
			break;
		case EGitBranchNameValidation::Valid:
		default:
			break;
		}
		CompleteGit(RunAction(m_context, BuildCreateBranchArguments(validation.sanitizedName, m_target)));
	}

	const GitBranchCommandContext m_context;
	GitBranchCommandCompletion m_completion;
	std::shared_ptr<const std::vector<GitRef>> m_refs;
	std::wstring m_target = L"HEAD";
};

} // namespace

std::vector<std::wstring> BuildTrackingBranchArguments()
{
	return { L"for-each-ref", L"--format", std::wstring(kGitTrackingRefsFormat), L"refs/heads" };
}

std::vector<std::wstring> ParseTrackingBranches(std::string_view bytes, std::wstring_view remoteRefName)
{
	std::vector<std::wstring> branches;
	if (remoteRefName.empty()) {
		return branches;
	}
	const std::wstring text = DecodeGitOutput(bytes);
	std::size_t begin = 0;
	while (begin <= text.size()) {
		std::size_t end = text.find(L'\n', begin);
		if (end == std::wstring::npos) {
			end = text.size();
		}
		std::wstring_view line(text.data() + begin, end - begin);
		begin = end + 1;
		while (!line.empty() && (line.back() == L'\r' || line.back() == L' ' || line.back() == L'\t')) {
			line.remove_suffix(1);
		}
		while (!line.empty() && (line.front() == L' ' || line.front() == L'\t')) {
			line.remove_prefix(1);
		}
		const std::size_t nul = line.find(L'\0');
		if (nul == std::wstring_view::npos) {
			continue;
		}
		const auto name = line.substr(0, nul);
		const auto upstream = line.substr(nul + 1);
		if (name.empty() || upstream != remoteRefName) {
			continue;
		}
		branches.emplace_back(name);
	}
	return branches;
}

GitBranchCommandResult RunGitCheckout(const GitBranchCommandContext& context, bool detached)
{
	if (!HasPresenters(context)) {
		return Failed(ResolveText(context, "GitCheckoutNoPresenter", L"The checkout command has no presenter."));
	}
	auto listing = ListRefs(context);
	if (auto* failure = std::get_if<GitBranchCommandResult>(&listing)) {
		return Report(context, std::move(*failure));
	}
	const auto& refs = std::get<std::vector<GitRef>>(listing);

	// The native Quick Pick has no filter box, so the filter is always empty and
	// upstream's command-rows-first ordering is the one that applies.
	const auto items = BuildCheckoutItems(refs, detached, true, context.text);
	const auto chosen = context.quickPick(items, CheckoutPlaceholder(detached, context.text));
	if (!chosen.has_value() || *chosen >= items.size()) {
		return Cancelled();
	}
	const auto& item = items[*chosen];
	switch (item.Kind()) {
	case EGitCheckoutItemKind::CreateBranch:
		return CreateBranch(context, refs, false);
	case EGitCheckoutItemKind::CreateBranchFrom:
		return CreateBranch(context, refs, true);
	case EGitCheckoutItemKind::CheckoutDetached:
		// Upstream's row runs `git.checkoutDetached`, which re-opens the picker
		// with the tag group and the command rows removed.
		return RunGitCheckout(context, true);
	case EGitCheckoutItemKind::Separator:
		return Cancelled();
	case EGitCheckoutItemKind::Ref:
	default:
		break;
	}
	if (item.RefName().empty()) {
		return Cancelled();
	}
	if (item.RefKind() == EGitRefKind::RemoteHead && !detached) {
		return Report(context, CheckoutRemoteHead(context, item.RefName()));
	}
	return Report(context, RunAction(context, BuildCheckoutArguments(item.RefName(), detached)));
}

GitBranchCommandResult RunGitCreateBranch(const GitBranchCommandContext& context, bool from)
{
	if (!HasPresenters(context)) {
		return Failed(ResolveText(context, "GitBranchNoPresenter", L"The branch command has no presenter."));
	}
	auto listing = ListRefs(context);
	if (auto* failure = std::get_if<GitBranchCommandResult>(&listing)) {
		return Report(context, std::move(*failure));
	}
	const auto& refs = std::get<std::vector<GitRef>>(listing);
	return CreateBranch(context, refs, from);
}

void RunGitCheckoutAsync(const GitBranchCommandContext& context, bool detached,
	GitBranchCommandCompletion completion)
{
	AsyncBranchFlow::Start(context, detached ? AsyncBranchFlow::Command::CheckoutDetached
		: AsyncBranchFlow::Command::Checkout, std::move(completion));
}

void RunGitCreateBranchAsync(const GitBranchCommandContext& context, bool from,
	GitBranchCommandCompletion completion)
{
	AsyncBranchFlow::Start(context, from ? AsyncBranchFlow::Command::BranchFrom
		: AsyncBranchFlow::Command::Branch, std::move(completion));
}

} // namespace workbench::scm
