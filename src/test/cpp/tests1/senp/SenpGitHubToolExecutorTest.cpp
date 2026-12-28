/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "senp/github/SenpGitHubToolExecutor.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>

namespace {
using namespace senp;
using namespace senp::github;
using platform::controlipc::ControlSenpRpcRequest;
using platform::controlipc::ControlSenpRpcResponse;
using platform::controlipc::EControlSenpAccountState;
using platform::controlipc::EControlSenpRpcStatus;
using platform::controlipc::SenpToolExecutionScope;
using platform::controlipc::SenpToolReadCommand;
using platform::process::EBoundedProcessStatus;
using platform::process::EBoundedProcessStream;

constexpr std::uint32_t kIdleTimeoutMilliseconds = 5000;

std::vector<std::uint8_t> Bytes(const std::string_view value)
{
	return { value.begin(), value.end() };
}

std::wstring Digest()
{
	return std::wstring(64, L'a');
}

class Authority final : public ISenpToolGrantAuthority {
public:
	std::optional<SenpApprovedToolOwner> Resolve(std::wstring_view profileId,
		std::wstring_view extensionId) const override
	{
		return SenpApprovedToolOwner(std::wstring(profileId), std::wstring(extensionId),
			Digest(), 1, SenpToolCapability::GitHubRepositoryRead, true);
	}
};

class Credential final : public IGhAccountCredential {
public:
	GhProcessOutcome RunAuthenticated(const std::vector<std::wstring>& arguments,
		std::uint32_t, std::size_t, std::size_t, HANDLE) override
	{
		m_arguments = arguments;
		return m_outcome;
	}
	//! A streamed run hands its bytes to the observer and keeps none: that is
	//! what makes a log a resource rather than a page carried in an outcome.
	GhProcessOutcome RunAuthenticatedStreaming(const std::vector<std::wstring>& arguments,
		std::uint32_t, std::size_t, std::size_t,
		std::shared_ptr<platform::process::IBoundedProcessOutputObserver> observer, HANDLE) override
	{
		m_arguments = arguments;
		if (observer && !std::ranges::all_of(m_streamed, [&observer](const auto& chunk) {
				return observer->OnOutput(EBoundedProcessStream::StandardOutput, chunk);
			})) {
			return { EBoundedProcessStatus::ObserverRejected, -1, {}, {} };
		}
		return { m_streamStatus, m_streamStatus == EBoundedProcessStatus::Succeeded ? 0 : 1, {}, {} };
	}
	void Revoke() noexcept override {}
	void Set(const std::string& response)
	{
		m_outcome = { EBoundedProcessStatus::Succeeded, 0, Bytes(response), {} };
	}
	void SetStream(const EBoundedProcessStatus status, const std::vector<std::string>& chunks)
	{
		m_streamStatus = status;
		m_streamed.clear();
		std::ranges::transform(chunks, std::back_inserter(m_streamed),
			[](const auto& chunk) { return Bytes(chunk); });
	}
	[[nodiscard]] const std::vector<std::wstring>& Arguments() const noexcept { return m_arguments; }
private:
	GhProcessOutcome m_outcome{ EBoundedProcessStatus::Failed, 1, {}, {} };
	std::vector<std::wstring> m_arguments;
	std::vector<std::vector<std::uint8_t>> m_streamed;
	EBoundedProcessStatus m_streamStatus{ EBoundedProcessStatus::Succeeded };
};

class ConnectionPlatform final : public IGhConnectionPlatform {
public:
	explicit ConnectionPlatform(std::shared_ptr<Credential> credential) : m_credential(std::move(credential)) {}
	GhConnectionCheckResult Check(const GhToolProbe&, std::wstring_view configuration,
		std::wstring_view hostname, std::optional<std::wstring_view>, HANDLE) override
	{
		return { GhConnectionTerminal::Succeeded,
			GhAccountIdentity(std::wstring(hostname), L"octocat", L"keyring", std::wstring(configuration)),
			m_credential };
	}
private:
	std::shared_ptr<Credential> m_credential;
};

class ToolPlatform final : public IGhToolPlatform {
public:
	explicit ToolPlatform(GhToolAvailability failure = GhToolAvailability::Available) : m_failure(failure) {}
	std::optional<GhToolResolution> ResolveExecutable() const override
	{
		if (m_failure == GhToolAvailability::NotInstalled) return std::nullopt;
		return GhToolResolution{ L"C:/Tools/gh.exe", GhToolDiscovery::SearchPath };
	}
	bool VerifyExecutableTrust(const std::wstring&) const override { return m_failure != GhToolAvailability::UntrustedExecutable; }
	GhProcessOutcome Run(const GhProcessInvocation& invocation, HANDLE) const override
	{
		EXPECT_EQ(std::vector<std::wstring>{ L"--version" }, invocation.Arguments());
		if (m_failure == GhToolAvailability::TimedOut) return { EBoundedProcessStatus::TimedOut, -1, {}, {} };
		if (m_failure == GhToolAvailability::ProbeFailed) return { EBoundedProcessStatus::Succeeded, 0, Bytes("unknown"), {} };
		if (m_failure == GhToolAvailability::UnsupportedVersion)
			return { EBoundedProcessStatus::Succeeded, 0, Bytes("gh version 2.92.9 (old)\n"), {} };
		return { EBoundedProcessStatus::Succeeded, 0, Bytes("gh version 2.93.0 (2026-05-27)\n"), {} };
	}
private:
	GhToolAvailability m_failure;
};

class ProfileSource final : public ISenpGitHubProfileSource {
public:
	std::shared_ptr<CGhConnectionLifecycle> Connection(std::wstring_view profileId) override
	{
		return Serves(profileId) ? m_lifecycle : nullptr;
	}
	std::optional<GhSelectedRepository> Repository(std::wstring_view profileId) override
	{
		if (!Serves(profileId) || !m_repository) return std::nullopt;
		return m_repository;
	}
	platform::controlipc::EControlSenpRpcStatus AdoptWorkspace(
		const platform::controlipc::SenpWorkspaceAdoption& adoption) override
	{
		m_adopted.push_back(adoption);
		return m_adoptStatus;
	}
	void WithdrawWorkspace(const platform::controlipc::SenpConnectionIdentity& connection) override
	{
		m_withdrawn.push_back(connection);
	}
	void SetLifecycle(std::shared_ptr<CGhConnectionLifecycle> lifecycle) { m_lifecycle = std::move(lifecycle); }
	void ClearRepository() noexcept { m_repository.reset(); }
	void SetRepository(GhSelectedRepository repository) { m_repository = std::move(repository); }
	//! Serves the same connection and repository for one more profile, so a
	//! test can hold a scope of another profile beside the first.
	void AddProfile(std::wstring profileId) { m_profileIds.push_back(std::move(profileId)); }

