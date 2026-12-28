/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "senp/github/GhToolPolicy.h"
#include "senp/github/GhRepositoryRead.h"
#include "platform/process/WindowsExecutableResolver.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>

namespace {
using namespace senp::github;
using platform::process::EBoundedProcessStatus;

constexpr wchar_t kEnvironmentSecret[] = L"SAKURA_GH_POLICY_AMBIENT_SECRET";

std::vector<std::uint8_t> Bytes(const std::string_view value)
{
	return { value.begin(), value.end() };
}

class FakePlatform final : public IGhToolPlatform {
public:
	void SetExecutable(std::optional<std::wstring> value) { m_executable = std::move(value); }
	void SetDiscoverySource(GhToolDiscovery value) noexcept { m_source = value; }
	void SetTrusted(bool value) noexcept { m_trusted = value; }
	void SetOutcome(GhProcessOutcome value) { m_outcome = std::move(value); }
	void SetThrowOnResolve(bool value) noexcept { m_throwOnResolve = value; }
	void SetThrowOnRun(bool value) noexcept { m_throwOnRun = value; }
	std::optional<GhToolResolution> ResolveExecutable() const override
	{
		if (m_throwOnResolve) throw std::runtime_error("resolver failure");
		if (!m_executable) return std::nullopt;
		return GhToolResolution{ *m_executable, m_source };
	}
	bool VerifyExecutableTrust(const std::wstring&) const override { return m_trusted; }
	GhProcessOutcome Run(const GhProcessInvocation& invocation, HANDLE) const override
	{
		if (m_throwOnRun) throw std::runtime_error("runner failure");
		m_invocations->push_back(invocation);
		return m_outcome;
	}
	[[nodiscard]] const std::vector<GhProcessInvocation>& Invocations() const noexcept { return *m_invocations; }
private:
	std::optional<std::wstring> m_executable{ L"C:\\Tools\\gh.exe" };
	GhToolDiscovery m_source{ GhToolDiscovery::SearchPath };
	bool m_trusted{ true };
	GhProcessOutcome m_outcome{ EBoundedProcessStatus::Succeeded, 0,
		Bytes("gh version 2.93.0 (2026-05-27)\nhttps://github.com/cli/cli/releases/tag/v2.93.0\n"), {} };
	std::shared_ptr<std::vector<GhProcessInvocation>> m_invocations{
		std::make_shared<std::vector<GhProcessInvocation>>() };
	bool m_throwOnResolve{}, m_throwOnRun{};
};

CGhToolPolicy Policy(const std::shared_ptr<FakePlatform>& platform)
{
	return { platform, L"C:\\Program Files\\Sakura Editor NEXT" };
}

GhRepositoryReadRequest Read(std::wstring owner = L"octo-org", std::wstring repository = L"octo-repo",
	std::vector<std::wstring> segments = { L"issues", L"42", L"comments" })
{
	return { L"github.com", std::move(owner), std::move(repository), std::move(segments) };
}

bool ContainsName(const std::vector<std::wstring>& values, const std::wstring_view expected)
{
	return std::ranges::any_of(values, [&](const auto& value) {
		return ::CompareStringOrdinal(value.data(), static_cast<int>(value.size()),
			expected.data(), static_cast<int>(expected.size()), TRUE) == CSTR_EQUAL;
	});
}

std::wstring CurrentExecutable()
{
	std::wstring path(32768, L'\0');
	const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	path.resize(length);
	return path;
}

std::wstring CurrentDirectory()
{
	std::wstring path(32768, L'\0');
	const DWORD length = ::GetCurrentDirectoryW(static_cast<DWORD>(path.size()), path.data());
	path.resize(length);
	return path;
}

platform::process::BoundedProcessRequest EnvironmentProbe()
{
	auto executable = std::filesystem::path(CurrentExecutable()).replace_filename(L"bounded-process-test-child.exe");
	platform::process::BoundedProcessRequest request(executable.wstring(), CurrentDirectory(), {
		L"--require-absent", kEnvironmentSecret, L"CLICOLOR_FORCE", L"GIT_DIR",
		L"GIT_CONFIG_COUNT", L"GIT_CONFIG_PARAMETERS" });
	request.SetTimeoutMilliseconds(3000);
	return request;
}

class ScopedAmbientVariables final {
public:
	void Set(const wchar_t* name, const wchar_t* value)
	{
		const DWORD size = ::GetEnvironmentVariableW(name, nullptr, 0);
		std::optional<std::wstring> previous;
		if (size) {
			previous.emplace(size, L'\0');
			const auto length = ::GetEnvironmentVariableW(name, previous->data(), size);
			ASSERT_LT(length, size);
			previous->resize(length);
		}
		else ASSERT_EQ(ERROR_ENVVAR_NOT_FOUND, ::GetLastError());
		m_original.emplace_back(name, std::move(previous));
		ASSERT_TRUE(::SetEnvironmentVariableW(name, value));
	}

