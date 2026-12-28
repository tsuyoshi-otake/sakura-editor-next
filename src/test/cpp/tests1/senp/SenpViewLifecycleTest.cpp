/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include <algorithm>
#include <iterator>
#include <gtest/gtest.h>
#include "workbench/layout/WorkbenchContributionRegistry.h"
#include "workbench/layout/WorkbenchIds.h"
#include "senp/SenpContributionOwners.h"
#include <array>
#include <deque>
#include <stdexcept>

namespace {
using namespace workbench::layout;
using Status = EWorkbenchContributionChangeStatus;

WorkbenchViewContainerDescriptor Container(std::string id = "github.issues")
{
	return { .id = std::move(id), .title = "GitHub", .location = EViewContainerLocation::Sidebar,
		.icon = "github", .supportedLocations = { EViewContainerLocation::Sidebar, EViewContainerLocation::AuxiliaryBar } };
}
WorkbenchViewDescriptor View(std::string id = "github.issues.open", std::string container = "github.issues")
{
	return { .id = std::move(id), .containerId = std::move(container), .title = "Open Issues", .provider = "senp.tree" };
}
PrepareWorkbenchContributionsResult Prepare(WorkbenchContributionRegistry& registry,
	std::uint64_t generation, std::uint64_t previous = 0)
{
	return registry.PrepareOwnerReplacement({ "test.github", generation }, previous,
		std::array{ Container() }, std::array{ View() });
}
void ExpectUnchanged(const WorkbenchContributionSnapshot& expected, const WorkbenchContributionSnapshot& actual)
{
	EXPECT_EQ(expected.Revision(), actual.Revision());
	EXPECT_EQ(expected.Owners(), actual.Owners());
	ASSERT_EQ(expected.ViewContainers().size(), actual.ViewContainers().size());
	ASSERT_EQ(expected.Views().size(), actual.Views().size());
	for (std::size_t i = 0; i < expected.ViewContainers().size(); ++i) {
		EXPECT_EQ(expected.ViewContainers()[i].Descriptor(), actual.ViewContainers()[i].Descriptor());
		EXPECT_EQ(expected.ViewContainers()[i].Owner(), actual.ViewContainers()[i].Owner());
	}
	for (std::size_t i = 0; i < expected.Views().size(); ++i) {
		EXPECT_EQ(expected.Views()[i].Descriptor(), actual.Views()[i].Descriptor());
		EXPECT_EQ(expected.Views()[i].Owner(), actual.Views()[i].Owner());
	}
}

TEST(SenpViewLifecycle, CandidateOwnershipTransfersOnceAndMatchesTheExactGeneration)
{
	WorkbenchContributionRegistry registry;
	auto prepared = Prepare(registry, 1);
	const auto* candidate = prepared.Change();
	ASSERT_NE(nullptr, candidate);
	auto accepted = std::move(prepared).TakeChange();
	EXPECT_EQ(candidate, accepted.get());
	EXPECT_EQ(nullptr, prepared.Change());
	EXPECT_FALSE(std::move(prepared).TakeChange());
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(accepted)));
	EXPECT_TRUE(registry.IsOwnerCurrent({ "test.github", 1 }));
	EXPECT_FALSE(registry.IsOwnerCurrent({ "test.github", 2 }));
	EXPECT_FALSE(registry.IsOwnerCurrent({ "other", 1 }));
	EXPECT_FALSE(registry.IsOwnerCurrent({}));
}

TEST(SenpViewLifecycle, PreparedCatalogIsInvisibleAndAbandonedUpdatePreservesOwner)
{
	WorkbenchContributionRegistry registry;
	const auto before = registry.Snapshot();
	auto prepared = Prepare(registry, 1);
	ASSERT_EQ(Status::Prepared, prepared.status);
	ExpectUnchanged(before, registry.Snapshot());
	EXPECT_EQ(before.Views().size() + 1, prepared.Change()->Snapshot().Views().size());
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(prepared).TakeChange()));
	const auto active = registry.Snapshot();
	{ auto abandoned = Prepare(registry, 2, 1); ASSERT_EQ(Status::Prepared, abandoned.status); }
	ExpectUnchanged(active, registry.Snapshot());
	EXPECT_TRUE(registry.IsOwnerCurrent({ "test.github", 1 }));
	EXPECT_FALSE(registry.IsOwnerCurrent({ "test.github", 2 }));
}