	// Assertions only ever read what this fixture recorded; nothing outside the
	// class ever sets adoptStatus or appends to adopted/withdrawn directly, so
	// those stay behind an observation-only surface instead of public fields.
	[[nodiscard]] const std::vector<platform::controlipc::SenpWorkspaceAdoption>& Adopted() const noexcept { return m_adopted; }
	[[nodiscard]] const std::vector<platform::controlipc::SenpConnectionIdentity>& Withdrawn() const noexcept { return m_withdrawn; }
private:
	[[nodiscard]] bool Serves(std::wstring_view profileId) const
	{
		return std::ranges::find(m_profileIds, profileId) != m_profileIds.end();
	}
	EControlSenpRpcStatus m_adoptStatus = EControlSenpRpcStatus::Succeeded;
	std::vector<platform::controlipc::SenpWorkspaceAdoption> m_adopted;
	std::vector<platform::controlipc::SenpConnectionIdentity> m_withdrawn;
	std::vector<std::wstring> m_profileIds{ L"profile-1" };
	std::shared_ptr<CGhConnectionLifecycle> m_lifecycle;
	std::optional<GhSelectedRepository> m_repository{
		GhSelectedRepository(L"repo-identity-1", L"origin", L"github.com", L"owner", L"repo") };
};

struct OwnerValues final {
	const std::wstring packageDigest = Digest();
	const std::int64_t workspaceRevision = 2;
	const std::int64_t accountGeneration = 1;
};
ContributionOwnerIdentity Owner(const OwnerValues& values = {})
{
	return { L"sakura.github-pull-requests", values.packageDigest, 3, values.workspaceRevision, values.accountGeneration };
}

SenpToolExecutionScope Scope()
{
	return { 7, 1234, L"profile-1", Owner() };
}

SenpToolReadCommand IssueList()
{
	return { L"issues:open", L"github", L"repositoryRead", { { L"shape", L"issues" }, { L"state", L"open" } } };
}

SenpToolReadCommand JobLog()
{
	return { L"job:77:log", L"github", L"jobLog", { { L"id", L"77" } } };
}

class Fixture final {
public:
	Fixture()
	{
		auto lifecycle = std::make_shared<CGhConnectionLifecycle>(m_connection, m_grants,
			L"profile-1", L"C:/Profiles/gh");
		CGhToolPolicy policy(m_tool, L"C:/Sakura");
		const auto probe = policy.Probe(nullptr);
		auto attempt = lifecycle->Begin(L"github.com", std::nullopt);
		if (attempt) (void)lifecycle->Complete(std::move(*attempt), probe, nullptr);
		m_profiles->SetLifecycle(std::move(lifecycle));
		m_credential->Set("HTTP/2.0 200 OK\r\nContent-Type: application/json\r\nETag: W/\"abc\"\r\n\r\n"
			"[{\"id\":1,\"title\":\"first\"}]");
		m_executor = std::make_unique<CSenpGitHubToolExecutor>(m_tool, m_profiles, L"C:/Sakura");
	}
	[[nodiscard]] CSenpGitHubToolExecutor& Executor() noexcept { return *m_executor; }
	[[nodiscard]] Credential& CredentialValue() noexcept { return *m_credential; }
	[[nodiscard]] ProfileSource& Profiles() noexcept { return *m_profiles; }
	//! Starts one read and waits for its worker terminal without polling `gh`.
	[[nodiscard]] std::optional<effect::ToolCompleted> Fetch(const SenpToolExecutionScope& scope,
		const SenpToolReadCommand& command)
	{
		if (m_executor->StartRead(scope, command) != EControlSenpRpcStatus::Succeeded) return std::nullopt;
		if (!m_executor->WaitForIdle(kIdleTimeoutMilliseconds)) return std::nullopt;
		return m_executor->TakeCompleted(scope);
	}
private:
	std::shared_ptr<Credential> m_credential{ std::make_shared<Credential>() };
	std::shared_ptr<ConnectionPlatform> m_connection{ std::make_shared<ConnectionPlatform>(m_credential) };
	std::shared_ptr<ToolPlatform> m_tool{ std::make_shared<ToolPlatform>() };
	std::shared_ptr<Authority> m_authority{ std::make_shared<Authority>() };
	CSenpToolGrants m_grants{ m_authority };
	std::shared_ptr<ProfileSource> m_profiles{ std::make_shared<ProfileSource>() };
	std::unique_ptr<CSenpGitHubToolExecutor> m_executor;
};

std::wstring ResourceHandle(const effect::ToolCompleted& completed)
{
	const auto begin = completed.data.find(L"\"resource\":\"");
	if (begin == std::wstring::npos) return {};
	const auto start = begin + 12;
	const auto end = completed.data.find(L'"', start);
	return end == std::wstring::npos ? std::wstring() : completed.data.substr(start, end - start);
}

//! Reads the etag member back out of a completion envelope, unescaping the
//! JSON string exactly the way the guest's parser does.
std::wstring EnvelopeEntityTag(const effect::ToolCompleted& completed)
{
	const auto begin = completed.data.find(L"\"etag\":\"");
	if (begin == std::wstring::npos) return {};
	std::wstring value;
	for (std::size_t index = begin + 8; index < completed.data.size(); ++index) {
		const auto character = completed.data[index];
		if (character == L'\\') {
			if (index + 1 >= completed.data.size()) return {};
			value.push_back(completed.data[++index]);
			continue;
		}
		if (character == L'"') return value;
		value.push_back(character);
	}
	return {};
}

} // namespace

