/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/editor/SenpControlToolReads.h"

#include "senp/SenpRuntimeSession.h"
#include "senp/SenpToolGrants.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

namespace workbench::editor {
namespace {

using platform::controlipc::ControlSenpRpcRequest;
using platform::controlipc::EControlSenpClientState;
using platform::controlipc::EControlSenpRpcOperation;
using platform::controlipc::EControlSenpRpcStatus;

//! A counter the wire cannot carry is a counter the control side would refuse,
//! so a declaration naming one is not sent at all.
constexpr std::uint64_t kMaximumCounter =
	static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());

//! Per-owner bound for both outstanding reads and their terminals. One admitted
//! read produces exactly one terminal, so the same bound covers both queues.
constexpr std::size_t kPerOwner = senp::CSenpRuntimeSession::kMaximumPending;

//! Diagnostics are generic on purpose. They travel into a document the extension
//! can read, so they never carry a grant id, a profile or a tool argument.
constexpr wchar_t kUnavailable[] = L"the control endpoint is unavailable";
constexpr wchar_t kReplaced[] = L"the control connection was replaced";
constexpr wchar_t kLost[] = L"the control connection was lost";
constexpr wchar_t kRefused[] = L"the control side refused the tool read";
constexpr wchar_t kSaturated[] = L"the control side is saturated";
constexpr wchar_t kStopped[] = L"the tool broker was stopped";

//! A broker refusal is a host outage only when the control side says the tool
//! host itself is gone. Everything else is this request's own failure.
senp::effect::CompletionStatus ToCompletion(const EControlSenpRpcStatus status) noexcept
{
	switch (status) {
	case EControlSenpRpcStatus::Unavailable:
	case EControlSenpRpcStatus::NotConnected:
	case EControlSenpRpcStatus::Closed:
		return senp::effect::CompletionStatus::HostUnavailable;
	default:
		return senp::effect::CompletionStatus::Failed;
	}
}

//! A refusal of a resource read, in the store's own vocabulary. Only the three
//! statuses the control side derives from a store answer map onto one; anything
//! else is an answer that is not a chunk, which is what Invalid says.
senp::TextResourceResult ToResourceResult(const EControlSenpRpcStatus status) noexcept
{
	switch (status) {
	case EControlSenpRpcStatus::NotFound: return senp::TextResourceResult::NotFound;
	case EControlSenpRpcStatus::Expired: return senp::TextResourceResult::Expired;
	case EControlSenpRpcStatus::Closed: return senp::TextResourceResult::Closed;
	default: return senp::TextResourceResult::Invalid;
	}
}

//! The seam keeps its own account vocabulary, so the mapping from the wire one
//! is written out rather than assumed from the two enumerations agreeing today.
SenpToolAccountState ToAccountState(const platform::controlipc::EControlSenpAccountState state) noexcept
{
	using Wire = platform::controlipc::EControlSenpAccountState;
	switch (state) {
	case Wire::Checking: return SenpToolAccountState::Checking;
	case Wire::Disconnected: return SenpToolAccountState::Disconnected;
	case Wire::Connected: return SenpToolAccountState::Connected;
	case Wire::ReauthenticationRequired: return SenpToolAccountState::ReauthenticationRequired;
	case Wire::Unavailable: return SenpToolAccountState::Unavailable;
	case Wire::ToolMissing: return SenpToolAccountState::ToolMissing;
	case Wire::ToolUntrusted: return SenpToolAccountState::ToolUntrusted;
	case Wire::ToolVersionTooOld: return SenpToolAccountState::ToolVersionTooOld;
	case Wire::ToolProbeFailed: return SenpToolAccountState::ToolProbeFailed;
	case Wire::TimedOut: return SenpToolAccountState::TimedOut;
	default: return SenpToolAccountState::Unknown;
	}
}

platform::controlipc::ControlSenpClientOptions ClientOptions(const SenpControlToolReadsOptions& options)
{
	platform::controlipc::ControlSenpClientOptions client;
	client.SetProfileId(options.AuthorityProfileId());
	client.SetProfileHash(options.AuthorityProfileHash());
	client.SetMinimumGeneration(options.MinimumGeneration());
	client.SetExchangeDeadline(options.ExchangeDeadline());
	client.SetChannelFactory(options.ChannelFactory());
	return client;
}

//! The reference the adopting constructor hands the client is bound before the
//! client member exists, so the null check has to happen inside the member
//! initializer rather than in the body.
platform::controlipc::IControlPlatformEndpointReader& Adopted(
	const std::unique_ptr<platform::controlipc::IControlPlatformEndpointReader>& reader)
{
	if (!reader) throw std::invalid_argument("SenpControlToolReads requires an endpoint reader");
	return *reader;
}

} // namespace

CSenpControlToolReads::CSenpControlToolReads(SenpControlToolReadsOptions options,
	platform::controlipc::IControlPlatformEndpointReader& endpointReader) :
	m_options(std::move(options)), m_client(ClientOptions(m_options), endpointReader),
	m_state(std::make_unique<Shared>())
{
	// A zero interval would turn the idle worker into a spin, so the poll cadence
	// has a floor rather than a caller-chosen one.
	if (m_options.PollInterval() < std::chrono::milliseconds(1)) {
		m_options.SetPollInterval(std::chrono::milliseconds(1));
	}
	StartWorker();
}