TEST(SenpViewLifecycle, InvalidOrCollidingBatchNeverPublishesAPartialOwner)
{
	WorkbenchContributionRegistry registry;
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(Prepare(registry, 1)).TakeChange()));
	const auto before = registry.Snapshot();
	const auto check = [&](auto containers, auto views) {
		auto result = registry.PrepareOwnerReplacement({ "test.github", 2 }, 1, containers, views);
		EXPECT_EQ(Status::Invalid, result.status);
		EXPECT_FALSE(result.Change());
		ExpectUnchanged(before, registry.Snapshot());
	};
	check(std::array{ Container(), Container() }, std::array{ View() });
	check(std::array{ Container() }, std::array{ View(), View() });
	check(std::array{ Container() }, std::array{ View("missing", "missing.container") });
	check(std::array{ Container(std::string(ids::viewContainer::SourceControl)) }, std::array{ View() });
	check(std::array{ Container() }, std::array{ View(std::string(ids::view::SourceControl)) });
}

TEST(SenpViewLifecycle, CommitFencesGenerationRevisionAndRegistryIdentity)
{
	WorkbenchContributionRegistry registry;
	WorkbenchContributionRegistry unrelated;
	auto foreign = Prepare(registry, 1);
	EXPECT_EQ(Status::Invalid, unrelated.Commit(std::move(foreign).TakeChange()));
	auto first = Prepare(registry, 1);
	auto stale = Prepare(registry, 2);
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(first).TakeChange()));
	EXPECT_EQ(Status::Conflict, registry.Commit(std::move(stale).TakeChange()));
	EXPECT_EQ(Status::Conflict, Prepare(registry, 2).status);
	EXPECT_EQ(Status::Conflict, Prepare(registry, 1, 1).status);
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(Prepare(registry, 2, 1)).TakeChange()));
	EXPECT_FALSE(registry.IsOwnerCurrent({ "test.github", 1 }));
	EXPECT_TRUE(registry.IsOwnerCurrent({ "test.github", 2 }));
	EXPECT_EQ(Status::Conflict, registry.PrepareOwnerDisposal({ "test.github", 1 }).status);
}

TEST(SenpViewLifecycle, PreparedAndImmediateDisposalCannotRevokeANewerGeneration)
{
	WorkbenchContributionRegistry registry;
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(Prepare(registry, 1)).TakeChange()));
	const WorkbenchContributionOwner old{ "test.github", 1 };
	auto prepared = registry.PrepareOwnerDisposal(old);
	ASSERT_EQ(Status::Prepared, prepared.status);
	ASSERT_TRUE(prepared.Change());
	EXPECT_TRUE(registry.CanCommit(*prepared.Change()));
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(Prepare(registry, 2, 1)).TakeChange()));
	const auto current = registry.Snapshot();
	EXPECT_FALSE(registry.CanCommit(*prepared.Change()));
	EXPECT_EQ(Status::Conflict, registry.Commit(std::move(prepared).TakeChange()));
	EXPECT_EQ(Status::Conflict, registry.DisposeOwner(old));
	ExpectUnchanged(current, registry.Snapshot());
	EXPECT_TRUE(WorkbenchContributionRegistry::IsValidContributionSnapshot(current));
	EXPECT_EQ(Status::Committed, registry.DisposeOwner({ "test.github", 2 }));
	EXPECT_TRUE(WorkbenchContributionRegistry::IsValidContributionSnapshot(registry.Snapshot()));
	EXPECT_EQ(3U, registry.NextOwnerGeneration());
}