TEST(SenpGitHubToolExecutor, TranslatesOnlyTheClosedShapeSet)
{
	const GhSelectedRepository repository(L"repo-identity-1", L"origin", L"github.com", L"owner", L"repo");
	const auto issues = BuildRepositoryReadRequest(repository,
		{ { L"shape", L"issues" }, { L"state", L"open" }, { L"page", L"2" } });
	ASSERT_TRUE(issues);
	EXPECT_EQ((std::vector<std::wstring>{ L"issues" }), issues->ResourceSegments());
	EXPECT_EQ(L"owner", issues->Owner());
	ASSERT_EQ(2U, issues->Query().size());
	EXPECT_EQ(L"page", issues->Query()[0].first);
	EXPECT_EQ(L"state", issues->Query()[1].first);

	const auto jobs = BuildRepositoryReadRequest(repository, { { L"shape", L"runJobs" }, { L"id", L"42" } });
	ASSERT_TRUE(jobs);
	EXPECT_EQ((std::vector<std::wstring>{ L"actions", L"runs", L"42", L"jobs" }), jobs->ResourceSegments());

	// A run attempt is named by two numbers. The second is required exactly for
	// the attempt shapes and refused everywhere else, so neither number can be
	// silently dropped into a read of a different resource.
	const auto attemptJobs = BuildRepositoryReadRequest(repository,
		{ { L"shape", L"runAttemptJobs" }, { L"id", L"42" }, { L"attempt", L"2" } });
	ASSERT_TRUE(attemptJobs);
	EXPECT_EQ((std::vector<std::wstring>{ L"actions", L"runs", L"42", L"attempts", L"2", L"jobs" }),
		attemptJobs->ResourceSegments());

	// An unknown shape, a missing or surplus id, a missing or surplus attempt, a
	// free path and an unlisted query name are all refused before anything
	// reaches the tool policy.
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, { { L"shape", L"secrets" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, { { L"shape", L"issue" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, { { L"shape", L"issues" }, { L"id", L"1" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, { { L"shape", L"issue" }, { L"id", L"01" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, { { L"shape", L"issue" }, { L"id", L"1/../secrets" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, { { L"shape", L"issues" }, { L"path", L"secrets" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, { { L"shape", L"issues" }, { L"state", L"" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, { { L"shape", L"runAttempt" }, { L"id", L"42" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository,
		{ { L"shape", L"run" }, { L"id", L"42" }, { L"attempt", L"2" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository,
		{ { L"shape", L"runAttempt" }, { L"id", L"42" }, { L"attempt", L"0x2" } }));
	EXPECT_FALSE(BuildRepositoryReadRequest(repository, {}));
}

/*!
	@brief Every read the two shipped GitHub extensions can issue is admitted.

	The shape set and the extensions are written on opposite sides of the SENP
	boundary, and each side passed its own tests while naming resources the other
	side did not recognise: every real read was refused as InvalidRequest, which
	no unit test on either side could see. This table is the two sides written
	down together - a shape an extension emits but this executor lacks is not a
	missing feature, it is a view that fails every read it issues.
*/
TEST(SenpGitHubToolExecutor, AdmitsEveryShapeTheShippedExtensionsEmit)
{
	const GhSelectedRepository repository(L"repo-identity-1", L"origin", L"github.com", L"owner", L"repo");
	// Each row is a fixed fact about one shape this table documents once and
	// never revises after construction. The fields stay behind an
	// observation-only surface (rather than public data this loop could
	// reassign) with a positional constructor matching the table rows below.
	struct Expectation {
		Expectation(std::wstring shapeValue, std::wstring idValue, std::wstring attemptValue,
			std::vector<std::wstring> segmentsValue)
			: shape(std::move(shapeValue)), id(std::move(idValue)), attempt(std::move(attemptValue)),
			segments(std::move(segmentsValue))
		{
		}

		[[nodiscard]] const std::wstring& Shape() const noexcept { return shape; }
		[[nodiscard]] const std::wstring& Id() const noexcept { return id; }
		[[nodiscard]] const std::wstring& Attempt() const noexcept { return attempt; }
		[[nodiscard]] const std::vector<std::wstring>& Segments() const noexcept { return segments; }

	private:
		std::wstring shape;
		std::wstring id;
		std::wstring attempt;
		std::vector<std::wstring> segments;
	};
	const std::vector<Expectation> expectations{
		// sakura-github-pull-requests
		{ L"issues", L"", L"", { L"issues" } },
		{ L"pulls", L"", L"", { L"pulls" } },
		{ L"issue", L"7", L"", { L"issues", L"7" } },
		{ L"pull", L"8", L"", { L"pulls", L"8" } },
		{ L"issueComments", L"8", L"", { L"issues", L"8", L"comments" } },
		{ L"issueComment", L"91", L"", { L"issues", L"comments", L"91" } },
		// sakura-github-actions
		{ L"workflows", L"", L"", { L"actions", L"workflows" } },
		{ L"runs", L"", L"", { L"actions", L"runs" } },
		{ L"workflowRuns", L"31", L"", { L"actions", L"workflows", L"31", L"runs" } },
		{ L"run", L"51", L"", { L"actions", L"runs", L"51" } },
		{ L"runAttempt", L"51", L"2", { L"actions", L"runs", L"51", L"attempts", L"2" } },
		{ L"runAttemptJobs", L"51", L"2", { L"actions", L"runs", L"51", L"attempts", L"2", L"jobs" } },
		{ L"job", L"71", L"", { L"actions", L"jobs", L"71" } },
	};
	for (const auto& expectation : expectations) {
		// Every shape is ASCII by construction, so the trace narrows one code
		// unit at a time rather than converting through a locale.
		std::string named;
		std::ranges::transform(expectation.Shape(), std::back_inserter(named),
			[](const auto& item) { return static_cast<char>(item); });
		SCOPED_TRACE(named);
		std::vector<effect::Field> arguments{ { L"shape", expectation.Shape() } };
		if (!expectation.Id().empty()) arguments.push_back({ L"id", expectation.Id() });
		if (!expectation.Attempt().empty()) arguments.push_back({ L"attempt", expectation.Attempt() });
		const auto request = BuildRepositoryReadRequest(repository, arguments);
		ASSERT_TRUE(request);
		EXPECT_EQ(expectation.Segments(), request->ResourceSegments());
	}

	// The query names both extensions send with their list reads. An unforwarded
	// one would drop the sort order or the page silently rather than failing.
	const auto listed = BuildRepositoryReadRequest(repository,
		{ { L"shape", L"issues" }, { L"state", L"open" }, { L"sort", L"updated" },
			{ L"direction", L"desc" }, { L"per_page", L"50" }, { L"page", L"2" },
			{ L"branch", L"main" } });
	ASSERT_TRUE(listed);
	EXPECT_EQ(6U, listed->Query().size());
}

TEST(SenpGitHubToolExecutor, CarriesAWorkspaceDeclarationWithoutReadingAFolder)
{
	Fixture fixture;
	const platform::controlipc::SenpWorkspaceAdoption adoption(
		platform::controlipc::SenpConnectionIdentity(7, 1234), L"profile-1",
		platform::controlipc::ControlSenpRpcWorkspace(5, 11, { L"file:///c:/work/repo" }));
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().AdoptWorkspace(adoption));
	// Forwarded, not stored: resolving folders to a repository means reading git
	// remotes, which belongs on the worker that owns every blocking lookup here.
	ASSERT_EQ(1U, fixture.Profiles().Adopted().size());
	EXPECT_EQ(L"profile-1", fixture.Profiles().Adopted().front().ProfileId());
	EXPECT_EQ(11, fixture.Profiles().Adopted().front().Workspace().Revision());

	// A declaration that names no connection could never be withdrawn, and one
	// that names no profile answers for nothing. Neither reaches the source.
	const platform::controlipc::SenpWorkspaceAdoption nameless(
		platform::controlipc::SenpConnectionIdentity(), adoption.ProfileId(), adoption.Workspace());
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest, fixture.Executor().AdoptWorkspace(nameless));
	const platform::controlipc::SenpWorkspaceAdoption profileless(
		adoption.Connection(), std::wstring(), adoption.Workspace());
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest, fixture.Executor().AdoptWorkspace(profileless));
	EXPECT_EQ(1U, fixture.Profiles().Adopted().size());

	fixture.Executor().WithdrawWorkspace(adoption.Connection());
	ASSERT_EQ(1U, fixture.Profiles().Withdrawn().size());
	EXPECT_EQ(7U, fixture.Profiles().Withdrawn().front().SessionId());
	EXPECT_EQ(1234U, fixture.Profiles().Withdrawn().front().ClientProcessId());
}

TEST(SenpGitHubToolExecutor, PublishesOneFetchedPageAsAReadableResource)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, completed->status);
	EXPECT_EQ(L"issues:open", completed->readId);
	const auto handle = ResourceHandle(*completed);
	ASSERT_FALSE(handle.empty());
	// The extension parses this body itself and the protocol gives it no way to
	// read a resource, so the body travels inside the completion. Everything the
	// page was answered with travels beside it, unchanged.
	EXPECT_NE(std::wstring::npos, completed->data.find(LR"(,"body":[{"id":1,"title":"first"}]})"));
	EXPECT_NE(std::wstring::npos, completed->data.find(LR"("httpStatus":200)"));
	EXPECT_NE(std::wstring::npos, completed->data.find(LR"("page":1)"));

	ControlSenpRpcResponse response;
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(scope, handle, 0, 64 * 1024, response));
	EXPECT_EQ("[{\"id\":1,\"title\":\"first\"}]", response.ResourceBytes());
	EXPECT_EQ(handle, response.ResourceHandle());
	// The whole chunk, as the store answered it. Without the length and the end
	// the editor could not tell a finished body from a truncated one, and would
	// have to decide that from the byte count it happened to receive.
	EXPECT_EQ(static_cast<std::uint8_t>(TextResourceState::Complete), response.ResourceState());
	EXPECT_EQ(static_cast<std::uint8_t>(TextResourceEnd::Complete), response.ResourceEnd());
	EXPECT_EQ(response.ResourceBytes().size(), response.ResourceLength());

	// The argv reaching the credential is the one the closed policy built.
	const auto& arguments = fixture.CredentialValue().Arguments();
	ASSERT_FALSE(arguments.empty());
	EXPECT_EQ(L"api", arguments.front());
	EXPECT_EQ(L"repos/owner/repo/issues?state=open", arguments.back());

	// One terminal is drained exactly once.
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));
}

TEST(SenpGitHubToolExecutor, PublishesTheEntityTagVerbatimAndAcceptsItBack)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, completed->status);
	// The tag travels as a JSON string, so its quotes are escaped, not
	// dropped: the guest must be able to hand the same value back.
	EXPECT_NE(std::wstring::npos, completed->data.find(L",\"etag\":\"W/\\\"abc\\\"\""));
	EXPECT_EQ(L"W/\"abc\"", EnvelopeEntityTag(*completed));

	// A fresh read on another resource sends the tag back as If-None-Match.
	const SenpToolReadCommand conditional{ L"pulls:conditional", L"github", L"repositoryRead",
		{ { L"shape", L"pulls" }, { L"etag", EnvelopeEntityTag(*completed) } } };
	const auto refreshed = fixture.Fetch(scope, conditional);
	ASSERT_TRUE(refreshed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, refreshed->status);
	const auto& arguments = fixture.CredentialValue().Arguments();
	EXPECT_NE(arguments.end(), std::ranges::find(arguments, L"If-None-Match: W/\"abc\""));
}

TEST(SenpGitHubToolExecutor, RoundTripsAnEntityTagAtTheEnvelopeBound)
{
	Fixture fixture;
	const auto scope = Scope();
	// The reader bounds an entity tag at 256 bytes; the envelope must carry
	// all of them, not cut the tag at an unrelated length.
	const std::string tag = "\"" + std::string(254, 'a') + "\"";
	fixture.CredentialValue().Set("HTTP/2.0 200 OK\r\nContent-Type: application/json\r\nETag: "
		+ tag + "\r\n\r\n[{\"id\":1,\"title\":\"first\"}]");
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, completed->status);
	const std::wstring widened(tag.begin(), tag.end());
	EXPECT_EQ(widened, EnvelopeEntityTag(*completed));

	const SenpToolReadCommand conditional{ L"pulls:conditional", L"github", L"repositoryRead",
		{ { L"shape", L"pulls" }, { L"etag", widened } } };
	const auto refreshed = fixture.Fetch(scope, conditional);
	ASSERT_TRUE(refreshed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, refreshed->status);
	const auto& arguments = fixture.CredentialValue().Arguments();
	EXPECT_NE(arguments.end(), std::ranges::find(arguments, L"If-None-Match: " + widened));
}

TEST(SenpGitHubToolExecutor, AnswersANotModifiedReadWithTheFlagInsteadOfABody)
{
	Fixture fixture;
	fixture.CredentialValue().Set("HTTP/2.0 304 Not Modified\r\nETag: \"same\"\r\n\r\n");
	const auto scope = Scope();
	const SenpToolReadCommand conditional{ L"issues:conditional", L"github", L"repositoryRead",
		{ { L"shape", L"issues" }, { L"state", L"open" }, { L"etag", L"\"same\"" } } };
	const auto completed = fixture.Fetch(scope, conditional);
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, completed->status);
	EXPECT_NE(std::wstring::npos, completed->data.find(LR"(,"notModified":true)"));
	EXPECT_EQ(L"\"same\"", EnvelopeEntityTag(*completed));
	// A body-less answer carries no body member at all.
	EXPECT_EQ(std::wstring::npos, completed->data.find(LR"(,"body":)"));
}

TEST(SenpGitHubToolExecutor, ANotModifiedRefreshKeepsThePageResourceItAlreadyPublished)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto first = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(first);
	const auto handle = ResourceHandle(*first);
	ASSERT_FALSE(handle.empty());

	// Not modified means the page the read already published is still the
	// current one: that resource stays readable, and the answer names no new,
	// empty resource in its place.
	fixture.CredentialValue().Set("HTTP/2.0 304 Not Modified\r\nETag: W/\"abc\"\r\n\r\n");
	const auto refreshed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(refreshed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, refreshed->status);
	EXPECT_NE(std::wstring::npos, refreshed->data.find(LR"(,"notModified":true)"));
	EXPECT_TRUE(ResourceHandle(*refreshed).empty());
	ControlSenpRpcResponse response;
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(scope, handle, 0, 64 * 1024, response));
	EXPECT_EQ("[{\"id\":1,\"title\":\"first\"}]", response.ResourceBytes());
}

TEST(SenpGitHubToolExecutor, RefusesAReadForAHostOtherThanTheConnectedAccounts)
{
	Fixture fixture;
	// The remote parser admits any https:// host; a workspace remote on another
	// host must not aim gh at it with this account's token. The refusal is
	// synchronous, the same way other invalid requests are refused here.
	fixture.Profiles().SetRepository(GhSelectedRepository(L"repo-identity-2", L"origin",
		L"evil.example", L"owner", L"repo"));
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest,
		fixture.Executor().StartRead(Scope(), IssueList()));
	EXPECT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	EXPECT_TRUE(fixture.CredentialValue().Arguments().empty());

	// The same host under different case is still the account's own host, so
	// the host comparison admits it; the policy's own lowercase-host shape
	// validation is what then ends that read, still without running gh.
	fixture.Profiles().SetRepository(GhSelectedRepository(L"repo-identity-3", L"origin",
		L"GitHub.com", L"owner", L"repo"));
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(Scope(),
		{ L"issues:case", L"github", L"repositoryRead", { { L"shape", L"issues" } } }));
	EXPECT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	EXPECT_TRUE(fixture.CredentialValue().Arguments().empty());
}