	~ScopedAmbientVariables()
	{
		for (const auto& [name, value] : m_original) {
			EXPECT_TRUE(::SetEnvironmentVariableW(name, value ? value->c_str() : nullptr));
		}
	}
private:
	std::vector<std::pair<const wchar_t*, std::optional<std::wstring>>> m_original;
};

} // namespace

TEST(GhToolPolicyEnvironmentChild, ObservesTheSanitizedProcessEnvironment)
{
	// Negative control. The child must report a variable that crosses the
	// boundary even if none of the other policy names are set on this host.
	auto request = EnvironmentProbe();
	request.SetEnvironmentOverrides({ { kEnvironmentSecret, L"test-marker" } });
	const auto result = platform::process::RunBoundedProcess(request, nullptr);
	EXPECT_EQ(EBoundedProcessStatus::Failed, result.Status());
	EXPECT_EQ(9, result.ExitCode());
}

TEST(GhToolPolicy, ReportsMissingMalformedAndUnsupportedVersionsExplicitly)
{
	auto platform = std::make_shared<FakePlatform>();
	auto policy = Policy(platform);
	platform->SetExecutable(std::nullopt);
	EXPECT_EQ(GhToolAvailability::NotInstalled, policy.Probe(nullptr).Status());

	platform->SetExecutable(L"gh.exe");
	EXPECT_EQ(GhToolAvailability::InvalidConfiguration, policy.Probe(nullptr).Status());
	platform->SetExecutable(L"C:\\Tools\\gh.exe");
	platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0, Bytes("gh version unknown\n"), {} });
	EXPECT_EQ(GhToolAvailability::ProbeFailed, policy.Probe(nullptr).Status());
	platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0, Bytes("gh version 2.93.0 altered\n"), {} });
	EXPECT_EQ(GhToolAvailability::ProbeFailed, policy.Probe(nullptr).Status());
	platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0, Bytes("gh version 2.92.1 (old)\n"), {} });
	const auto unsupported = policy.Probe(nullptr);
	ASSERT_EQ(GhToolAvailability::UnsupportedVersion, unsupported.Status());
	ASSERT_TRUE(unsupported.Version());
	EXPECT_EQ(92U, unsupported.Version()->Minor());
	platform->SetThrowOnResolve(true);
	EXPECT_EQ(GhToolAvailability::ProbeFailed, policy.Probe(nullptr).Status());
}

TEST(GhToolPolicy, AcceptsTheMinimumCliVersion)
{
	auto platform = std::make_shared<FakePlatform>();
	const auto probe = Policy(platform).Probe(nullptr);
	ASSERT_EQ(GhToolAvailability::Available, probe.Status());
	ASSERT_TRUE(probe.Version());
	EXPECT_EQ(2U, probe.Version()->Major());
	EXPECT_EQ(93U, probe.Version()->Minor());
	EXPECT_EQ(0U, probe.Version()->Patch());
	ASSERT_EQ(1U, platform->Invocations().size());
	EXPECT_EQ(std::vector<std::wstring>{ L"--version" }, platform->Invocations()[0].Arguments());
}

TEST(GhToolPolicy, ComparesVersionNumbersAgainstTheInclusiveMinimum)
{
	auto platform = std::make_shared<FakePlatform>();
	const auto policy = Policy(platform);
	platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0,
		Bytes("gh version 2.103.3 (2026-10-26)\nhttps://github.com/cli/cli/releases/tag/v2.103.3\n"), {} });
	const auto probe = policy.Probe(nullptr);
	ASSERT_EQ(GhToolAvailability::Available, probe.Status());
	ASSERT_TRUE(probe.Version());
	EXPECT_EQ(103U, probe.Version()->Minor());
	EXPECT_EQ(3U, probe.Version()->Patch());
	for (const auto version : { "2.93.1", "2.94.0", "2.103.4", "3.0.0", "10.0.0" }) {
		SCOPED_TRACE(version);
		platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0,
			Bytes(std::string("gh version ") + version + " (newer)\n"), {} });
		EXPECT_EQ(GhToolAvailability::Available, policy.Probe(nullptr).Status());
	}
	for (const auto version : { "1.999.999", "2.9.99", "2.92.999" }) {
		SCOPED_TRACE(version);
		platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0,
			Bytes(std::string("gh version ") + version + " (older)\n"), {} });
		EXPECT_EQ(GhToolAvailability::UnsupportedVersion, policy.Probe(nullptr).Status());
	}
}