TEST(SenpViewLifecycle, DisposalKeepsBuiltinsOtherOwnersAndRejectsResurrection)
{
	WorkbenchContributionRegistry registry;
	const auto builtins = registry.Snapshot();
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(Prepare(registry, 1)).TakeChange()));
	auto second = registry.PrepareOwnerReplacement({ "test.actions", 2 }, 0,
		std::array{ Container("github.actions") }, std::array{ View("github.runs", "github.actions") });
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(second).TakeChange()));
	auto disposal = registry.PrepareOwnerDisposal({ "test.github", 1 });
	ASSERT_EQ(Status::Prepared, disposal.status);
	EXPECT_TRUE(registry.IsOwnerCurrent({ "test.github", 1 }));
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(disposal).TakeChange()));
	EXPECT_FALSE(registry.IsOwnerCurrent({ "test.github", 1 }));
	EXPECT_TRUE(registry.IsOwnerCurrent({ "test.actions", 2 }));
	EXPECT_EQ(builtins.Parts().size(), registry.Snapshot().Parts().size());
	EXPECT_EQ(builtins.Views().size() + 1, registry.Snapshot().Views().size());
	EXPECT_EQ(Status::Conflict, Prepare(registry, 1).status);
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(Prepare(registry, 3)).TakeChange()));
	EXPECT_TRUE(registry.IsOwnerCurrent({ "test.github", 3 }));
}

TEST(SenpViewLifecycle, ExtensionsMayUseBuiltinContainersButNeverBorrowAnotherOwner)
{
	WorkbenchContributionRegistry registry;
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(Prepare(registry, 1)).TakeChange()));
	auto borrowed = registry.PrepareOwnerReplacement({ "test.actions", 2 }, 0, {}, std::array{ View("github.runs") });
	EXPECT_EQ(Status::Unsupported, borrowed.status);
	auto supported = registry.PrepareOwnerReplacement({ "test.actions", 2 }, 0, {},
		std::array{ View("github.runs", std::string(ids::viewContainer::Explorer)) });
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(supported).TakeChange()));
	const auto snapshot = registry.Snapshot();
	auto invalidViews = snapshot.Views();
	ASSERT_FALSE(invalidViews.empty());
	invalidViews.back() = RegisteredWorkbenchView{ invalidViews.back().Descriptor(), { "missing.owner", 99 } };
	EXPECT_FALSE(WorkbenchContributionRegistry::IsValidContributionSnapshot({
		snapshot.Revision(), snapshot.Parts(), snapshot.ViewContainers(), std::move(invalidViews), snapshot.Owners() }));
}

TEST(SenpViewLifecycle, BoundsFailBeforePublicationAndDisposalReleasesActiveCapacity)
{
	WorkbenchContributionRegistry registry;
	std::vector<WorkbenchViewDescriptor> excessive(65, View());
	EXPECT_EQ(Status::Invalid, registry.PrepareOwnerReplacement({ "large", 1 }, 0, {}, excessive).status);
	EXPECT_EQ(Status::Invalid, Prepare(registry, 0).status);
	EXPECT_EQ(Status::Invalid, Prepare(registry, UINT64_MAX).status);
	for (std::uint64_t i = 1; i <= 64; ++i) {
		auto ready = registry.PrepareOwnerReplacement({ "owner." + std::to_string(i), i }, 0, {}, {});
		ASSERT_EQ(Status::Prepared, ready.status);
		ASSERT_EQ(Status::Committed, registry.Commit(std::move(ready).TakeChange()));
	}
	EXPECT_EQ(Status::Exhausted, registry.PrepareOwnerReplacement({ "extra", 65 }, 0, {}, {}).status);
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(registry.PrepareOwnerDisposal({ "owner.1", 1 })).TakeChange()));
	ASSERT_EQ(Status::Committed, registry.Commit(std::move(registry.PrepareOwnerReplacement({ "extra", 65 }, 0, {}, {})).TakeChange()));
}

using namespace senp;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

class RuntimeProbe final {
	friend class ManualRuntime;
	const EffectRuntimeLaunch launch;
	std::deque<InvocationResult> results;
public:
	explicit RuntimeProbe(EffectRuntimeLaunch value) : launch(std::move(value)) {}
	void QueueLate(InvocationResult value) { results.push_back(std::move(value)); }
	InvocationResult& LatestResult() { return results.back(); }
	EffectRuntimeSnapshot state{};
	bool submitThrows{}, cancelThrows{}, drainThrows{};
	int starts{}, stops{}, joins{};
	bool startThrows{}, joinThrows{}, autoActivate{ true }, exitOnStop{ true }, physicalExit{ true };
	std::function<void()> onStop, onJoin;
};