TEST(SenpGitHubToolExecutor, AnswersAnItemReadInTheSameEnvelopeAsAPage)
{
	Fixture fixture;
	fixture.CredentialValue().Set("HTTP/2.0 200 OK\r\nContent-Type: application/json\r\n\r\n"
		"{\"id\":11,\"number\":7}");
	const SenpToolReadCommand detail{ L"issue-detail:7", L"github", L"repositoryRead",
		{ { L"shape", L"issue" }, { L"id", L"7" } } };
	const auto completed = fixture.Fetch(Scope(), detail);
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, completed->status);
	// One item is answered exactly the way one page is, member for member. The
	// extension that read this completion as though it were the item parsed
	// nothing, and said so only against real data: its own canned answers were
	// the bare object this executor never sends.
	EXPECT_EQ(LR"({"bytes":20,"httpStatus":200,"page":1,"resource":")"
		+ ResourceHandle(*completed) + LR"(","body":{"id":11,"number":7}})", completed->data);
}

TEST(SenpGitHubToolExecutor, AnswersTheAdoptedAccountGenerationWithoutAnExecutionScope)
{
	Fixture fixture;
	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().QueryAccount(L"profile-1", response));
	EXPECT_EQ(EControlSenpAccountState::Connected, response.AccountState());
	// This is exactly the number a read's owner has to carry, which is why the
	// editor has to be able to ask for it before it builds one.
	EXPECT_EQ(Owner().AccountGeneration(), response.AccountGeneration());
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(Scope(), IssueList()));
}

TEST(SenpGitHubToolExecutor, SeparatesAnUnadoptedProfileFromASignedOutOne)
{
	Fixture fixture;
	ControlSenpRpcResponse unadopted;
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().QueryAccount(L"profile-2", unadopted));
	// Both answers carry generation zero. Only the state distinguishes "nothing
	// has been adopted or checked" from "the account is signed out", so reporting
	// Disconnected here would announce a sign-out that never happened.
	EXPECT_EQ(0, unadopted.AccountGeneration());
	EXPECT_EQ(EControlSenpAccountState::Unknown, unadopted.AccountState());

	const auto connection = fixture.Profiles().Connection(L"profile-1");
	ASSERT_NE(nullptr, connection);
	connection->Disconnect();
	ControlSenpRpcResponse signedOut;
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().QueryAccount(L"profile-1", signedOut));
	EXPECT_EQ(0, signedOut.AccountGeneration());
	EXPECT_EQ(EControlSenpAccountState::Disconnected, signedOut.AccountState());
}

TEST(SenpGitHubToolExecutor, PublishesTheFailedProbeReasonWithoutAccountAuthority)
{
	CSenpToolGrants grants(std::make_shared<Authority>());
	Fixture fixture;
	for (const auto [failure, state] : {
		std::pair{ GhToolAvailability::NotInstalled, EControlSenpAccountState::ToolMissing },
		std::pair{ GhToolAvailability::UntrustedExecutable, EControlSenpAccountState::ToolUntrusted },
		std::pair{ GhToolAvailability::UnsupportedVersion, EControlSenpAccountState::ToolVersionTooOld },
		std::pair{ GhToolAvailability::ProbeFailed, EControlSenpAccountState::ToolProbeFailed },
		std::pair{ GhToolAvailability::TimedOut, EControlSenpAccountState::TimedOut } }) {
		auto tool = std::make_shared<ToolPlatform>(failure);
		auto platform = std::make_shared<CWindowsGhConnectionPlatform>(tool, L"C:/Sakura");
		auto lifecycle = std::make_shared<CGhConnectionLifecycle>(platform, grants, L"profile-1", L"C:/Profiles/gh");
		fixture.Profiles().SetLifecycle(lifecycle);
		auto attempt = lifecycle->Begin(L"github.com", std::nullopt);
		ASSERT_TRUE(attempt);
		const auto probe = CGhToolPolicy(tool, L"C:/Sakura").Probe(nullptr);
		ASSERT_EQ(failure, probe.Status());
		(void)lifecycle->Complete(std::move(*attempt), probe, nullptr);
		ControlSenpRpcResponse response;
		ASSERT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().QueryAccount(L"profile-1", response));
		EXPECT_EQ(0, response.AccountGeneration());
		EXPECT_EQ(state, response.AccountState());
	}
}

TEST(SenpGitHubToolExecutor, RefusesAReadBeforeAnAccountOrWorkspaceExists)
{
	Fixture fixture;
	const auto unadoptedOwner = Owner({ .accountGeneration = 0 });
	const SenpToolExecutionScope unadopted(7, 1234, L"profile-1", unadoptedOwner);
	EXPECT_EQ(EControlSenpRpcStatus::NotConnected,
		fixture.Executor().StartRead(unadopted, IssueList()));

	const SenpToolExecutionScope foreign(7, 1234, L"profile-2", Owner());
	EXPECT_EQ(EControlSenpRpcStatus::Unavailable, fixture.Executor().StartRead(foreign, IssueList()));

	fixture.Profiles().ClearRepository();
	EXPECT_EQ(EControlSenpRpcStatus::Unavailable, fixture.Executor().StartRead(Scope(), IssueList()));
}