CSenpControlToolReads::CSenpControlToolReads(SenpControlToolReadsOptions options,
	std::unique_ptr<platform::controlipc::IControlPlatformEndpointReader> endpointReader) :
	m_options(std::move(options)), m_ownedReader(std::move(endpointReader)),
	m_client(ClientOptions(m_options), Adopted(m_ownedReader)),
	m_state(std::make_unique<Shared>())
{
	if (m_options.PollInterval() < std::chrono::milliseconds(1)) {
		m_options.SetPollInterval(std::chrono::milliseconds(1));
	}
	StartWorker();
}

CSenpControlToolReads::~CSenpControlToolReads()
{
	Stop();
}

//! Single start site for the worker thread. Both constructors call this, so
//! the worker is acquired the same way whichever constructor runs.
void CSenpControlToolReads::StartWorker()
{
	m_worker = platform::foundation::CNativeWorkerThread::Start<CSenpControlToolReads,
		&CSenpControlToolReads::Worker>(this);
}

// --- UI thread -------------------------------------------------------------

bool CSenpControlToolReads::Start(const senp::ContributionOwnerIdentity& owner,
	const senp::effect::OperationContext& context,
	const senp::effect::StartToolRead& read) noexcept
{
	if (read.readId.empty() || read.toolId.empty() || read.operation.empty()) return false;
	if (read.arguments.size() > platform::controlipc::kControlSenpRpcMaximumArguments) return false;
	// The broker's own coherence rules would refuse a request shaped like this,
	// so the boundary fails here instead of dispatching something unencodable.
	if (owner.extensionId.empty() || owner.generation <= 0 || owner.workspaceRevision < 0
		|| owner.accountGeneration < 0 || m_options.SenpProfileId().empty()) {
		return false;
	}
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		if (m_state->m_stopped) return false;
		auto* entry = FindLocked(owner);
		if (!entry) {
			if (m_state->m_owners.size() >= MaximumOwners()) return false;
			m_state->m_owners.push_back(Owner(owner));
			entry = &m_state->m_owners.back();
		}
		if (entry->retired || entry->outstanding.size() >= kPerOwner) return false;
		if (std::any_of(entry->outstanding.begin(), entry->outstanding.end(),
				[&](const Read& held) { return held.readId == read.readId; })) {
			return false;
		}
		Command command;
		command.kind = Command::Kind::Start;
		command.owner = owner;
		command.context = context;
		command.read = read;
		if (!EnqueueLocked(std::move(command))) return false;
		try {
			entry->outstanding.push_back(Read(read.readId, context));
		} catch (const std::exception&) {
			m_state->m_commands.pop_back();
			return false;
		}
	} catch (const std::exception&) {
		return false;
	}
	m_state->m_work.notify_all();
	return true;
}

std::optional<senp::effect::ToolCompleted> CSenpControlToolReads::Take(
	const senp::ContributionOwnerIdentity& owner) noexcept
{
	std::lock_guard<std::mutex> lock(m_state->m_mutex);
	auto* entry = FindLocked(owner);
	if (!entry || entry->completions.empty()) return {};
	auto completion = std::move(entry->completions.front());
	entry->completions.pop_front();
	return completion;
}

void CSenpControlToolReads::Cancel(const senp::ContributionOwnerIdentity& owner,
	const senp::effect::OperationContext& context) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		auto* entry = FindLocked(owner);
		if (!entry || entry->retired) return;
		std::vector<std::wstring> cancelled;
		for (auto current = entry->outstanding.begin(); current != entry->outstanding.end();) {
			if (current->context.ownerGeneration == context.ownerGeneration
				&& current->context.requestGeneration == context.requestGeneration) {
				cancelled.push_back(current->readId);
				current = entry->outstanding.erase(current);
			} else {
				++current;
			}
		}
		if (cancelled.empty()) return;
		const auto isCancelled = [&](const std::wstring& readId) {
			return std::find(cancelled.begin(), cancelled.end(), readId) != cancelled.end();
		};
		// A terminal already drained for a cancelled read must not surface later.
		std::erase_if(entry->completions,
			[&](const senp::effect::ToolCompleted& held) { return isCancelled(held.readId); });
		// A read still queued here never reached the broker, so it needs no
		// cancellation on the wire - only the ones already dispatched do.
		std::vector<std::wstring> undispatched;
		std::erase_if(m_state->m_commands, [&](const Command& queued) {
			if (queued.kind != Command::Kind::Start || !(queued.owner == owner)
				|| !isCancelled(queued.read.readId)) {
				return false;
			}
			undispatched.push_back(queued.read.readId);
			return true;
		});
		for (auto& readId : cancelled) {
			if (std::find(undispatched.begin(), undispatched.end(), readId) != undispatched.end()) {
				continue;
			}
			Command command;
			command.kind = Command::Kind::Cancel;
			command.owner = owner;
			command.read.readId = readId;
			if (!EnqueueLocked(std::move(command))) break;
		}
	} catch (const std::exception&) {
		// The reads are already forgotten here; a queue that could not take the
		// cancellation leaves the broker to time its own read out.
	}
	m_state->m_work.notify_all();
}