class ManualRuntime final : public ISenpEffectRuntime {
public:
	explicit ManualRuntime(std::shared_ptr<RuntimeProbe> value) : p(std::move(value)) {}
	InvocationAdmission Start() override
	{
		++p->starts;
		if (p->startThrows) throw std::runtime_error("launch failure");
		p->state.phase = p->autoActivate ? RuntimePhase::Active : RuntimePhase::Activating;
		auto context = p->launch.context;
		context.operationId = L"activation";
		if (p->autoActivate) p->results.push_back({ context, true, InvocationStatus::EffectsReady });
		return { AdmissionStatus::Accepted, context.operationId };
	}
	InvocationAdmission Submit(effect::OperationContext context, effect::Event, CSenpRuntimeSession::Time) override
	{
		if (p->submitThrows) throw std::runtime_error("submit failed");
		context.operationId = L"request";
		p->results.push_back({ context, false, InvocationStatus::EffectsReady });
		return { AdmissionStatus::Accepted, context.operationId };
	}
	bool Cancel(std::wstring_view) override {
		if (p->cancelThrows) throw std::runtime_error("cancel failed");
		return true;
	}
	void Stop(effect::StopReason) override
	{
		++p->stops;
		if (p->onStop) p->onStop();
		p->state.phase = p->exitOnStop ? RuntimePhase::Stopped : RuntimePhase::Stopping;
		p->state.workerExited = p->exitOnStop;
		p->state.processExitConfirmed = p->exitOnStop && p->physicalExit;
	}
	void Join() override
	{
		++p->joins;
		if (p->joinThrows) throw std::runtime_error("join failure");
		if (p->onJoin) p->onJoin();
		p->state.phase = RuntimePhase::Stopped;
		p->state.workerExited = true;
		p->state.processExitConfirmed = p->physicalExit;
	}
	std::optional<InvocationResult> TakeCompleted() override
	{
		if (p->drainThrows) throw std::runtime_error("drain failed");
		if (p->results.empty()) return {};
		auto result = std::move(p->results.front());
		p->results.pop_front();
		return result;
	}
	EffectRuntimeSnapshot Snapshot() const override { return p->state; }
private:
	std::shared_ptr<RuntimeProbe> p;
};

//! Test double state for one CatalogPublication. Configuration (identity,
//! valid, commitAllowed) is fixed at construction by OwnerHarness; the rest
//! is mutated only by CatalogPublication and read back by the tests through
//! the narrow accessors below, so the fields are private rather than a data
//! bag any future caller could poke.
class PublicationProbe {
public:
	PublicationProbe(ContributionOwnerIdentity ownerIdentity, bool validState, bool commitAllowedState)
		: identity(std::move(ownerIdentity)), valid(validState), commitAllowed(commitAllowedState) {}

	[[nodiscard]] bool Visible() const noexcept { return visible; }
	[[nodiscard]] int Applies() const noexcept { return applies; }

private:
	friend class CatalogPublication;

	ContributionOwnerIdentity identity;
	bool valid{ true }, commitAllowed{ true }, applyAllowed{ true }, visible{};
	int commits{}, applies{}, revokes{}, destroyed{};
};

class CatalogPublication final : public ISenpOwnerPublication {
public:
	CatalogPublication(WorkbenchContributionRegistry& registry, std::shared_ptr<PublicationProbe> probe,
		std::unique_ptr<PreparedWorkbenchContributions> change)
		: r(registry), p(std::move(probe)), prepared(std::move(change)) {}
	~CatalogPublication() override { ++p->destroyed; }
	bool Validate(const InvocationResult&) const noexcept override { return p->valid; }
	bool Commit() noexcept override
	{
		++p->commits;
		return p->commitAllowed && r.Commit(std::move(prepared)) == Status::Committed;
	}
	bool Apply(InvocationResult) noexcept override { ++p->applies; p->visible = true; return p->applyAllowed; }
	void Revoke(effect::StopReason) noexcept override
	{
		++p->revokes;
		p->visible = false;
		const auto owner = Owner();
		if (r.IsOwnerCurrent(owner)) EXPECT_EQ(Status::Committed, r.DisposeOwner(owner));
	}
	WorkbenchContributionOwner Owner() const
	{
		std::string id;
		std::ranges::transform(p->identity.ExtensionId(), std::back_inserter(id),
			[](const auto& item) { return static_cast<char>(item); });
		return { id, static_cast<std::uint64_t>(p->identity.Generation()) };
	}
private:
	WorkbenchContributionRegistry& r;
	std::shared_ptr<PublicationProbe> p;
	std::unique_ptr<PreparedWorkbenchContributions> prepared;
};