TEST(SenpGitHubToolExecutor, RefusesAnOwnerWithoutAnArchiveDigest)
{
	Fixture fixture;
	const auto shortDigestOwner = Owner({ .packageDigest = L"sha256:ab" });
	const SenpToolExecutionScope scope(7, 1234, L"profile-1", shortDigestOwner);
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest, fixture.Executor().StartRead(scope, IssueList()));
}

TEST(SenpGitHubToolExecutor, ReportsAToolTerminalWithoutPublishingAResource)
{
	Fixture fixture;
	fixture.CredentialValue().Set("HTTP/2.0 404 Not Found\r\nContent-Type: application/json\r\n\r\n{}");
	const auto scope = Scope();
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Failed, completed->status);
	EXPECT_EQ(L"not-found", completed->message);
	EXPECT_TRUE(completed->data.empty());

	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::NotFound,
		fixture.Executor().ReadResource(scope, L"text:1:1", 0, 1024, response));
}

TEST(SenpGitHubToolExecutor, ReleasingAResourceEndsFurtherReads)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	const auto handle = ResourceHandle(*completed);
	ASSERT_FALSE(handle.empty());
	fixture.Executor().ReleaseResource(scope, handle);
	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::NotFound,
		fixture.Executor().ReadResource(scope, handle, 0, 1024, response));
	EXPECT_TRUE(response.ResourceBytes().empty());
}

TEST(SenpGitHubToolExecutor, AResourceBelongsToExactlyOneScope)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	const auto handle = ResourceHandle(*completed);
	ASSERT_FALSE(handle.empty());

	const SenpToolExecutionScope other(8, 1234, L"profile-1", Owner());
	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::Unauthorized,
		fixture.Executor().ReadResource(other, handle, 0, 1024, response));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(other));
}

TEST(SenpGitHubToolExecutor, CancellingTheConnectionDropsItsReadsAndResources)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	const auto handle = ResourceHandle(*completed);
	ASSERT_FALSE(handle.empty());

	fixture.Executor().CancelConnection(scope.SessionId(), scope.ClientProcessId());
	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::Unauthorized,
		fixture.Executor().ReadResource(scope, handle, 0, 1024, response));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));
	// Cancelling twice is not an error and must not resurrect the scope.
	fixture.Executor().CancelConnection(scope.SessionId(), scope.ClientProcessId());
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));
}

TEST(SenpGitHubToolExecutor, CancellingAConnectionLeavesAnotherConnectionIntact)
{
	Fixture fixture;
	// One connection can hold scopes of more than one owner identity: a
	// workspace-revision change reissues the owner, and the retired one's
	// scope stays until the connection ends.
	const auto scope = Scope();
	const auto olderOwner = Owner({ .workspaceRevision = 1 });
	const SenpToolExecutionScope retired(7, 1234, L"profile-1", olderOwner);
	const SenpToolExecutionScope other(8, 5678, L"profile-1", Owner());
	const auto first = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(first);
	const auto firstHandle = ResourceHandle(*first);
	ASSERT_FALSE(firstHandle.empty());
	ASSERT_TRUE(fixture.Fetch(retired, IssueList()));
	const auto second = fixture.Fetch(other, IssueList());
	ASSERT_TRUE(second);
	const auto otherHandle = ResourceHandle(*second);
	ASSERT_FALSE(otherHandle.empty());

	fixture.Executor().CancelConnection(scope.SessionId(), scope.ClientProcessId());

	// Every scope the connection owned is gone, the retired owner revision
	// included; the other connection's scope, reads and resources are intact.
	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::Unauthorized,
		fixture.Executor().ReadResource(scope, firstHandle, 0, 1024, response));
	EXPECT_EQ(EControlSenpRpcStatus::Unauthorized,
		fixture.Executor().ReadResource(retired, firstHandle, 0, 1024, response));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(other, otherHandle, 0, 64 * 1024, response));
	EXPECT_EQ("[{\"id\":1,\"title\":\"first\"}]", response.ResourceBytes());
	fixture.CredentialValue().SetStream(EBoundedProcessStatus::Succeeded, { "log bytes" });
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(other, JobLog()));
	ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	EXPECT_TRUE(fixture.Executor().TakeCompleted(other));
}

TEST(SenpGitHubToolExecutor, ReleasingAScopeDropsOnlyThatScopesWork)
{
	Fixture fixture;
	const auto scope = Scope();
	// A second owner on the same connection, and the same owner on another
	// connection: ReleaseScope must leave both intact.
	const auto older = Owner({ .workspaceRevision = 1 });
	const SenpToolExecutionScope sibling(7, 1234, L"profile-1", older);
	const SenpToolExecutionScope foreign(8, 5678, L"profile-1", Owner());

	const auto first = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(first);
	const auto handle = ResourceHandle(*first);
	ASSERT_FALSE(handle.empty());
	// A finished-but-undrained read leaves a pending completion behind: the
	// first drain produced one terminal and this second read's is still held.
	const SenpToolReadCommand pulls{ L"pulls:open", L"github", L"repositoryRead",
		{ { L"shape", L"pulls" } } };
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(scope, pulls));
	// A log job is queued (or already running) for the same scope when it ends.
	fixture.CredentialValue().SetStream(EBoundedProcessStatus::Succeeded, { "log bytes" });
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(scope, JobLog()));
	const auto keptSibling = fixture.Fetch(sibling, IssueList());
	ASSERT_TRUE(keptSibling);
	const auto keptForeign = fixture.Fetch(foreign, IssueList());
	ASSERT_TRUE(keptForeign);

	fixture.Executor().ReleaseScope(scope);
	ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));

	// Reads, pending completions, resources and log work of that scope are
	// gone, and the scope itself is erased rather than merely emptied.
	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::Unauthorized,
		fixture.Executor().ReadResource(scope, handle, 0, 1024, response));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));
	// Releasing it again is a no-op, not an error.
	fixture.Executor().ReleaseScope(scope);

	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(sibling, ResourceHandle(*keptSibling), 0, 64 * 1024, response));
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(foreign, ResourceHandle(*keptForeign), 0, 64 * 1024, response));
	// A new scope is admitted in the freed slot.
	const SenpToolExecutionScope replacement(9, 9999, L"profile-1", Owner());
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(replacement, IssueList()));
}

TEST(SenpGitHubToolExecutor, ReleasingAnUnknownScopeIsANoOp)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	const auto handle = ResourceHandle(*completed);
	ASSERT_FALSE(handle.empty());

	const SenpToolExecutionScope unknown(9, 9999, L"profile-1", Owner());
	fixture.Executor().ReleaseScope(unknown);

	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(scope, handle, 0, 64 * 1024, response));
	EXPECT_EQ("[{\"id\":1,\"title\":\"first\"}]", response.ResourceBytes());
}

TEST(SenpGitHubToolExecutor, ReclaimsAnIdleScopeBeforeRefusingANewOne)
{
	Fixture fixture;
	// A workspace-revision change reissues the owner identity, and a window
	// that keeps committing collects one scope state per revision. A scope
	// that holds nothing - no read, pending completion, resource or log - is
	// idle and must not count against the global scope cap.
	for (std::int64_t index = 0;
		index < static_cast<std::int64_t>(CSenpGitHubToolExecutor::MaximumScopes()); ++index) {
		const auto owner = Owner({ .workspaceRevision = 2 + index });
		const SenpToolExecutionScope scope(7, 1234, L"profile-1", owner);
		const auto completed = fixture.Fetch(scope, IssueList());
		ASSERT_TRUE(completed) << index;
		const auto handle = ResourceHandle(*completed);
		if (!handle.empty()) fixture.Executor().ReleaseResource(scope, handle);
		// The retired owner is gone, so the editor cancels its read; that is
		// what empties the last container a drained scope still holds.
		fixture.Executor().CancelRead(scope, IssueList().ReadId());
	}
	// The next owner identity still gets a scope: the cap bounds live scopes,
	// not how many identities a connection has ever seen.
	const auto owner = Owner({ .workspaceRevision = 2 + static_cast<std::int64_t>(CSenpGitHubToolExecutor::MaximumScopes()) });
	const SenpToolExecutionScope scope(7, 1234, L"profile-1", owner);
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(scope, IssueList()));
}