TEST(GhToolPolicy, RejectsAnExecutableThatFailsPublisherVerificationWithoutInvokingIt)
{
	auto platform = std::make_shared<FakePlatform>();
	auto policy = Policy(platform);
	platform->SetTrusted(false);
	const auto probe = policy.Probe(nullptr);
	EXPECT_EQ(GhToolAvailability::UntrustedExecutable, probe.Status());
	EXPECT_EQ(L"C:\\Tools\\gh.exe", probe.ExecutablePath());
	EXPECT_TRUE(platform->Invocations().empty())
		<< L"an untrusted binary must not receive even the version probe";
	EXPECT_EQ(GhRepositoryReadStatus::ToolUnavailable,
		policy.ReadRepository(probe, Read(), nullptr).Status());
	EXPECT_TRUE(platform->Invocations().empty())
		<< L"an untrusted binary must not receive a token-bearing invocation";
}

TEST(GhToolPolicy, ReportsWhichDiscoverySourceResolvedTheExecutable)
{
	auto platform = std::make_shared<FakePlatform>();
	auto policy = Policy(platform);
	EXPECT_EQ(GhToolDiscovery::SearchPath, policy.Probe(nullptr).Source());
	platform->SetDiscoverySource(GhToolDiscovery::ProgramFiles);
	const auto probe = policy.Probe(nullptr);
	ASSERT_EQ(GhToolAvailability::Available, probe.Status());
	EXPECT_EQ(GhToolDiscovery::ProgramFiles, probe.Source());
}

TEST(GhToolPolicy, PrefersTheProgramFilesInstallOverPathResolution)
{
	const std::wstring installed = L"C:\\Program Files\\GitHub CLI\\gh.exe";
	if (::GetFileAttributesW(installed.c_str()) == INVALID_FILE_ATTRIBUTES) {
		GTEST_SKIP() << "requires the vendor GitHub CLI install under Program Files";
	}
	// PATH holds only a directory with its own gh.exe. The vendor install must
	// still win, so a PATH entry cannot shadow it.
	struct ShadowPath final {
		ShadowPath()
		{
			const DWORD required = ::GetEnvironmentVariableW(L"PATH", nullptr, 0);
			if (required != 0) {
				std::wstring value(required, L'\0');
				value.resize(::GetEnvironmentVariableW(L"PATH", value.data(), required));
				original = std::move(value);
			}
			directory = std::filesystem::temp_directory_path()
				/ (L"sakura-gh-shadow-" + std::to_wstring(::GetCurrentProcessId()));
			std::filesystem::create_directories(directory);
			std::ofstream(directory / L"gh.exe", std::ios::binary) << "not gh";
			::SetEnvironmentVariableW(L"PATH", directory.c_str());
		}
		~ShadowPath()
		{
			::SetEnvironmentVariableW(L"PATH", original ? original->c_str() : nullptr);
			std::error_code ignored;
			std::filesystem::remove_all(directory, ignored);
		}
	private:
		std::optional<std::wstring> original;
		std::filesystem::path directory;
	} shadow;

	const auto fromPath = platform::ResolveWindowsExecutable(L"gh.exe");
	ASSERT_TRUE(fromPath) << "the shadow copy must be resolvable through PATH, or this test proves nothing";
	const auto resolution = CWindowsGhToolPlatform().ResolveExecutable();
	ASSERT_TRUE(resolution);
	EXPECT_EQ(GhToolDiscovery::ProgramFiles, resolution->Source());
	EXPECT_NE(*fromPath, resolution->ExecutablePath());
	const std::wstring_view suffix = L"\\GitHub CLI\\gh.exe";
	const auto& path = resolution->ExecutablePath();
	ASSERT_GE(path.size(), suffix.size());
	EXPECT_EQ(CSTR_EQUAL, ::CompareStringOrdinal(path.data() + path.size() - suffix.size(),
		static_cast<int>(suffix.size()), suffix.data(), static_cast<int>(suffix.size()), TRUE));
}