class OwnerHarness {
	WorkbenchContributionRegistry registry;
	std::vector<std::shared_ptr<RuntimeProbe>> runtimes;
	std::vector<std::shared_ptr<PublicationProbe>> publications;
public:
	const WorkbenchContributionRegistry& Catalog() const noexcept { return registry; }
	const auto& Runtimes() const noexcept { return runtimes; }
	const auto& Publications() const noexcept { return publications; }
	bool activate{ true }, throwStart{}, exitOnStop{ true }, valid{ true }, commit{ true };
	CSenpContributionOwners owners{ [this](EffectRuntimeLaunch launch) {
		auto probe = std::make_shared<RuntimeProbe>(std::move(launch));
		probe->autoActivate = activate;
		probe->startThrows = throwStart;
		probe->exitOnStop = exitOnStop;
		runtimes.push_back(probe);
		return std::make_unique<ManualRuntime>(probe);
	} };
	OwnerChangeResult Begin(std::wstring id = L"test.github")
	{
		return owners.Prepare({ .hostExecutable = L"host.exe", .modulePath = L"module.wasm",
			.moduleSha256 = std::wstring(64, L'a'), .extensionId = std::move(id),
			.context = { .workspaceRevision = 3, .accountGeneration = 4 } }, std::wstring(64, L'b'),
			[this](const ContributionOwnerIdentity& identity, const ContributionOwnerIdentity* previous) -> std::unique_ptr<ISenpOwnerPublication> {
				auto probe = std::make_shared<PublicationProbe>(identity, valid, commit);
				std::string id;
				std::ranges::transform(identity.ExtensionId(), std::back_inserter(id),
					[](const auto& item) { return static_cast<char>(item); });
				auto prepared = registry.PrepareOwnerReplacement({ id, static_cast<std::uint64_t>(identity.Generation()) },
					previous ? previous->Generation() : 0, std::array{ Container(id + ".container") },
					std::array{ View(id + ".view", id + ".container") });
				if (prepared.status != Status::Prepared) return {};
				publications.push_back(probe);
				return std::make_unique<CatalogPublication>(registry, probe, std::move(prepared).TakeChange());
			}, Clock::now());
	}
	ContributionOwnerIdentity Activate(std::wstring id = L"test.github")
	{
		auto result = Begin(std::move(id));
		EXPECT_EQ(OwnerChangeStatus::Accepted, result.Status());
		owners.Poll(Clock::now());
		auto terminal = owners.TakeTransition();
		EXPECT_TRUE(terminal);
		if (terminal) EXPECT_EQ(OwnerChangeStatus::Activated, terminal->Status());
		return result.Owner();
	}
};

TEST(SenpViewLifecycle, ActivationAndFailedUpdateKeepTheExistingPublicationAtomic)
{
	OwnerHarness h;
	const auto old = h.Activate();
	const auto before = h.Catalog().Snapshot();
	h.commit = false;
	const auto update = h.Begin();
	ASSERT_EQ(OwnerChangeStatus::Accepted, update.Status());
	EXPECT_TRUE(h.owners.IsCurrent(old));
	EXPECT_FALSE(h.owners.IsCurrent(update.Owner()));
	h.owners.Poll(Clock::now());
	ExpectUnchanged(before, h.Catalog().Snapshot());
	EXPECT_TRUE(h.owners.IsCurrent(old));
	ASSERT_TRUE(h.owners.TakeTransition());
	EXPECT_FALSE(h.owners.TakeTransition());
	EXPECT_EQ(0, h.Runtimes()[0]->stops);
	EXPECT_EQ(1, h.Runtimes()[1]->stops);
	EXPECT_EQ(1, h.Runtimes()[1]->joins);
}