TEST(SenpGitHubToolExecutor, ActiveScopesStillBoundTheGlobalCap)
{
	Fixture fixture;
	// Each owner revision keeps a live read open, so none of these states is
	// idle: the cap must still refuse once every slot holds real work.
	for (std::int64_t index = 0;
		index < static_cast<std::int64_t>(CSenpGitHubToolExecutor::MaximumScopes()); ++index) {
		const auto owner = Owner({ .workspaceRevision = 2 + index });
		const SenpToolExecutionScope scope(7, 1234, L"profile-1", owner);
		const auto completed = fixture.Fetch(scope, IssueList());
		ASSERT_TRUE(completed) << index;
	}
	const auto owner = Owner({ .workspaceRevision = 2 + static_cast<std::int64_t>(CSenpGitHubToolExecutor::MaximumScopes()) });
	const SenpToolExecutionScope scope(7, 1234, L"profile-1", owner);
	EXPECT_EQ(EControlSenpRpcStatus::ResourceExhausted,
		fixture.Executor().StartRead(scope, IssueList()));
}

TEST(SenpGitHubToolExecutor, RepeatingAReadIdentityRefreshesInsteadOfSubscribingTwice)
{
	Fixture fixture;
	const auto scope = Scope();
	ASSERT_TRUE(fixture.Fetch(scope, IssueList()));
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(scope, IssueList()));
	ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	const auto refreshed = fixture.Executor().TakeCompleted(scope);
	ASSERT_TRUE(refreshed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, refreshed->status);
	EXPECT_NE(ResourceHandle(*refreshed), std::wstring());

	// The same identity may not be reused for a different resource.
	const SenpToolReadCommand different(IssueList().ReadId(), IssueList().ToolId(), IssueList().Operation(),
		{ { L"shape", L"pulls" } });
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest, fixture.Executor().StartRead(scope, different));
}

TEST(SenpGitHubToolExecutor, CancellingAReadStopsItsDelivery)
{
	Fixture fixture;
	const auto scope = Scope();
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(scope, IssueList()));
	fixture.Executor().CancelRead(scope, L"issues:open");
	ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));
}

TEST(SenpGitHubToolExecutor, RefusesAnUnusableResourceRead)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	const auto handle = ResourceHandle(*completed);
	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest,
		fixture.Executor().ReadResource(scope, handle, 0, 0, response));
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest,
		fixture.Executor().ReadResource(scope, handle, 0, 64 * 1024 + 1, response));
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest,
		fixture.Executor().ReadResource(scope, L"", 0, 1024, response));
}

TEST(SenpGitHubToolExecutor, RefusesAPageTooLargeForOneCompletion)
{
	Fixture fixture;
	const auto scope = Scope();
	// Under the fetch budget and over the completion budget. Delivering it short
	// would hand the extension a JSON body that ends mid-value, which parses as
	// a broken page rather than as the too-large one it is.
	const std::string body = "[\"" + std::string(CSenpGitHubToolExecutor::MaximumInlineBodyBytes() + 8 * 1024, 'x') + "\"]";
	fixture.CredentialValue().Set("HTTP/2.0 200 OK\r\nContent-Type: application/json\r\n\r\n" + body);
	const auto completed = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Failed, completed->status);
	EXPECT_EQ(L"page-too-large", completed->message);
	EXPECT_TRUE(completed->data.empty());
	// Nothing was published under it either, so no slot is spent on a page the
	// editor was never given a way to reach.
	EXPECT_TRUE(ResourceHandle(*completed).empty());
}

TEST(SenpGitHubToolExecutor, ARefreshReplacesThePageResourceItPublished)
{
	Fixture fixture;
	const auto scope = Scope();
	const auto first = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(first);
	const auto firstHandle = ResourceHandle(*first);
	ASSERT_FALSE(firstHandle.empty());

	// A subscription refreshes for as long as the view is open. One read owning
	// more than one resource at a time would spend the scope's whole allowance
	// on a single view that simply stayed open.
	std::wstring lastHandle = firstHandle;
	for (int refresh = 0; refresh < static_cast<int>(
		CSenpGitHubToolExecutor::MaximumResourcesPerScope()) + 4; ++refresh) {
		const auto refreshed = fixture.Fetch(scope, IssueList());
		ASSERT_TRUE(refreshed) << refresh;
		EXPECT_EQ(effect::CompletionStatus::Succeeded, refreshed->status) << refresh;
		lastHandle = ResourceHandle(*refreshed);
		ASSERT_FALSE(lastHandle.empty()) << refresh;
	}
	ControlSenpRpcResponse response;
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(scope, lastHandle, 0, 64 * 1024, response));
	// The replaced one is gone rather than merely unreferenced: what a refresh
	// published before is not what the view is showing now.
	EXPECT_EQ(EControlSenpRpcStatus::NotFound,
		fixture.Executor().ReadResource(scope, firstHandle, 0, 64 * 1024, response));
}

TEST(SenpGitHubToolExecutor, PublishesAPageWithoutAResourceWhenNoSlotIsLeft)
{
	Fixture fixture;
	const auto scope = Scope();
	// One view of one extension opens more concurrent reads than a scope has
	// resource slots. The resource is an extra, so running out of them cannot be
	// what stops the page from arriving.
	for (std::size_t index = 0; index < CSenpGitHubToolExecutor::MaximumResourcesPerScope(); ++index) {
		auto arguments = IssueList().Arguments();
		arguments.push_back({ L"page", std::to_wstring(index + 1) });
		const SenpToolReadCommand command(L"issues:" + std::to_wstring(index), IssueList().ToolId(),
			IssueList().Operation(), arguments);
		const auto completed = fixture.Fetch(scope, command);
		ASSERT_TRUE(completed) << index;
		ASSERT_EQ(effect::CompletionStatus::Succeeded, completed->status) << index;
		EXPECT_FALSE(ResourceHandle(*completed).empty()) << index;
	}
	auto beyondArguments = IssueList().Arguments();
	beyondArguments.push_back({ L"page", L"9" });
	const SenpToolReadCommand beyond(L"issues:beyond", IssueList().ToolId(), IssueList().Operation(),
		beyondArguments);
	const auto completed = fixture.Fetch(scope, beyond);
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, completed->status);
	EXPECT_TRUE(ResourceHandle(*completed).empty());
	EXPECT_NE(std::wstring::npos, completed->data.find(LR"(,"body":[{"id":1,"title":"first"}]})"));
}

TEST(SenpGitHubToolExecutor, TranslatesOnlyAJobIdIntoALogRequest)
{
	const GhSelectedRepository repository(L"repo-identity-1", L"origin", L"github.com", L"owner", L"repo");
	const auto log = BuildJobLogRequest(repository, { { L"id", L"77" } });
	ASSERT_TRUE(log);
	// The host, owner and repository come from what the control side resolved,
	// never from the editor, exactly as they do for a page.
	EXPECT_EQ(L"github.com", log->Hostname());
	EXPECT_EQ(L"owner", log->Owner());
	EXPECT_EQ(L"repo", log->Repository());
	EXPECT_EQ(77U, log->JobId());

	// A log is one endpoint, so there is no shape to choose and nothing else to
	// name. Anything but exactly one decimal job id is refused before the policy.
	EXPECT_FALSE(BuildJobLogRequest(repository, {}));
	EXPECT_FALSE(BuildJobLogRequest(repository, { { L"shape", L"job" }, { L"id", L"77" } }));
	EXPECT_FALSE(BuildJobLogRequest(repository, { { L"job", L"77" } }));
	EXPECT_FALSE(BuildJobLogRequest(repository, { { L"id", L"0" } }));
	EXPECT_FALSE(BuildJobLogRequest(repository, { { L"id", L"077" } }));
	EXPECT_FALSE(BuildJobLogRequest(repository, { { L"id", L"77/../secrets" } }));
	EXPECT_FALSE(BuildJobLogRequest(repository, { { L"id", L"" } }));
}