void CSenpControlToolReads::CancelAll(const senp::ContributionOwnerIdentity& owner) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		auto* entry = FindLocked(owner);
		if (!entry) return;
		entry->retired = true;
		// A resource read goes with the reads for the same reason: the surface
		// that asked is being revoked with its owner. Queued releases and
		// cancellations go too - the RetireOwner the Retire command sends
		// releases the whole Control-side scope, reads and unreleased resources
		// alike, so per-read cancels would only mint a grant for an owner that
		// is already gone (or silently drop the cancel when the package can no
		// longer be resolved for one).
		std::erase_if(m_state->m_commands, [&](const Command& queued) {
			return (queued.kind == Command::Kind::Start || queued.kind == Command::Kind::Cancel
				|| queued.kind == Command::Kind::Resource || queued.kind == Command::Kind::Release)
				&& queued.owner == owner;
		});
		entry->outstanding.clear();
		entry->completions.clear();
		entry->resourceHandle.clear();
		entry->resourceOffset = 0;
		entry->resource.reset();
		Command retire;
		retire.kind = Command::Kind::Retire;
		retire.owner = owner;
		// Retire follows the cancellations in queue order, so the grant they need
		// is still cached when they run.
		static_cast<void>(EnqueueLocked(std::move(retire)));
	} catch (const std::exception&) {
		// The owner is retired under the lock before anything here can throw, so
		// no completion of it can be routed even if the queue refused the work.
	}
	m_state->m_work.notify_all();
}

SenpToolAccount CSenpControlToolReads::Account() const noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		return m_state->m_account;
	} catch (const std::exception&) {
		return {};
	}
}

void CSenpControlToolReads::RefreshAccount() noexcept
{
	try {
		const auto now = std::chrono::steady_clock::now();
		{
			std::lock_guard<std::mutex> lock(m_state->m_mutex);
			if (m_state->m_stopped || m_state->m_accountPending) return;
			// The window asks on every synchronization and on every timer turn,
			// so the cadence belongs here rather than in each caller.
			if (m_state->m_accountAsked && now - m_state->m_accountAskedAt < m_options.AccountRefreshInterval()) return;
			Command command;
			command.kind = Command::Kind::Account;
			if (!EnqueueLocked(std::move(command))) return;
			// Timed from the question, not the answer: a query the control side
			// never answers must not be repeated faster than this floor.
			m_state->m_accountPending = true;
			m_state->m_accountAsked = true;
			m_state->m_accountAskedAt = now;
		}
	} catch (const std::exception&) {
		return;
	}
	m_state->m_work.notify_all();
}

void CSenpControlToolReads::DeclareWorkspace(const std::uint64_t generation,
	const std::uint64_t revision, std::vector<std::wstring> folders) noexcept
{
	try {
		// A counter that observed nothing would let a staleness check pass for a
		// workspace that was never captured, so it is not a declaration at all.
		if (generation == 0 || revision == 0
			|| generation > kMaximumCounter || revision > kMaximumCounter) return;
		platform::controlipc::ControlSenpRpcWorkspace workspace;
		workspace.SetGeneration(static_cast<std::int64_t>(generation));
		workspace.SetRevision(static_cast<std::int64_t>(revision));
		// Past the bound, or with a folder that has no identity, the control side
		// would refuse to inspect any of them. The window then says it can select
		// nothing, which is true, rather than naming the subset that fits - that
		// would answer for a workspace this window is not open on.
		const auto usable = folders.size() <= platform::controlipc::kControlSenpRpcMaximumWorkspaceFolders
			&& std::none_of(folders.begin(), folders.end(),
				[](const std::wstring& folder) { return folder.empty(); });
		if (usable) workspace.SetFolders(std::move(folders));
		{
			std::lock_guard<std::mutex> lock(m_state->m_mutex);
			if (m_state->m_stopped || m_state->m_workspace == workspace) return;
			m_state->m_workspace = std::move(workspace);
			Command command;
			command.kind = Command::Kind::Workspace;
			if (!EnqueueLocked(std::move(command))) return;
		}
	} catch (const std::exception&) {
		return;
	}
	m_state->m_work.notify_all();
}

bool CSenpControlToolReads::ReadResource(const senp::ContributionOwnerIdentity& owner,
	const std::wstring_view handle, const std::uint64_t offset, const std::uint32_t length) noexcept
{
	// A window of nothing, or one past the chunk bound, is refused by the
	// broker's own coherence rules, so the boundary fails here rather than
	// dispatching something the wire cannot carry.
	if (handle.empty() || length == 0
		|| length > platform::controlipc::kControlSenpRpcMaximumResourceChunkBytes) {
		return false;
	}
	if (owner.extensionId.empty() || owner.generation <= 0 || owner.workspaceRevision < 0
		|| owner.accountGeneration < 0 || m_options.SenpProfileId().empty()) {
		return false;
	}
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		if (m_state->m_stopped) return false;
		auto* entry = FindLocked(owner);
		if (!entry) {
			if (m_state->m_owners.size() >= MaximumOwners()) return false;
			m_state->m_owners.push_back(Owner(owner));
			entry = &m_state->m_owners.back();
		}
		if (entry->retired || !entry->resourceHandle.empty() || entry->resource) return false;
		Command command;
		command.kind = Command::Kind::Resource;
		command.owner = owner;
		command.resourceHandle = std::wstring(handle);
		command.resourceOffset = offset;
		command.resourceLength = length;
		if (!EnqueueLocked(std::move(command))) return false;
		try {
			entry->resourceHandle = std::wstring(handle);
			entry->resourceOffset = offset;
		} catch (const std::exception&) {
			m_state->m_commands.pop_back();
			return false;
		}
	} catch (const std::exception&) {
		return false;
	}
	m_state->m_work.notify_all();
	return true;
}

std::optional<SenpToolResourceAnswer> CSenpControlToolReads::TakeResource(
	const senp::ContributionOwnerIdentity& owner) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		auto* entry = FindLocked(owner);
		if (!entry || !entry->resource) return {};
		auto answer = std::move(*entry->resource);
		entry->resource.reset();
		return answer;
	} catch (const std::exception&) {
		return {};
	}
}