TEST(SenpViewLifecycle, ReplacementFencesTakenResultsAndKeepsRetirementOwnership)
{
	OwnerHarness h;
	const auto old = h.Activate();
	h.Runtimes()[0]->exitOnStop = false;
	const auto replacement = h.Begin();
	h.Runtimes()[0]->onStop = [&] {
		EXPECT_FALSE(h.owners.IsCurrent(old));
		EXPECT_FALSE(h.Publications()[0]->Visible());
	};
	h.owners.Poll(Clock::now());
	EXPECT_FALSE(h.owners.IsCurrent(old));
	EXPECT_TRUE(h.owners.IsCurrent(replacement.Owner()));
	EXPECT_EQ(1U, h.owners.Snapshot().retiring);
	EXPECT_EQ(0, h.Runtimes()[0]->joins);
	EXPECT_EQ(AdmissionStatus::Unavailable, h.owners.Submit(old, effect::TreeRequest{ L"old" }, 1, Clock::now() + 1s).status);
	h.Runtimes()[0]->QueueLate({ { L"late", old.Generation(), 3, 4, 1 }, false, InvocationStatus::EffectsReady });
	h.Runtimes()[0]->state = { .phase = RuntimePhase::Stopped, .workerExited = true, .processExitConfirmed = true };
	h.owners.Poll(Clock::now());
	EXPECT_EQ(1, h.Publications()[0]->Applies());
	EXPECT_EQ(1, h.Runtimes()[0]->joins);
	EXPECT_EQ(0U, h.owners.Snapshot().retiring);
	EXPECT_TRUE(h.Catalog().IsOwnerCurrent({ "test.github", static_cast<std::uint64_t>(replacement.Owner().Generation()) }));
}

TEST(SenpViewLifecycle, DisableCancelsPendingUpdateAndRejectsUndeliveredEffects)
{
	OwnerHarness h;
	const auto old = h.Activate();
	ASSERT_EQ(AdmissionStatus::Accepted, h.owners.Submit(old, effect::TreeRequest{ L"tree" }, 1, Clock::now() + 1s).status);
	h.activate = false;
	const auto pending = h.Begin();
	ASSERT_EQ(OwnerChangeStatus::Accepted, pending.Status());
	ASSERT_TRUE(h.owners.Revoke(L"test.github", effect::StopReason::Disabled));
	EXPECT_FALSE(h.owners.IsCurrent(old));
	EXPECT_FALSE(h.owners.IsCurrent(pending.Owner()));
	EXPECT_FALSE(h.Publications()[0]->Visible());
	h.owners.Poll(Clock::now());
	EXPECT_EQ(1, h.Publications()[0]->Applies());
	EXPECT_EQ(0, h.Publications()[1]->Applies());
	ASSERT_TRUE(h.owners.TakeTransition());
	EXPECT_FALSE(h.owners.TakeTransition());
	EXPECT_TRUE(h.owners.Close());
	for (const auto& runtime : h.Runtimes()) { EXPECT_EQ(1, runtime->stops); EXPECT_EQ(1, runtime->joins); }
}

TEST(SenpViewLifecycle, FailedStartAndPreparationDeadlineHaveOneTerminalReceipt)
{
	OwnerHarness h;
	h.throwStart = true;
	ASSERT_EQ(OwnerChangeStatus::Accepted, h.Begin().Status());
	h.owners.Poll(Clock::now());
	auto failed = h.owners.TakeTransition();
	ASSERT_TRUE(failed);
	EXPECT_EQ(OwnerChangeStatus::Failed, failed->Status());
	EXPECT_FALSE(h.owners.TakeTransition());
	h.throwStart = false;
	h.activate = false;
	ASSERT_EQ(OwnerChangeStatus::Accepted, h.Begin().Status());
	h.owners.Poll(Clock::now() + kMaximumColdStart + 1s);
	auto expired = h.owners.TakeTransition();
	ASSERT_TRUE(expired);
	EXPECT_EQ(OwnerChangeStatus::TimedOut, expired->Status());
	EXPECT_EQ(0U, h.owners.Snapshot().active);
	EXPECT_EQ(0U, h.owners.Snapshot().retiring);
}