TEST(SenpGitHubToolExecutor, PublishesAJobLogAsAResourceOfItsOwnStore)
{
	Fixture fixture;
	const auto scope = Scope();
	fixture.CredentialValue().SetStream(EBoundedProcessStatus::Succeeded, { "line one\n", "line two\n" });
	const auto completed = fixture.Fetch(scope, JobLog());
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, completed->status);
	EXPECT_EQ(L"job:77:log", completed->readId);
	EXPECT_NE(std::wstring::npos, completed->data.find(LR"("log":true)"));
	EXPECT_NE(std::wstring::npos, completed->data.find(LR"("bytes":18)"));
	// The log itself never travels inside the completion, no more than a page
	// body does: the editor reads it back through the same grant.
	EXPECT_EQ(std::wstring::npos, completed->data.find(L"line one"));

	const auto handle = ResourceHandle(*completed);
	ASSERT_FALSE(handle.empty());
	ControlSenpRpcResponse response;
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(scope, handle, 0, 64 * 1024, response));
	EXPECT_EQ("line one\nline two\n", response.ResourceBytes());
	EXPECT_EQ(static_cast<std::uint8_t>(TextResourceState::Complete), response.ResourceState());
	EXPECT_EQ(static_cast<std::uint8_t>(TextResourceEnd::Complete), response.ResourceEnd());
	EXPECT_EQ(18U, response.ResourceLength());

	// The argv is the one the closed policy built. `gh` follows the short-lived
	// download redirect internally, so no URL is named here or anywhere else.
	const auto& arguments = fixture.CredentialValue().Arguments();
	ASSERT_FALSE(arguments.empty());
	EXPECT_EQ(L"api", arguments.front());
	EXPECT_EQ(L"repos/owner/repo/actions/jobs/77/logs", arguments.back());

	// A log owns the whole store it was written into, so releasing it is the
	// end of that store and not merely of a name inside a shared one.
	fixture.Executor().ReleaseResource(scope, handle);
	EXPECT_EQ(EControlSenpRpcStatus::NotFound,
		fixture.Executor().ReadResource(scope, handle, 0, 1024, response));
}

/*!
	@brief Production-path regression: retired owners must not exhaust the scope cap.

	Drives the same sequence the editor sends - IssueGrant, StartRead, PollRead,
	then the grant-free RetireOwner the seam's Retire command produces - through a
	real broker session over the real grant registry and this executor. Each
	retired owner keeps a Manual-cadence subscription and a page resource the
	guest never released, so its scope is never idle and the idle reclaim cannot
	help: without RetireOwner the 33rd distinct owner identity is refused
	ResourceExhausted. `MaximumScopes()` is 32.
*/
TEST(SenpGitHubToolExecutor, RetiringOwnersReleasesTheirScopesThroughTheBroker)
{
	Fixture fixture;
	auto registry = std::make_shared<CSenpToolGrants>(std::make_shared<Authority>());
	// The broker borrows the executor; the fixture owns it for the test's life.
	std::shared_ptr<platform::controlipc::ISenpToolExecutor> borrowed(&fixture.Executor(),
		[](platform::controlipc::ISenpToolExecutor*) {});
	platform::controlipc::CControlSenpBroker broker(registry, borrowed);
	const platform::controlipc::ControlIpcSessionContext connection{ 7, 1234 };
	auto session = broker.CreateSession(connection);
	ASSERT_NE(nullptr, session);

	std::uint64_t requestId = 1;
	const auto send = [&](platform::controlipc::ControlSenpRpcRequest& request) {
		auto payload = platform::controlipc::EncodeControlSenpRpcRequest(request);
		EXPECT_TRUE(payload.has_value());
		auto fields = platform::controlipc::EncodeControlIpcFields(
			{ { static_cast<std::uint16_t>(platform::controlipc::EControlIpcFieldTag::SenpPayload),
				payload.value_or(std::vector<std::uint8_t>{}) } });
		EXPECT_TRUE(fields.has_value());
		const platform::controlipc::ControlIpcFrame frame{
			{ platform::controlipc::kControlIpcMajorVersion,
				platform::controlipc::kControlIpcMinorVersion,
				platform::controlipc::EControlIpcKind::SenpRequest,
				platform::controlipc::EControlIpcFlags::Request, requestId++, 7 },
			fields.value_or(std::vector<std::uint8_t>{}) };
		const auto result = session->HandleFrame(connection, frame);
		if (result.ResponseFrames().size() != 1) return ControlSenpRpcResponse{};
		const auto outer = platform::controlipc::DecodeControlIpcFields(
			result.ResponseFrames().front().Payload());
		if (outer.Outcome() != platform::controlipc::EControlIpcFieldDecodeOutcome::Decoded
			|| outer.Fields().size() != 1) {
			return ControlSenpRpcResponse{};
		}
		return platform::controlipc::DecodeControlSenpRpcResponse(outer.Fields().front().Value())
			.value_or(ControlSenpRpcResponse{});
	};

	for (std::int64_t index = 0;
		index <= static_cast<std::int64_t>(CSenpGitHubToolExecutor::MaximumScopes()); ++index) {
		const auto owner = Owner({ .workspaceRevision = 2 + index });
		const auto wireOwner = platform::controlipc::FromContributionOwner(owner);

		ControlSenpRpcRequest issue;
		issue.SetOperation(platform::controlipc::EControlSenpRpcOperation::IssueGrant);
		issue.SetProfileId(L"profile-1");
		issue.SetOwner(wireOwner);
		issue.SetCapabilities(static_cast<std::uint32_t>(SenpToolCapability::GitHubRepositoryRead));
		const auto issued = send(issue);
		ASSERT_EQ(EControlSenpRpcStatus::Succeeded, issued.Status()) << index;

		ControlSenpRpcRequest read;
		read.SetOperation(platform::controlipc::EControlSenpRpcOperation::StartRead);
		read.SetProfileId(L"profile-1");
		read.SetOwner(wireOwner);
		read.SetGrantId(issued.GrantId());
		read.SetReadId(L"issues:" + std::to_wstring(index));
		read.SetToolId(L"github");
		read.SetToolOperation(L"repositoryRead");
		read.SetArguments({ { L"shape", L"issues" } });
		const auto started = send(read);
		ASSERT_EQ(EControlSenpRpcStatus::Succeeded, started.Status()) << index;
		ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds)) << index;

		// The completion is drained; its page resource stays held on purpose,
		// exactly as it does while the guest has not sent ReleaseResource.
		ControlSenpRpcRequest poll;
		poll.SetOperation(platform::controlipc::EControlSenpRpcOperation::PollRead);
		poll.SetProfileId(L"profile-1");
		poll.SetOwner(wireOwner);
		poll.SetGrantId(issued.GrantId());
		const auto drained = send(poll);
		ASSERT_TRUE(drained.HasCompletion()) << index;

		ControlSenpRpcRequest retire;
		retire.SetOperation(platform::controlipc::EControlSenpRpcOperation::RetireOwner);
		retire.SetProfileId(L"profile-1");
		retire.SetOwner(wireOwner);
		const auto retired = send(retire);
		EXPECT_EQ(EControlSenpRpcStatus::Succeeded, retired.Status()) << index;
	}
}

TEST(SenpGitHubToolExecutor, KeepsALogAndAPageApartWithinOneScope)
{
	Fixture fixture;
	const auto scope = Scope();
	fixture.CredentialValue().SetStream(EBoundedProcessStatus::Succeeded, { "log bytes" });
	const auto page = fixture.Fetch(scope, IssueList());
	ASSERT_TRUE(page);
	const auto log = fixture.Fetch(scope, JobLog());
	ASSERT_TRUE(log);
	const auto pageHandle = ResourceHandle(*page);
	const auto logHandle = ResourceHandle(*log);
	ASSERT_FALSE(pageHandle.empty());
	ASSERT_FALSE(logHandle.empty());

	// Two stores, so the handles are free to collide as strings. What routes a
	// read is which of the two the scope recorded the handle in.
	ControlSenpRpcResponse fromPage;
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(scope, pageHandle, 0, 64 * 1024, fromPage));
	EXPECT_EQ("[{\"id\":1,\"title\":\"first\"}]", fromPage.ResourceBytes());
	ControlSenpRpcResponse fromLog;
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(scope, logHandle, 0, 64 * 1024, fromLog));
	EXPECT_EQ("log bytes", fromLog.ResourceBytes());

	// A page read is a subscription and keeps its identity for as long as it is
	// held, so a log may not take one out from under it.
	const SenpToolReadCommand reused(L"issues:open", JobLog().ToolId(), JobLog().Operation(),
		JobLog().Arguments());
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest, fixture.Executor().StartRead(scope, reused));
	// A log is one download rather than a subscription: once answered its
	// identity is spent and a page may take it. The log itself is keyed by its
	// handle, so it outlives the identity and stays readable.
	const SenpToolReadCommand reusedPage(L"job:77:log", IssueList().ToolId(), IssueList().Operation(),
		IssueList().Arguments());
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(scope, reusedPage));
	ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	ControlSenpRpcResponse logAgain;
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(scope, logHandle, 0, 64 * 1024, logAgain));
	EXPECT_EQ("log bytes", logAgain.ResourceBytes());
}