void CSenpControlToolReads::ReleaseResource(const senp::ContributionOwnerIdentity& owner,
	const std::wstring_view handle) noexcept
{
	try {
		if (handle.empty()) return;
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		if (m_state->m_stopped) return;
		// A release for an owner this seam holds nothing for names a resource no
		// grant of ours reaches, so there is nothing here to withdraw.
		auto* entry = FindLocked(owner);
		if (!entry || entry->retired) return;
		Command command;
		command.kind = Command::Kind::Release;
		command.owner = owner;
		command.resourceHandle = std::wstring(handle);
		if (!EnqueueLocked(std::move(command))) return;
	} catch (const std::exception&) {
		return;
	}
	m_state->m_work.notify_all();
}

void CSenpControlToolReads::Stop() noexcept
{
	{
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		m_state->m_stopped = true;
		m_state->m_commands.clear();
		// A stopped seam holds no account authority, and the query that would
		// have answered one is gone with the queue.
		m_state->m_account = {};
		m_state->m_accountPending = false;
		for (auto& owner : m_state->m_owners) {
			owner.retired = true;
			owner.outstanding.clear();
			owner.completions.clear();
			owner.resourceHandle.clear();
			owner.resourceOffset = 0;
			owner.resource.reset();
		}
	}
	m_state->m_work.notify_all();
	m_state->m_quiet.notify_all();
	// Stop closes the active channel, so a worker blocked in an exchange returns
	// instead of being waited on.
	m_client.Stop();
	m_worker.Join();
}

ESenpControlToolReadsState CSenpControlToolReads::State() const noexcept
{
	{
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		if (m_state->m_stopped) return ESenpControlToolReadsState::Stopped;
	}
	switch (m_client.State()) {
	case EControlSenpClientState::Connected:
		return ESenpControlToolReadsState::Connected;
	case EControlSenpClientState::Stopped:
		return ESenpControlToolReadsState::Stopped;
	default:
		return m_client.ConnectionEpoch() == 0
			? ESenpControlToolReadsState::Idle : ESenpControlToolReadsState::Disconnected;
	}
}

std::size_t CSenpControlToolReads::OutstandingReads() const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->m_mutex);
	return PendingLocked();
}

std::uint64_t CSenpControlToolReads::ConnectionEpoch() const noexcept
{
	return m_client.ConnectionEpoch();
}

bool CSenpControlToolReads::WaitForSettled(std::chrono::milliseconds timeout)
{
	std::unique_lock<std::mutex> lock(m_state->m_mutex);
	return m_state->m_quiet.wait_for(lock, timeout, [this] {
		return m_state->m_stopped || (m_state->m_commands.empty() && !m_state->m_busy && PendingLocked() == 0);
	});
}

// --- shared state ----------------------------------------------------------

CSenpControlToolReads::Owner* CSenpControlToolReads::FindLocked(
	const senp::ContributionOwnerIdentity& owner) noexcept
{
	const auto found = std::find_if(m_state->m_owners.begin(), m_state->m_owners.end(),
		[&](const Owner& held) { return held.identity == owner; });
	return found == m_state->m_owners.end() ? nullptr : &*found;
}

std::size_t CSenpControlToolReads::PendingLocked() const noexcept
{
	std::size_t pending = 0;
	for (const auto& owner : m_state->m_owners) pending += owner.outstanding.size();
	return pending;
}

void CSenpControlToolReads::PublishLocked(Owner& owner, std::wstring readId,
	senp::effect::CompletionStatus status, std::wstring message)
{
	// One admitted read yields one terminal and the outstanding list is bounded,
	// so this queue cannot outgrow the same bound.
	if (owner.completions.size() >= kPerOwner) return;
	owner.completions.push_back(senp::effect::ToolCompleted{ std::move(readId), status, {},
		std::move(message) });
}

bool CSenpControlToolReads::EnqueueLocked(Command command) noexcept
{
	if (m_state->m_stopped || m_state->m_commands.size() >= MaximumQueuedCommands()) return false;
	try {
		m_state->m_commands.push_back(std::move(command));
	} catch (const std::exception&) {
		return false;
	}
	return true;
}

void CSenpControlToolReads::Complete(const senp::ContributionOwnerIdentity& owner,
	const std::wstring& readId, senp::effect::CompletionStatus status, std::wstring message) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		auto* entry = FindLocked(owner);
		if (!entry || entry->retired) return;
		const auto found = std::find_if(entry->outstanding.begin(), entry->outstanding.end(),
			[&](const Read& held) { return held.readId == readId; });
		if (found == entry->outstanding.end()) return;
		entry->outstanding.erase(found);
		PublishLocked(*entry, readId, status, std::move(message));
	} catch (const std::exception&) {
	}
}

void CSenpControlToolReads::Route(const senp::ContributionOwnerIdentity& owner,
	senp::effect::ToolCompleted completion) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		auto* entry = FindLocked(owner);
		if (!entry || entry->retired) return;
		const auto found = std::find_if(entry->outstanding.begin(), entry->outstanding.end(),
			[&](const Read& held) { return held.readId == completion.readId; });
		// A terminal for a read this seam no longer holds was cancelled while in
		// flight. Dropping it here keeps the target from ever seeing it.
		if (found == entry->outstanding.end()) return;
		entry->outstanding.erase(found);
		if (entry->completions.size() >= kPerOwner) return;
		entry->completions.push_back(std::move(completion));
	} catch (const std::exception&) {
	}
}

void CSenpControlToolReads::FailOwner(const senp::ContributionOwnerIdentity& owner,
	senp::effect::CompletionStatus status, std::wstring message) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		auto* entry = FindLocked(owner);
		if (!entry) return;
		auto outstanding = std::move(entry->outstanding);
		entry->outstanding.clear();
		if (entry->retired) return;
		for (auto& read : outstanding) PublishLocked(*entry, read.readId, status, message);
	} catch (const std::exception&) {
	}
}