TEST(SenpViewLifecycle, CrashAndWrongContextRevokeInsteadOfApplyingOrRestarting)
{
	for (int fault = 0; fault < 4; ++fault) {
		OwnerHarness h;
		const auto owner = h.Activate();
		ASSERT_EQ(AdmissionStatus::Accepted, h.owners.Submit(owner, effect::TreeRequest{ L"tree" }, 1, Clock::now() + 1s).status);
		auto& result = h.Runtimes()[0]->LatestResult();
		if (fault == 0) h.Runtimes()[0]->state.phase = RuntimePhase::Stopped;
		if (fault == 1) ++result.context.ownerGeneration;
		if (fault == 2) ++result.context.workspaceRevision;
		if (fault == 3) ++result.context.accountGeneration;
		h.owners.Poll(Clock::now());
		EXPECT_FALSE(h.owners.IsCurrent(owner));
		EXPECT_FALSE(h.Publications()[0]->Visible());
		EXPECT_EQ(1, h.Publications()[0]->Applies());
		h.owners.Poll(Clock::now() + 1h);
		EXPECT_EQ(1U, h.Runtimes().size());
	}
}

TEST(SenpViewLifecycle, HostBudgetIncludesPreparingAndRetiringProcesses)
{
	OwnerHarness h;
	h.activate = false;
	h.exitOnStop = false;
	for (int i = 0; i < 4; ++i) ASSERT_EQ(OwnerChangeStatus::Accepted, h.Begin(L"test." + std::to_wstring(i)).Status());
	EXPECT_EQ(OwnerChangeStatus::Busy, h.Begin(L"extra").Status());
	ASSERT_TRUE(h.owners.Revoke(L"test.0", effect::StopReason::Disabled));
	EXPECT_EQ(OwnerChangeStatus::Busy, h.Begin(L"extra").Status());
	EXPECT_EQ(4U, h.Runtimes().size());
	h.Runtimes()[0]->state = { .phase = RuntimePhase::Stopped, .workerExited = true, .processExitConfirmed = true };
	h.owners.Poll(Clock::now());
	ASSERT_EQ(OwnerChangeStatus::Accepted, h.Begin(L"extra").Status());
	EXPECT_TRUE(h.owners.Close());
	for (const auto& runtime : h.Runtimes()) EXPECT_EQ(1, runtime->joins);
}

TEST(SenpViewLifecycle, UnconsumedTransitionsApplyBackpressureBeforeAdmission)
{
	OwnerHarness h;
	h.commit = false;
	for (int i = 0; i < 16; ++i) {
		ASSERT_EQ(OwnerChangeStatus::Accepted, h.Begin().Status());
		h.owners.Poll(Clock::now());
	}
	EXPECT_EQ(0U, h.owners.Snapshot().active);
	EXPECT_EQ(16U, h.owners.Snapshot().transitions);
	EXPECT_EQ(OwnerChangeStatus::Busy, h.Begin().Status());
	EXPECT_EQ(16U, h.Runtimes().size());
	ASSERT_TRUE(h.owners.TakeTransition());
	EXPECT_EQ(OwnerChangeStatus::Accepted, h.Begin().Status());
}

TEST(SenpViewLifecycle, ShutdownRevokesEveryOwnerBeforeJoiningAndRetainsFailedCleanup)
{
	OwnerHarness h;
	const auto one = h.Activate(L"one");
	const auto two = h.Activate(L"two");
	h.Runtimes()[0]->onJoin = [&] {
		EXPECT_FALSE(h.owners.IsCurrent(one));
		EXPECT_FALSE(h.owners.IsCurrent(two));
		EXPECT_EQ(1, h.Runtimes()[1]->stops);
	};
	h.Runtimes()[0]->physicalExit = false;
	EXPECT_FALSE(h.owners.Close());
	EXPECT_EQ(1U, h.owners.Snapshot().cleanupFailed);
	EXPECT_EQ(OwnerChangeStatus::Stopped, h.Begin().Status());
	h.Runtimes()[0]->physicalExit = true;
	h.Runtimes()[0]->state.processExitConfirmed = true;
	EXPECT_TRUE(h.owners.Close());
	EXPECT_EQ(1, h.Runtimes()[0]->joins);
	EXPECT_EQ(1, h.Runtimes()[1]->joins);
}