TEST(GhToolPolicy, VerifiesTheRealCliSignatureAndRejectsUnsignedAndWrongPublisherBinaries)
{
	const CWindowsGhToolPlatform platform;
	if (::GetFileAttributesW(L"C:\\Program Files\\GitHub CLI\\gh.exe") == INVALID_FILE_ATTRIBUTES) {
		GTEST_SKIP() << "requires the vendor GitHub CLI install under Program Files";
	}
	EXPECT_TRUE(platform.VerifyExecutableTrust(L"C:\\Program Files\\GitHub CLI\\gh.exe"));
	EXPECT_FALSE(platform.VerifyExecutableTrust(CurrentExecutable()))
		<< L"a self-built unsigned binary must never receive a token";
	const wchar_t* const signedByOther = L"C:\\Program Files\\Git\\mingw64\\bin\\git.exe";
	if (::GetFileAttributesW(signedByOther) != INVALID_FILE_ATTRIBUTES) {
		EXPECT_FALSE(platform.VerifyExecutableTrust(signedByOther))
			<< L"a valid non-GitHub signature is not the GitHub publisher";
	}
}

TEST(GhToolPolicy, BuildsOneFixedRestGetWithoutShellOrAmbientGithubSelectors)
{
	auto platform = std::make_shared<FakePlatform>();
	auto policy = Policy(platform);
	const auto probe = policy.Probe(nullptr);
	platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0, Bytes("HTTP/2.0 200 OK\r\n\r\n{}"), {} });
	const auto result = policy.ReadRepository(probe, Read(), nullptr);
	ASSERT_EQ(GhRepositoryReadStatus::Succeeded, result.Status());
	ASSERT_EQ(2U, platform->Invocations().size());
	const auto& invocation = platform->Invocations()[1];
	EXPECT_EQ(L"C:\\Tools\\gh.exe", invocation.ExecutablePath());
	EXPECT_EQ(L"C:\\Program Files\\Sakura Editor NEXT", invocation.WorkingDirectory());
	EXPECT_EQ((std::vector<std::wstring>{ L"api", L"--hostname", L"github.com", L"--method", L"GET",
		L"--include", L"--header", L"X-GitHub-Api-Version: 2022-11-28",
		L"repos/octo-org/octo-repo/issues/42/comments" }), invocation.Arguments());
	for (const auto name : { L"GH_TOKEN", L"GITHUB_TOKEN", L"GH_ENTERPRISE_TOKEN", L"GITHUB_ENTERPRISE_TOKEN",
		L"GH_HOST", L"GH_REPO", L"GH_DEBUG", L"DEBUG", L"GH_PAGER", L"PAGER", L"GH_BROWSER", L"BROWSER",
		L"GH_FORCE_TTY", L"GH_HTTP_UNIX_SOCKET", L"GH_CONFIG_DIR", L"GH_EDITOR", L"GIT_EDITOR", L"VISUAL", L"EDITOR",
		L"CLICOLOR_FORCE", L"CLICOLOR", L"NO_COLOR", L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_CONFIG",
		L"GIT_CONFIG_GLOBAL", L"GIT_CONFIG_SYSTEM", L"GIT_CONFIG_NOSYSTEM", L"GIT_CONFIG_COUNT",
		L"GIT_CONFIG_PARAMETERS" }) {
		EXPECT_TRUE(ContainsName(invocation.EnvironmentRemovals(), name)) << testing::PrintToString(name);
	}
	EXPECT_EQ((std::vector<std::pair<std::wstring, std::wstring>>{
		{ L"GH_PROMPT_DISABLED", L"1" }, { L"GH_NO_UPDATE_NOTIFIER", L"1" },
		{ L"GH_SPINNER_DISABLED", L"1" } }),
		invocation.EnvironmentOverrides());
	EXPECT_EQ(30000U, invocation.TimeoutMilliseconds());
	// The policy read captures the same `gh api --include` envelope as the
	// credential path, so it shares the page-body-plus-64KiB-header bound.
	EXPECT_EQ(kMaximumRepositoryPageBodyBytes + 64U * 1024U,
		invocation.MaximumOutputBytes());
	EXPECT_EQ(64U * 1024U, invocation.MaximumErrorBytes());
}