void CSenpControlToolReads::FailDispatched(senp::effect::CompletionStatus status,
	std::wstring message) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		for (auto& owner : m_state->m_owners) {
			for (auto current = owner.outstanding.begin(); current != owner.outstanding.end();) {
				if (current->epoch == 0) {
					++current;
					continue;
				}
				if (!owner.retired) PublishLocked(owner, current->readId, status, message);
				current = owner.outstanding.erase(current);
			}
		}
	} catch (const std::exception&) {
	}
}

void CSenpControlToolReads::Dispatched(const senp::ContributionOwnerIdentity& owner,
	const std::wstring& readId, std::uint64_t epoch) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		auto* entry = FindLocked(owner);
		if (!entry) return;
		for (auto& read : entry->outstanding) {
			if (read.readId == readId) {
				read.epoch = epoch;
				return;
			}
		}
	} catch (const std::exception&) {
	}
}

void CSenpControlToolReads::Answer(const senp::ContributionOwnerIdentity& owner,
	SenpToolResourceAnswer answer) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		auto* entry = FindLocked(owner);
		if (!entry || entry->retired) return;
		// An answer to a read this owner is no longer waiting on belongs to a
		// surface that has gone. Publishing it would hand whatever asked next a
		// chunk of some other range.
		if (entry->resourceHandle != answer.handle || entry->resourceOffset != answer.offset) return;
		entry->resourceHandle.clear();
		entry->resourceOffset = 0;
		entry->resource = std::move(answer);
	} catch (const std::exception&) {
	}
	m_state->m_quiet.notify_all();
}

void CSenpControlToolReads::Refuse(const Command& command,
	const std::optional<senp::TextResourceResult> result) noexcept
{
	try {
		SenpToolResourceAnswer answer;
		answer.handle = command.resourceHandle;
		answer.offset = command.resourceOffset;
		if (result) {
			// The refusal names what was asked for and nothing else. A state, an
			// end or a length here would describe a resource the control side
			// did not describe, and the surface reads none of them once the
			// result is not Accepted.
			senp::TextResourceChunk chunk;
			chunk.result = *result;
			chunk.handle = command.resourceHandle;
			chunk.offset = static_cast<std::size_t>(command.resourceOffset);
			answer.chunk = std::move(chunk);
		}
		Answer(command.owner, std::move(answer));
	} catch (const std::exception&) {
	}
}

// --- worker thread ---------------------------------------------------------

void CSenpControlToolReads::Worker() noexcept
{
	for (;;) {
		Command command;
		bool run = false;
		bool poll = false;
		{
			std::unique_lock<std::mutex> lock(m_state->m_mutex);
			const auto ready = [this] { return !m_state->m_commands.empty() || m_state->m_stopped; };
			if (!ready()) {
				// A deadline only matters while something is outstanding; with an
				// empty scope the worker sleeps until it is given work.
				if (PendingLocked() != 0) m_state->m_work.wait_for(lock, m_options.PollInterval(), ready);
				else m_state->m_work.wait(lock, ready);
			}
			if (m_state->m_stopped) break;
			if (!m_state->m_commands.empty()) {
				command = std::move(m_state->m_commands.front());
				m_state->m_commands.pop_front();
				run = true;
			} else {
				poll = PendingLocked() != 0;
			}
			m_state->m_busy = run || poll;
		}
		if (run) Run(std::move(command));
		else if (poll) Poll();
		{
			std::lock_guard<std::mutex> lock(m_state->m_mutex);
			m_state->m_busy = false;
		}
		m_state->m_quiet.notify_all();
	}
	{
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		m_state->m_busy = false;
	}
	m_state->m_quiet.notify_all();
}