TEST(SenpViewLifecycle, RuntimeExceptionsRevokeOnlyTheFailingGeneration)
{
	for (int operation = 0; operation < 3; ++operation) {
		OwnerHarness h;
		const auto first = h.Activate(L"first");
		const auto survivor = h.Activate(L"second");
		const auto runtime = h.Runtimes().front();
		runtime->submitThrows = operation == 0;
		runtime->cancelThrows = operation == 1;
		runtime->drainThrows = operation == 2;
		const auto admission = h.owners.Submit(first, effect::TreeRequest{ L"tree" }, 1, Clock::now() + 1s);
		if (operation == 0) EXPECT_EQ(AdmissionStatus::Unavailable, admission.status);
		else {
			ASSERT_EQ(AdmissionStatus::Accepted, admission.status);
			if (operation == 1) EXPECT_FALSE(h.owners.Cancel(first, admission.operationId));
		}
		h.owners.Poll(Clock::now());
		EXPECT_FALSE(h.owners.IsCurrent(first));
		EXPECT_TRUE(h.owners.IsCurrent(survivor));
		EXPECT_FALSE(h.Publications()[0]->Visible());
		EXPECT_TRUE(h.Publications()[1]->Visible());
		EXPECT_EQ(1, runtime->stops);
		EXPECT_EQ(1, runtime->joins);
		EXPECT_FALSE(h.owners.TakeTransition());
	}
}

TEST(SenpViewLifecycle, CleanupExceptionRetainsItsSlotUntilExplicitClose)
{
	OwnerHarness h;
	const auto owner = h.Activate();
	const auto runtime = h.Runtimes().front();
	runtime->onStop = [] { throw std::runtime_error("stop failed"); };
	ASSERT_TRUE(h.owners.Revoke(owner.ExtensionId(), effect::StopReason::Disabled));
	EXPECT_FALSE(h.owners.IsCurrent(owner));
	EXPECT_FALSE(h.Publications().front()->Visible());
	h.owners.Poll(Clock::now() + 4s);
	EXPECT_EQ(1u, h.owners.Snapshot().cleanupFailed);
	EXPECT_EQ(1, runtime->stops);
	EXPECT_EQ(0, runtime->joins);
	EXPECT_TRUE(h.owners.Close());
	EXPECT_EQ(1, runtime->joins);
	EXPECT_EQ(0u, h.owners.Snapshot().cleanupFailed);
}

TEST(SenpViewLifecycle, DestroyDuringStopDefersTheJoinUntilTheCallbackReturns)
{
	auto harness = std::make_unique<OwnerHarness>();
	const auto identity = harness->Activate();
	const auto runtime = harness->Runtimes().front();
	runtime->onStop = [&] {
		harness.reset();
		EXPECT_EQ(0, runtime->joins);
	};
	EXPECT_TRUE(harness->owners.Revoke(identity.ExtensionId(), effect::StopReason::Disabled));
	EXPECT_FALSE(harness);
	EXPECT_EQ(1, runtime->stops);
	EXPECT_EQ(1, runtime->joins);
}

TEST(SenpViewLifecycle, FailedJoinIsRetainedWithoutAnAutomaticRetryLoop)
{
	OwnerHarness h;
	const auto owner = h.Activate();
	h.Runtimes()[0]->joinThrows = true;
	ASSERT_TRUE(h.owners.Revoke(owner.ExtensionId(), effect::StopReason::Disabled));
	h.owners.Poll(Clock::now());
	h.owners.Poll(Clock::now() + 5s);
	EXPECT_EQ(1, h.Runtimes()[0]->joins);
	EXPECT_EQ(1U, h.owners.Snapshot().cleanupFailed);
	h.Runtimes()[0]->joinThrows = false;
	EXPECT_TRUE(h.owners.Close());
	EXPECT_EQ(2, h.Runtimes()[0]->joins);
}

} // namespace