TEST(GhToolPolicy, RejectsEveryRouteThatCouldSelectFlagsShellOrAnotherRepository)
{
	auto platform = std::make_shared<FakePlatform>();
	auto policy = Policy(platform);
	const auto probe = policy.Probe(nullptr);
	const auto before = platform->Invocations().size();
	const std::vector<GhRepositoryReadRequest> invalid{
		{ L"github.com --verbose", L"owner", L"repo", { L"issues" } },
		{ L"github.com", L"owner/other", L"repo", { L"issues" } },
		{ L"github.com", L"owner", L"repo/other", { L"issues" } },
		{ L"github.com", L"owner", L"repo", { L"..", L"actions" } },
		{ L"github.com", L"owner", L"repo", { L"@payload" } },
		{ L"github.com", L"owner", L"repo", { L"issues?state=all" } },
		{ L"github.com", L"owner", L"repo", {} },
	};
	for (const auto& request : invalid) {
		EXPECT_EQ(GhRepositoryReadStatus::InvalidRequest,
			policy.ReadRepository(probe, request, nullptr).Status());
	}
	EXPECT_EQ(before, platform->Invocations().size());
}

TEST(GhToolPolicy, RequiresAnAvailableProbeAndPreservesEveryProcessTerminal)
{
	auto platform = std::make_shared<FakePlatform>();
	auto policy = Policy(platform);
	platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0, Bytes("gh version 2.92.9 (old)\n"), {} });
	const auto unsupported = policy.Probe(nullptr);
	EXPECT_EQ(GhRepositoryReadStatus::UnsupportedVersion,
		policy.ReadRepository(unsupported, Read(), nullptr).Status());

	platform->SetOutcome({ EBoundedProcessStatus::Succeeded, 0, Bytes("gh version 3.0.0 (supported)\n"), {} });
	const auto supported = policy.Probe(nullptr);
	platform->SetThrowOnRun(true);
	EXPECT_EQ(GhRepositoryReadStatus::LaunchFailed,
		policy.ReadRepository(supported, Read(), nullptr).Status());
	platform->SetThrowOnRun(false);
	for (const auto [processStatus, expected] : {
		std::pair{ EBoundedProcessStatus::Failed, GhRepositoryReadStatus::Failed },
		std::pair{ EBoundedProcessStatus::LaunchFailed, GhRepositoryReadStatus::LaunchFailed },
		std::pair{ EBoundedProcessStatus::TimedOut, GhRepositoryReadStatus::TimedOut },
		std::pair{ EBoundedProcessStatus::Cancelled, GhRepositoryReadStatus::Cancelled },
		std::pair{ EBoundedProcessStatus::OutputLimitExceeded, GhRepositoryReadStatus::OutputLimitExceeded },
	}) {
		platform->SetOutcome({ processStatus, 7, {}, Bytes("terminal") });
		const auto result = policy.ReadRepository(supported, Read(), nullptr);
		EXPECT_EQ(expected, result.Status());
		EXPECT_EQ(7, result.ExitCode());
		EXPECT_EQ(Bytes("terminal"), result.StandardError());
	}
}

TEST(GhToolPolicy, BoundedRunnerRemovesAmbientNamesCaseInsensitively)
{
	ScopedAmbientVariables ambient;
	ASSERT_NO_FATAL_FAILURE(ambient.Set(kEnvironmentSecret, L"must-not-cross-boundary"));
	ASSERT_NO_FATAL_FAILURE(ambient.Set(L"CLICOLOR_FORCE", L"1"));
	ASSERT_NO_FATAL_FAILURE(ambient.Set(L"GIT_DIR", L"C:\\elsewhere"));
	ASSERT_NO_FATAL_FAILURE(ambient.Set(L"GIT_CONFIG_COUNT", L"1"));
	ASSERT_NO_FATAL_FAILURE(ambient.Set(L"GIT_CONFIG_PARAMETERS", L"'gh.some=x'"));
	auto request = EnvironmentProbe();
	auto removals = GhAmbientEnvironmentRemovals();
	removals.push_back(L"sakura_gh_policy_ambient_secret");
	request.SetEnvironmentRemovals(std::move(removals));
	const auto result = platform::process::RunBoundedProcess(request, nullptr);
	EXPECT_EQ(EBoundedProcessStatus::Succeeded, result.Status());
	EXPECT_EQ(0, result.ExitCode());
}