void CSenpControlToolReads::Run(Command command) noexcept
{
	if (command.kind == Command::Kind::Retire) {
		// A retired owner's Control-side scope is released explicitly; without
		// this it would keep its read subscriptions and any unreleased resource
		// until the connection closes. No grant is minted for it - the
		// connection itself is the authority - and no connection is opened just
		// to retire: with none, the scope dies with the teardown anyway.
		if (m_client.State() == EControlSenpClientState::Connected) {
			auto request = Compose(EControlSenpRpcOperation::RetireOwner, command.owner, {});
			const auto answer = m_client.Execute(request);
			// Mixed build: an older Control does not know the operation and
			// answers an Error frame that keeps the session open; the client
			// maps InvalidRequest and UnsupportedVersion to ProtocolError while
			// staying Connected. Disconnecting there would kill every other
			// owner's live reads in this window, so the connection stays up and
			// the scope is released at connection close, exactly as before this
			// operation existed. Only transport loss - an unanswered exchange
			// the keep-open set cannot explain - disconnects, as the other
			// commands do; the Control-side teardown then cancels everything.
			if (!answer.Answered()
				&& !(answer.Outcome() == platform::controlipc::EControlSenpClientOutcome::ProtocolError
					&& m_client.State() == EControlSenpClientState::Connected)) {
				m_client.Disconnect();
			}
		}
		std::erase_if(m_grants, [&](const Grant& grant) { return grant.identity == command.owner; });
		try {
			std::lock_guard<std::mutex> lock(m_state->m_mutex);
			std::erase_if(m_state->m_owners, [&](const Owner& owner) {
				return owner.retired && owner.identity == command.owner;
			});
		} catch (const std::exception&) {
		}
		return;
	}
	if (command.kind == Command::Kind::Account) {
		Settle(Query());
		return;
	}
	if (command.kind == Command::Kind::Workspace) {
		// Reaching a connection is what declares: Ensure sends the published
		// declaration to any connection that has not already heard it.
		(void)Ensure();
		return;
	}
	if (command.kind == Command::Kind::Resource) {
		Fetch(std::move(command));
		return;
	}
	if (command.kind == Command::Kind::Release) {
		// A release never revives a connection. Without one the grant that named
		// the resource is gone, and the control side let the resource go with
		// the scope that grant belonged to.
		if (m_client.State() != EControlSenpClientState::Connected) return;
		auto failure = senp::effect::CompletionStatus::Failed;
		const auto grant = Authorize(command.owner, failure);
		if (!grant) return;
		auto request = Compose(EControlSenpRpcOperation::ReleaseResource, command.owner, *grant);
		request.SetResourceHandle(command.resourceHandle);
		const auto answer = m_client.Execute(request);
		if (!answer.Answered()) m_client.Disconnect();
		return;
	}
	if (command.kind == Command::Kind::Cancel) {
		// A cancellation never revives a connection: without one the broker lost
		// this read together with the grant that named it.
		if (m_client.State() != EControlSenpClientState::Connected) return;
		auto failure = senp::effect::CompletionStatus::Failed;
		const auto grant = Authorize(command.owner, failure);
		if (!grant) return;
		auto request = Compose(EControlSenpRpcOperation::CancelRead, command.owner, *grant);
		request.SetReadId(command.read.readId);
		const auto answer = m_client.Execute(request);
		if (!answer.Answered()) m_client.Disconnect();
		return;
	}

	if (!Ensure()) {
		Complete(command.owner, command.read.readId,
			senp::effect::CompletionStatus::HostUnavailable, kUnavailable);
		return;
	}
	auto failure = senp::effect::CompletionStatus::Failed;
	const auto grant = Authorize(command.owner, failure);
	if (!grant) {
		if (failure == senp::effect::CompletionStatus::HostUnavailable) {
			Complete(command.owner, command.read.readId, failure, kLost);
			return;
		}
		Retry(std::move(command), kRefused);
		return;
	}
	auto request = Compose(EControlSenpRpcOperation::StartRead, command.owner, *grant);
	request.SetReadId(command.read.readId);
	request.SetToolId(command.read.toolId);
	request.SetToolOperation(command.read.operation);
	request.SetArguments(command.read.arguments);
	const auto answer = m_client.Execute(request);
	if (!answer.Answered()) {
		m_client.Disconnect();
		Complete(command.owner, command.read.readId,
			senp::effect::CompletionStatus::HostUnavailable, kLost);
		return;
	}
	switch (answer.Response().Status()) {
	case EControlSenpRpcStatus::Succeeded:
		// Admitted only. The terminal arrives through Poll, and the read now
		// belongs to this connection: losing it loses the read.
		Dispatched(command.owner, command.read.readId, m_client.ConnectionEpoch());
		return;
	case EControlSenpRpcStatus::Busy:
	case EControlSenpRpcStatus::ResourceExhausted:
		Retry(std::move(command), kSaturated);
		return;
	case EControlSenpRpcStatus::Expired:
	case EControlSenpRpcStatus::Unauthorized:
		// The record may simply have outlived its lifetime; mint a new one and
		// let the bounded retry decide whether the refusal was real.
		Forget(command.owner);
		Retry(std::move(command), kRefused);
		return;
	default:
		Complete(command.owner, command.read.readId,
			ToCompletion(answer.Response().Status()), kRefused);
		return;
	}
}

void CSenpControlToolReads::Retry(Command command, std::wstring message) noexcept
{
	if (++command.attempts >= MaximumAttempts()) {
		Complete(command.owner, command.read.readId,
			senp::effect::CompletionStatus::Failed, std::move(message));
		return;
	}
	const auto owner = command.owner;
	const auto readId = command.read.readId;
	bool queued = false;
	bool stopped = false;
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		stopped = m_state->m_stopped;
		queued = EnqueueLocked(std::move(command));
	} catch (const std::exception&) {
	}
	if (!queued) {
		Complete(owner, readId, stopped
			? senp::effect::CompletionStatus::Cancelled : senp::effect::CompletionStatus::Failed,
			stopped ? kStopped : std::move(message));
		return;
	}
	m_state->m_work.notify_all();
}