TEST(SenpGitHubToolExecutor, ReportsAFailedJobLogWithoutPublishingAResource)
{
	Fixture fixture;
	const auto scope = Scope();
	fixture.CredentialValue().SetStream(EBoundedProcessStatus::Failed, {});
	const auto completed = fixture.Fetch(scope, JobLog());
	ASSERT_TRUE(completed);
	// A log that did not arrive is said to have failed and names no resource:
	// an empty resource the editor could open would read as an empty log.
	EXPECT_EQ(effect::CompletionStatus::Failed, completed->status);
	EXPECT_EQ(L"unavailable-or-not-found", completed->message);
	EXPECT_TRUE(completed->data.empty());
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));

	// The same identity is free again, because nothing was answered under it.
	fixture.CredentialValue().SetStream(EBoundedProcessStatus::Succeeded, { "second try" });
	const auto retried = fixture.Fetch(scope, JobLog());
	ASSERT_TRUE(retried);
	EXPECT_EQ(effect::CompletionStatus::Succeeded, retried->status);
}

TEST(SenpGitHubToolExecutor, CancellingAJobLogDropsItsResultAndItsStore)
{
	Fixture fixture;
	const auto scope = Scope();
	fixture.CredentialValue().SetStream(EBoundedProcessStatus::Succeeded, { "line one\n" });
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(scope, JobLog()));
	fixture.Executor().CancelRead(scope, L"job:77:log");
	ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	// Whether the worker had already claimed the job or not, forgetting the read
	// identity is what makes the result undeliverable.
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));

	// Cancelling a whole scope leaves nothing a later download could reach.
	ASSERT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(scope, JobLog()));
	fixture.Executor().CancelConnection(scope.SessionId(), scope.ClientProcessId());
	ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));
}

/*!
	@brief Revoking an account releases exactly the scopes of the old generation.

	Revocation by the connection lifecycle reaches the executor as a profile and
	the generation that is now current: every scope of that profile still built
	on a superseded generation - its reads, pending completions, resources and
	queued or running log jobs - is released, while the current generation and
	every other profile keep theirs.
*/
TEST(SenpGitHubToolExecutor, RevokeAccountDropsOnlyTheSupersededGenerationsWork)
{
	Fixture fixture;
	fixture.Profiles().AddProfile(L"profile-2");
	const auto ownerAt = [](const std::int64_t generation) {
		const auto owner = Owner({ .accountGeneration = generation });
		return owner;
	};
	const SenpToolExecutionScope first(7, 1234, L"profile-1", ownerAt(1));
	const SenpToolExecutionScope second(7, 1234, L"profile-1", ownerAt(2));
	const SenpToolExecutionScope other(7, 1234, L"profile-2", ownerAt(1));

	// A live read each, plus the page resource the first scope published.
	const auto firstPage = fixture.Fetch(first, IssueList());
	ASSERT_TRUE(firstPage);
	const auto firstHandle = ResourceHandle(*firstPage);
	ASSERT_FALSE(firstHandle.empty());
	const auto otherPage = fixture.Fetch(other, IssueList());
	ASSERT_TRUE(otherPage);
	const auto otherHandle = ResourceHandle(*otherPage);
	ASSERT_FALSE(otherHandle.empty());
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(second, IssueList()));
	// A queued log job on the generation about to be revoked.
	fixture.CredentialValue().SetStream(EBoundedProcessStatus::Succeeded, { "log bytes" });
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded, fixture.Executor().StartRead(first, JobLog()));

	fixture.Executor().RevokeAccount(L"profile-1", 2);

	ControlSenpRpcResponse response;
	// The generation-1 scope answers like a released scope: nothing is found
	// for it, and its queued log can never complete.
	EXPECT_EQ(EControlSenpRpcStatus::Unauthorized,
		fixture.Executor().ReadResource(first, firstHandle, 0, 1024, response));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(first));
	EXPECT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));

	// Generation 2 is untouched: its scope still exists and its read still
	// answers through the ordinary drain.
	EXPECT_EQ(EControlSenpRpcStatus::NotFound,
		fixture.Executor().ReadResource(second, firstHandle, 0, 1024, response));
	ASSERT_TRUE(fixture.Executor().TakeCompleted(second));
	// And so is the scope of the other profile.
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(other, otherHandle, 0, 64 * 1024, response));

	// Generation zero means no account is current: every scope of the profile
	// goes, whatever generation each was admitted under.
	fixture.Executor().RevokeAccount(L"profile-1", 0);
	EXPECT_EQ(EControlSenpRpcStatus::Unauthorized,
		fixture.Executor().ReadResource(second, firstHandle, 0, 1024, response));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(second));
	EXPECT_EQ(EControlSenpRpcStatus::Succeeded,
		fixture.Executor().ReadResource(other, otherHandle, 0, 64 * 1024, response));
}

TEST(SenpGitHubToolExecutor, StartsOnlyTheTwoOperationsThisToolNames)
{
	Fixture fixture;
	const auto scope = Scope();
	// The broker admits the closed set first. This object names it again because
	// it has to know which shape a read is; one it cannot name has no shape.
	const SenpToolReadCommand foreignTool(JobLog().ReadId(), L"shell", JobLog().Operation(),
		JobLog().Arguments());
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest, fixture.Executor().StartRead(scope, foreignTool));
	const SenpToolReadCommand foreignOperation(IssueList().ReadId(), IssueList().ToolId(),
		L"repositoryWrite", IssueList().Arguments());
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest,
		fixture.Executor().StartRead(scope, foreignOperation));
	const SenpToolReadCommand nameless(IssueList().ReadId(), IssueList().ToolId(), std::wstring(),
		IssueList().Arguments());
	EXPECT_EQ(EControlSenpRpcStatus::InvalidRequest, fixture.Executor().StartRead(scope, nameless));
	ASSERT_TRUE(fixture.Executor().WaitForIdle(kIdleTimeoutMilliseconds));
	EXPECT_FALSE(fixture.Executor().TakeCompleted(scope));
}

/*!
	@brief A page over the body's byte limit completes as too large, not invalid.

	The reader's strict parse refuses an over-limit 200 body before building
	any DOM, so the completion the guest sees names the real cause - the output
	limit - rather than a syntax error the page never had.
*/
TEST(SenpGitHubToolExecutor, AnOversizedPageCompletesAsOutputLimitExceeded)
{
	Fixture fixture;
	constexpr auto limit = kMaximumRepositoryPageBodyBytes;
	std::string body = "[";
	while (body.size() < limit + limit / 2) body += R"({"id":1,"title":"a"},)";
	body.back() = ']';
	fixture.CredentialValue().Set(
		"HTTP/2.0 200 OK\r\nContent-Type: application/json\r\n\r\n" + body);
	const auto completed = fixture.Fetch(Scope(), IssueList());
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Failed, completed->status);
	EXPECT_EQ(L"output-limit-exceeded", completed->message);
	EXPECT_FALSE(fixture.Executor().TakeCompleted(Scope()));
}

/*!
	@brief A page under the byte limit that breaks a parser bound is too large.

	A 600 KiB-class body can still exceed the parser's node bound. That is the
	page being more than this boundary can hold, not the page being malformed,
	so it completes with the same token an over-limit capture would.
*/
TEST(SenpGitHubToolExecutor, APageOverTheNodeLimitCompletesAsOutputLimitExceeded)
{
	Fixture fixture;
	std::string body = "[";
	for (std::size_t index = 0; index < 65540; ++index) body += "0,";
	body += "0]";
	ASSERT_LT(body.size(), kMaximumRepositoryPageBodyBytes);
	fixture.CredentialValue().Set(
		"HTTP/2.0 200 OK\r\nContent-Type: application/json\r\n\r\n" + body);
	const auto completed = fixture.Fetch(Scope(), IssueList());
	ASSERT_TRUE(completed);
	EXPECT_EQ(effect::CompletionStatus::Failed, completed->status);
	EXPECT_EQ(L"output-limit-exceeded", completed->message);
}