void CSenpControlToolReads::Fetch(Command command) noexcept
{
	if (!Ensure()) {
		// No answer at all. What would have carried one is the connection, and
		// its absence says nothing about the resource behind the handle.
		Refuse(command, {});
		return;
	}
	auto failure = senp::effect::CompletionStatus::Failed;
	const auto grant = Authorize(command.owner, failure);
	if (!grant) {
		if (failure == senp::effect::CompletionStatus::HostUnavailable) {
			Refuse(command, {});
			return;
		}
		Refetch(std::move(command), senp::TextResourceResult::Invalid);
		return;
	}
	auto request = Compose(EControlSenpRpcOperation::ReadResource, command.owner, *grant);
	request.SetResourceHandle(command.resourceHandle);
	request.SetOffset(command.resourceOffset);
	request.SetLength(command.resourceLength);
	const auto answer = m_client.Execute(request);
	if (!answer.Answered()) {
		m_client.Disconnect();
		Refuse(command, {});
		return;
	}
	switch (answer.Response().Status()) {
	case EControlSenpRpcStatus::Succeeded:
		break;
	case EControlSenpRpcStatus::Busy:
	case EControlSenpRpcStatus::ResourceExhausted:
		// Saturation is not a statement about the resource, so a spent retry
		// answers with the one refusal that claims nothing about it.
		Refetch(std::move(command), senp::TextResourceResult::Invalid);
		return;
	case EControlSenpRpcStatus::Expired:
	case EControlSenpRpcStatus::Unauthorized:
		// The grant may simply have outlived its lifetime. Minting a new one and
		// asking again is what tells a rotated grant apart from a resource the
		// control side has really let go of.
		Forget(command.owner);
		Refetch(std::move(command), ToResourceResult(answer.Response().Status()));
		return;
	default:
		Refuse(command, ToResourceResult(answer.Response().Status()));
		return;
	}
	// An answer naming no resource, or naming another range of one, is not this
	// read's chunk. Passing it on would let the surface append bytes at an
	// offset it never asked about, which its decoder has no way to detect.
	if (answer.Response().ResourceHandle() != command.resourceHandle
		|| answer.Response().ResourceOffset() != command.resourceOffset) {
		Refuse(command, senp::TextResourceResult::Invalid);
		return;
	}
	senp::TextResourceChunk chunk;
	// The chunk as the store answered it. The codec has already refused a state
	// or an end outside its enumeration and a chunk reaching past its resource,
	// so nothing is reinterpreted here - only carried.
	chunk.result = senp::TextResourceResult::Accepted;
	chunk.state = static_cast<senp::TextResourceState>(answer.Response().ResourceState());
	chunk.end = static_cast<senp::TextResourceEnd>(answer.Response().ResourceEnd());
	chunk.handle = answer.Response().ResourceHandle();
	chunk.revision = answer.Response().ResourceRevision();
	chunk.offset = static_cast<std::size_t>(answer.Response().ResourceOffset());
	chunk.length = static_cast<std::size_t>(answer.Response().ResourceLength());
	chunk.bytes = answer.Response().ResourceBytes();
	SenpToolResourceAnswer settled;
	settled.handle = command.resourceHandle;
	settled.offset = command.resourceOffset;
	settled.chunk = std::move(chunk);
	Answer(command.owner, std::move(settled));
}

void CSenpControlToolReads::Refetch(Command command,
	const senp::TextResourceResult exhausted) noexcept
{
	if (++command.attempts >= MaximumAttempts()) {
		Refuse(command, exhausted);
		return;
	}
	Command refused = command;
	bool queued = false;
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		queued = EnqueueLocked(std::move(command));
	} catch (const std::exception&) {
	}
	// A seam that cannot hold the retry still owes the surface an answer, or it
	// would wait on a read nothing is going to serve.
	if (!queued) {
		Refuse(refused, exhausted);
		return;
	}
	m_state->m_work.notify_all();
}

void CSenpControlToolReads::Poll() noexcept
{
	if (m_client.State() != EControlSenpClientState::Connected) {
		FailDispatched(senp::effect::CompletionStatus::HostUnavailable, kUnavailable);
		return;
	}
	std::vector<senp::ContributionOwnerIdentity> scopes;
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		for (const auto& owner : m_state->m_owners) {
			if (!owner.retired && !owner.outstanding.empty()) scopes.push_back(owner.identity);
		}
	} catch (const std::exception&) {
		return;
	}
	for (const auto& scope : scopes) {
		auto failure = senp::effect::CompletionStatus::Failed;
		const auto grant = Authorize(scope, failure);
		if (!grant) {
			if (failure == senp::effect::CompletionStatus::HostUnavailable) {
				FailDispatched(failure, kLost);
				return;
			}
			FailOwner(scope, failure, kRefused);
			continue;
		}
		// One poll drains one terminal, so a scope with several finished reads is
		// drained within this cycle rather than one terminal per interval.
		for (std::size_t drained = 0; drained < kPerOwner; ++drained) {
			const auto answer = m_client.Execute(
				Compose(EControlSenpRpcOperation::PollRead, scope, *grant));
			if (!answer.Answered()) {
				m_client.Disconnect();
				FailDispatched(senp::effect::CompletionStatus::HostUnavailable, kLost);
				return;
			}
			if (answer.Response().Status() != EControlSenpRpcStatus::Succeeded) {
				// A grant that expired between two polls is replaced on the next
				// cycle; anything else is this scope's own failure.
				if (answer.Response().Status() == EControlSenpRpcStatus::Expired
					|| answer.Response().Status() == EControlSenpRpcStatus::Unauthorized) {
					Forget(scope);
				} else {
					FailOwner(scope, ToCompletion(answer.Response().Status()), kRefused);
				}
				break;
			}
			if (!answer.Response().HasCompletion()) break;
			Route(scope, answer.Response().Completion());
		}
	}
}

SenpToolAccount CSenpControlToolReads::Query() noexcept
{
	// Unavailable, not Unknown: the question was asked and could not be
	// answered, which is a different thing from never having asked.
	if (!Ensure()) return { 0, SenpToolAccountState::Unavailable };
	try {
		ControlSenpRpcRequest request;
		// The account query names no owner and holds no grant: it is what the
		// window asks before an owner carrying a generation can exist.
		request.SetOperation(EControlSenpRpcOperation::QueryAccount);
		request.SetProfileId(m_options.SenpProfileId());
		const auto answer = m_client.Execute(request);
		if (!answer.Answered()) {
			m_client.Disconnect();
			return { 0, SenpToolAccountState::Unavailable };
		}
		// A refusal names no account. Reporting the fence as unavailable keeps
		// the window fail-closed instead of guessing which refusal it was.
		if (answer.Response().Status() != EControlSenpRpcStatus::Succeeded) {
			return { 0, SenpToolAccountState::Unavailable };
		}
		return { answer.Response().AccountGeneration(), ToAccountState(answer.Response().AccountState()) };
	} catch (const std::exception&) {
		return { 0, SenpToolAccountState::Unavailable };
	}
}

void CSenpControlToolReads::Settle(const SenpToolAccount account) noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		// A seam stopped while the query was in flight keeps its cleared answer.
		if (!m_state->m_stopped) m_state->m_account = account;
		m_state->m_accountPending = false;
	} catch (const std::exception&) {
	}
	m_state->m_quiet.notify_all();
}

void CSenpControlToolReads::Stale() noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		m_state->m_account = {};
		// The cadence must not suppress the query that re-establishes the fence
		// on the connection that just replaced the answered one.
		m_state->m_accountAsked = false;
	} catch (const std::exception&) {
	}
}

bool CSenpControlToolReads::Ensure() noexcept
{
	if (m_client.State() != EControlSenpClientState::Connected) {
		// Zero means this seam has never had a connection, so nothing was minted
		// or answered on an earlier one and there is nothing here to invalidate.
		const auto replaced = m_client.ConnectionEpoch() != 0;
		const auto connected = m_client.Connect();
		if (!connected.IsConnected()) return false;
		if (replaced) {
			// A new connection voids every grant minted on the old one, and with
			// them every read the broker had admitted under those grants. A read
			// this seam has not put on the wire yet survives: it is dispatched on
			// this connection.
			m_grants.clear();
			// The settled account was answered by a connection that no longer
			// exists, so it is dropped for the same reason the grants are.
			Stale();
			FailDispatched(senp::effect::CompletionStatus::HostUnavailable, kReplaced);
		}
	}
	// Declaring here rather than beside each read is what makes a replaced
	// connection hear the workspace again: the broker binds a declaration to the
	// connection that made it, exactly as it binds a grant. A failed declaration
	// is not a failed connection - the read that follows it is refused by the
	// control side on its own terms, and the declaration is tried again next.
	(void)Declare();
	return true;
}

bool CSenpControlToolReads::Declare() noexcept
{
	platform::controlipc::ControlSenpRpcWorkspace desired;
	try {
		std::lock_guard<std::mutex> lock(m_state->m_mutex);
		desired = m_state->m_workspace;
	} catch (const std::exception&) {
		return false;
	}
	// Nothing has been declared yet. Saying so is not the same as declaring an
	// empty workspace, which is a window stating it can select nothing.
	if (desired.Empty()) return true;
	const auto epoch = m_client.ConnectionEpoch();
	if (m_declaredEpoch == epoch && m_declared == desired) return true;
	try {
		ControlSenpRpcRequest request;
		// It names no owner and holds no grant, for the same reason the account
		// query does not: it is what the window says before an owner carrying a
		// workspace revision can exist.
		request.SetOperation(EControlSenpRpcOperation::AdoptWorkspace);
		request.SetProfileId(m_options.SenpProfileId());
		request.SetWorkspace(desired);
		const auto answer = m_client.Execute(request);
		if (!answer.Answered()) {
			m_client.Disconnect();
			return false;
		}
		if (answer.Response().Status() != EControlSenpRpcStatus::Succeeded) return false;
		m_declared = std::move(desired);
		m_declaredEpoch = epoch;
		return true;
	} catch (const std::exception&) {
		return false;
	}
}

std::optional<std::string> CSenpControlToolReads::Authorize(
	const senp::ContributionOwnerIdentity& owner, senp::effect::CompletionStatus& failure) noexcept
{
	try {
		const auto epoch = m_client.ConnectionEpoch();
		const auto found = std::find_if(m_grants.begin(), m_grants.end(),
			[&](const Grant& grant) { return grant.identity == owner; });
		if (found != m_grants.end()) {
			if (found->epoch == epoch) return found->grantId;
			m_grants.erase(found);
		}
		if (m_grants.size() >= MaximumOwners()) {
			failure = senp::effect::CompletionStatus::Failed;
			return {};
		}
		auto request = Compose(EControlSenpRpcOperation::IssueGrant, owner, {});
		request.SetCapabilities(static_cast<std::uint32_t>(senp::SenpToolCapability::GitHubRepositoryRead));
		const auto answer = m_client.Execute(request);
		if (!answer.Answered()) {
			m_client.Disconnect();
			failure = senp::effect::CompletionStatus::HostUnavailable;
			return {};
		}
		if (answer.Response().Status() != EControlSenpRpcStatus::Succeeded
			|| answer.Response().GrantId().empty()) {
			failure = ToCompletion(answer.Response().Status());
			return {};
		}
		m_grants.push_back(Grant(owner, answer.Response().GrantId(), epoch));
		return answer.Response().GrantId();
	} catch (const std::exception&) {
		failure = senp::effect::CompletionStatus::Failed;
		return {};
	}
}

void CSenpControlToolReads::Forget(const senp::ContributionOwnerIdentity& owner) noexcept
{
	std::erase_if(m_grants, [&](const Grant& grant) { return grant.identity == owner; });
}

platform::controlipc::ControlSenpRpcRequest CSenpControlToolReads::Compose(
	EControlSenpRpcOperation operation, const senp::ContributionOwnerIdentity& owner,
	const std::string& grantId) const
{
	ControlSenpRpcRequest request;
	request.SetOperation(operation);
	request.SetProfileId(m_options.SenpProfileId());
	request.SetOwner(platform::controlipc::FromContributionOwner(owner));
	request.SetGrantId(grantId);
	return request;
}

} // namespace workbench::editor
