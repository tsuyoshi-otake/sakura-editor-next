/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "config/CWorkspaceContextService.h"
#include "config/ChangeListeners.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <cwctype>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace config {
namespace {

constexpr std::size_t kMaximumOperationIdLength = 128;
constexpr std::size_t kMaximumExternalIdentifierLength = 256;
constexpr std::size_t kMaximumFolders = 256;
constexpr std::size_t kMaximumUriTextLength = 4096;
constexpr std::size_t kMaximumUriComparisonKeyLength = 1024;
constexpr std::size_t kMaximumWorkspaceIdentityKeyLength = 16384;

bool IsValidUtf16(std::wstring_view value) noexcept
{
	for (std::size_t index = 0; index < value.size(); ++index) {
		const auto character = static_cast<std::uint32_t>(value[index]);
		if constexpr (sizeof(wchar_t) == 2) {
			if (character >= 0xd800 && character <= 0xdbff) {
				if (index + 1 >= value.size()) {
					return false;
				}
				const auto trailing = static_cast<std::uint32_t>(value[++index]);
				if (trailing < 0xdc00 || trailing > 0xdfff) {
					return false;
				}
			} else if (character >= 0xdc00 && character <= 0xdfff) {
				return false;
			}
		}
	}
	return true;
}

bool IsBoundedExternalIdentifier(std::wstring_view value) noexcept
{
	if (value.empty() || value.size() > kMaximumExternalIdentifierLength || !IsValidUtf16(value)) {
		return false;
	}
	return std::none_of(value.begin(), value.end(), [](wchar_t character) {
		return character <= 0x1f || character == 0x7f;
	});
}

bool IsBoundedOperationId(std::string_view value) noexcept
{
	if (value.empty() || value.size() > kMaximumOperationIdLength) {
		return false;
	}
	return std::all_of(value.begin(), value.end(), [](unsigned char character) {
		return character >= 0x21 && character <= 0x7e;
	});
}

void AppendIdentityPart(std::wstring& target, std::wstring_view value)
{
	target += std::to_wstring(value.size());
	target += L':';
	target += value;
}

std::wstring ToLowerInvariant(std::wstring_view value)
{
	std::wstring result(value);
	std::transform(result.begin(), result.end(), result.begin(), [](wchar_t character) {
		if (character > 0x7f) return static_cast<wchar_t>(std::towlower(character));
		return character >= L'A' && character <= L'Z' ? static_cast<wchar_t>(character - L'A' + L'a') : character;
	});
	return result;
}

bool IsLocalFileAuthority(const platform::uri::Uri& uri)
{
	return ToLowerInvariant(uri.Scheme()) == L"file"
		&& (uri.Authority().empty() || ToLowerInvariant(uri.Authority()) == L"localhost");
}

bool AddBoundedLength(std::size_t& total, std::size_t value, std::size_t multiplier = 1) noexcept
{
	if (value > (kMaximumUriTextLength - total) / multiplier) {
		return false;
	}
	total += value * multiplier;
	return true;
}

//! MakeComparisonKey internally serializes the URI to reserve storage. Bound
//! every decoded component before calling it so that reservation stays bounded.
bool HasBoundedUriEncoding(const platform::uri::Uri& uri) noexcept
{
	std::size_t maximumEncodedLength = 16; // scheme delimiters, authority marker, query and fragment markers
	const auto addComponent = [&maximumEncodedLength](std::wstring_view component) {
		// A decoded UTF-16 code unit can require at most four UTF-8 bytes, each
		// percent encoded as three ASCII characters. This deliberately overbounds.
		return AddBoundedLength(maximumEncodedLength, component.size(), 12);
	};
	return addComponent(uri.Scheme())
		&& addComponent(uri.Authority())
		&& addComponent(uri.Path())
		&& (!uri.Query() || addComponent(*uri.Query()))
		&& (!uri.Fragment() || addComponent(*uri.Fragment()));
}

class CanonicalUri final {
public:
	CanonicalUri(platform::uri::Uri resource, std::wstring key)
		: m_uri(std::move(resource)), m_key(std::move(key)) {}

	[[nodiscard]] const platform::uri::Uri& Resource() const & noexcept { return m_uri; }
	[[nodiscard]] platform::uri::Uri Resource() && { return std::move(m_uri); }
	[[nodiscard]] const std::wstring& Key() const noexcept { return m_key; }

private:
	platform::uri::Uri m_uri;
	std::wstring m_key;
};

std::optional<CanonicalUri> CanonicalizeUri(const platform::uri::Uri& uri)
{
	if (!HasBoundedUriEncoding(uri)) {
		return std::nullopt;
	}
	auto comparisonKey = platform::uri::UriIdentityService::MakeComparisonKey(uri);
	if (comparisonKey.empty() || comparisonKey.size() > kMaximumUriComparisonKeyLength) {
		return std::nullopt;
	}

	const bool isFile = ToLowerInvariant(uri.Scheme()) == L"file";
	const bool localAuthority = IsLocalFileAuthority(uri);
	auto canonical = platform::uri::Uri::FromComponents(
		ToLowerInvariant(uri.Scheme()),
		localAuthority ? std::wstring{} : uri.Authority(),
		uri.Path(),
		uri.Query(), uri.Fragment(),
		isFile ? true : uri.HasAuthority());
	if (!canonical) {
		return std::nullopt;
	}
	return CanonicalUri { std::move(canonical).TakeValue(), std::move(comparisonKey) };
}

bool IsFolderUriConceptValid(const platform::uri::Uri& uri) noexcept
{
	return !uri.Path().empty();
}

bool IsWorkspaceConfigUriConceptValid(const platform::uri::Uri& uri) noexcept
{
	return !uri.Path().empty();
}

std::optional<std::wstring> MakeWorkspaceIdentity(
	EWorkspaceKind kind,
	std::wstring_view emptyWindowIdentity,
	const std::optional<std::wstring>& configKey,
	const std::vector<std::wstring>& folderKeys
)
{
	std::wstring identity;
	switch (kind) {
	case EWorkspaceKind::Empty:
		identity = L"empty:";
		AppendIdentityPart(identity, emptyWindowIdentity);
		break;
	case EWorkspaceKind::Folder:
		if (folderKeys.size() != 1 || configKey) {
			return std::nullopt;
		}
		identity = L"folder:";
		AppendIdentityPart(identity, folderKeys.front());
		break;
	case EWorkspaceKind::Workspace:
		if (!configKey) {
			return std::nullopt;
		}
		identity = L"workspace:";
		AppendIdentityPart(identity, *configKey);
		break;
	}
	return identity.size() <= kMaximumWorkspaceIdentityKeyLength ? std::optional<std::wstring>(std::move(identity)) : std::nullopt;
}

std::wstring OperationFingerprintPrefix(std::wstring_view method, const WorkspaceContextOperation& operation)
{
	std::wstring fingerprint(method);
	fingerprint += L"|expected:";
	fingerprint += operation.expectedRevision ? std::to_wstring(*operation.expectedRevision) : L"none";
	return fingerprint;
}

class PreparedContext final {
public:
	PreparedContext(WorkspaceContextSnapshot snapshot, std::wstring key)
		: m_snapshot(std::move(snapshot)), m_fingerprint(std::move(key)) {}

	explicit PreparedContext(std::string failure) : m_failure(std::move(failure)) {}

	[[nodiscard]] bool Valid() const noexcept { return m_snapshot.has_value(); }
	[[nodiscard]] const WorkspaceContextSnapshot& Snapshot() const { return m_snapshot.value(); }
	[[nodiscard]] const std::wstring& Fingerprint() const & noexcept { return m_fingerprint; }
	[[nodiscard]] std::wstring Fingerprint() && noexcept { return std::move(m_fingerprint); }
	[[nodiscard]] std::string FailureReason() && noexcept { return std::move(m_failure); }

private:
	std::optional<WorkspaceContextSnapshot> m_snapshot;
	std::wstring m_fingerprint;
	std::string m_failure;
};

PreparedContext PrepareEmpty(const WorkspaceContextOperation& operation, std::uint64_t generation, std::wstring_view emptyWindowIdentity)
{
	auto fingerprint = OperationFingerprintPrefix(L"empty", operation);
	auto identity = MakeWorkspaceIdentity(EWorkspaceKind::Empty, emptyWindowIdentity, std::nullopt, {});
	if (!identity) {
		return PreparedContext("immutable empty-window identity is invalid");
	}
	return { { generation, 0, EWorkspaceKind::Empty, std::nullopt, {}, std::move(*identity) }, std::move(fingerprint) };
}

PreparedContext PrepareFolder(const SetFolderRequest& request, std::uint64_t generation, std::wstring_view emptyWindowIdentity)
{
	auto canonicalFolder = CanonicalizeUri(request.folderUri);
	if (!canonicalFolder || !IsBoundedExternalIdentifier(request.displayName)) {
		return PreparedContext("folder URI or display identifier exceeds the supported bounds");
	}
	auto fingerprint = OperationFingerprintPrefix(L"folder", request.operation);
	AppendIdentityPart(fingerprint, canonicalFolder->Key());
	AppendIdentityPart(fingerprint, request.displayName);
	if (!IsFolderUriConceptValid(canonicalFolder->Resource())) {
		return PreparedContext("folder URI must identify a non-empty path");
	}
	std::vector<std::wstring> folderKeys { canonicalFolder->Key() };
	auto identity = MakeWorkspaceIdentity(EWorkspaceKind::Folder, emptyWindowIdentity, std::nullopt, folderKeys);
	if (!identity) {
		return PreparedContext("folder identity exceeds the supported bounds");
	}
	return { { generation, 0, EWorkspaceKind::Folder, std::nullopt,
		{ { std::move(*canonicalFolder).Resource(), request.displayName } }, std::move(*identity) }, std::move(fingerprint) };
}

PreparedContext PrepareWorkspace(const SetWorkspaceRequest& request, std::uint64_t generation, std::wstring_view emptyWindowIdentity)
{
	if (request.folders.size() > kMaximumFolders) {
		return PreparedContext("workspace folder count exceeds the supported bound");
	}

	std::optional<CanonicalUri> configUri;
	if (request.workspaceConfigUri) {
		configUri = CanonicalizeUri(*request.workspaceConfigUri);
		if (!configUri) {
			return PreparedContext("workspace config URI exceeds the supported bounds");
		}
	}
	std::vector<CanonicalUri> folders;
	folders.reserve(request.folders.size());
	for (const auto& folder : request.folders) {
		auto canonical = CanonicalizeUri(folder.uri);
		if (!canonical || !IsBoundedExternalIdentifier(folder.displayName)) {
			return PreparedContext("workspace folder URI or display identifier exceeds the supported bounds");
		}
		folders.emplace_back(std::move(*canonical));
	}

	auto fingerprint = OperationFingerprintPrefix(L"workspace", request.operation);
	AppendIdentityPart(fingerprint, configUri ? configUri->Key() : std::wstring{});
	for (const auto& folder : folders) {
		AppendIdentityPart(fingerprint, folder.Key());
	}
	for (const auto& folder : request.folders) {
		AppendIdentityPart(fingerprint, folder.displayName);
	}
	if (!configUri || !IsWorkspaceConfigUriConceptValid(configUri->Resource())) {
		return PreparedContext("workspace requires a config URI with a non-empty path");
	}
	std::vector<std::wstring> folderKeys;
	folderKeys.reserve(folders.size());
	std::unordered_set<std::wstring_view> uniqueFolders;
	uniqueFolders.reserve(folders.size());
	std::vector<WorkspaceFolderDescriptor> descriptors;
	descriptors.reserve(folders.size());
	for (std::size_t index = 0; index < folders.size(); ++index) {
		if (!IsFolderUriConceptValid(folders[index].Resource())
			|| !uniqueFolders.emplace(folders[index].Key()).second) {
			return PreparedContext("workspace folders must be unique non-empty canonical URIs");
		}
		folderKeys.emplace_back(folders[index].Key());
		descriptors.emplace_back(std::move(folders[index]).Resource(), request.folders[index].displayName);
	}
	auto identity = MakeWorkspaceIdentity(EWorkspaceKind::Workspace, emptyWindowIdentity, configUri->Key(), folderKeys);
	if (!identity) {
		return PreparedContext("workspace identity exceeds the supported bounds");
	}
	return { { generation, 0, EWorkspaceKind::Workspace, std::move(*configUri).Resource(), std::move(descriptors), std::move(*identity) }, std::move(fingerprint) };
}

bool IsSameContext(const WorkspaceContextSnapshot& left, const WorkspaceContextSnapshot& right)
{
	if (left.Kind() != right.Kind() || left.IdentityKey() != right.IdentityKey() || left.WorkspaceConfigUri().has_value() != right.WorkspaceConfigUri().has_value()
		|| left.Folders().size() != right.Folders().size()) {
		return false;
	}
	if (left.WorkspaceConfigUri() && !platform::uri::UriIdentityService::IsEqual(*left.WorkspaceConfigUri(), *right.WorkspaceConfigUri())) {
		return false;
	}
	for (std::size_t index = 0; index < left.Folders().size(); ++index) {
		if (left.Folders()[index].displayName != right.Folders()[index].displayName
			|| !platform::uri::UriIdentityService::IsEqual(left.Folders()[index].uri, right.Folders()[index].uri)) {
			return false;
		}
	}
	return true;
}

} // namespace

struct CWorkspaceContextService::State final {
	State(std::wstring identity, std::uint64_t initialGeneration)
		: emptyWindowIdentity(std::move(identity)), generation(initialGeneration) {}

private:
	friend class CWorkspaceContextService;
	struct CompletedOperation final {
		const std::wstring fingerprint;
		const WorkspaceContextResult result;
	};

	static constexpr std::size_t kMaximumCompletedOperations = 1024;
	using Observers = detail::ChangeListeners<WorkspaceContextChange, WorkspaceContextListener, WorkspaceContextSubscription>;
	using Journal = std::map<std::string, CompletedOperation, std::less<>>;

	//! A transaction holds the model lock until its snapshot or queued
	//! change is complete. Notification delivery begins after the guard dies.
	[[nodiscard]] std::lock_guard<std::mutex> Lock() { return std::lock_guard(m_mutex); }

	[[nodiscard]] WorkspaceContextResult CurrentResultLocked(EWorkspaceContextOutcome outcome, std::string reason) const
	{
		return { outcome, snapshot.Revision(), std::move(reason), false, snapshot, std::nullopt };
	}

	[[nodiscard]] std::optional<WorkspaceContextResult> ReplayOrConflictLocked(
		std::string_view operationId, std::wstring_view fingerprint) const
	{
		const auto found = completedOperations.find(operationId);
		if (found == completedOperations.end()) return std::nullopt;
		if (found->second.fingerprint != fingerprint) {
			return CurrentResultLocked(EWorkspaceContextOutcome::Conflict,
				"operationId was already used for a different request");
		}
		// Replay the exact historical result without delivering another change.
		const auto& saved = found->second.result;
		return WorkspaceContextResult{ saved.outcome, saved.revision, saved.reason, true, saved.snapshot, std::nullopt };
	}

	void RememberLocked(const std::string& operationId, std::wstring fingerprint, const WorkspaceContextResult& result)
	{
		// Finish both allocations before evicting an older replay entry.
		const auto [entry, inserted] = completedOperations.try_emplace(operationId, std::move(fingerprint), result);
		if (!inserted) return;
		class Insertion final {
		public:
			Insertion(State& state, Journal::iterator position)
				: m_state(state), m_position(position) {}
			~Insertion() { if (!m_committed) m_state.completedOperations.erase(m_position); }
			void Commit() noexcept { m_committed = true; }
		private:
			State& m_state;
			const Journal::iterator m_position;
			bool m_committed{};
		} pending(*this, entry);
		completedOperationOrder.push_back(operationId);
		pending.Commit();
		while (completedOperationOrder.size() > kMaximumCompletedOperations) {
			completedOperations.erase(completedOperationOrder.front());
			completedOperationOrder.pop_front();
		}
	}

	[[nodiscard]] WorkspaceContextResult Apply(const WorkspaceContextOperation& operation, PreparedContext prepared)
	{
		bool shouldDrain = false;
		const auto result = [&]() -> WorkspaceContextResult {
			const auto lock = Lock();
			if (!prepared.Valid()) {
				return CurrentResultLocked(EWorkspaceContextOutcome::Failed, std::move(prepared).FailureReason());
			}
			if (const auto replay = ReplayOrConflictLocked(operation.operationId, prepared.Fingerprint())) return *replay;
			const auto finish = [&](EWorkspaceContextOutcome outcome, std::string reason) {
				auto rejected = CurrentResultLocked(outcome, std::move(reason));
				RememberLocked(operation.operationId, std::move(prepared).Fingerprint(), rejected);
				return rejected;
			};
			if (operation.expectedRevision && *operation.expectedRevision != snapshot.Revision()) {
				return finish(EWorkspaceContextOutcome::Conflict, "expectedRevision does not match the current context revision");
			}
			if (IsSameContext(snapshot, prepared.Snapshot())) {
				return finish(EWorkspaceContextOutcome::NotApplicable, "context already has the requested semantic value");
			}
			if (snapshot.Revision() == std::numeric_limits<std::uint64_t>::max()) {
				return finish(EWorkspaceContextOutcome::Failed, "context revision cannot advance without losing monotonicity");
			}

			const auto next = prepared.Snapshot().AtRevision(snapshot.Revision() + 1);
			const WorkspaceContextChange change{ next.Revision(), snapshot, next };
			const WorkspaceContextResult accepted{ EWorkspaceContextOutcome::Succeeded, next.Revision(), {}, false, next, change };
			RememberLocked(operation.operationId, std::move(prepared).Fingerprint(), accepted);
			snapshot = next;
			shouldDrain = observers->Enqueue(change);
			return accepted;
		}();
		if (shouldDrain) Observers::Drain(observers);
		return result;
	}

	const std::wstring emptyWindowIdentity;
	const std::uint64_t generation;
	WorkspaceContextSnapshot snapshot;
	Journal completedOperations;
	std::deque<std::string> completedOperationOrder;
	const std::shared_ptr<Observers> observers = std::make_shared<Observers>();
	std::mutex m_mutex;
};

WorkspaceContextSubscription::WorkspaceContextSubscription(WorkspaceContextSubscription&& other) noexcept
	: m_unsubscribe(std::exchange(other.m_unsubscribe, nullptr))
{
}

WorkspaceContextSubscription& WorkspaceContextSubscription::operator=(WorkspaceContextSubscription&& other) noexcept
{
	if (this != &other) {
		Reset();
		m_unsubscribe = std::exchange(other.m_unsubscribe, nullptr);
	}
	return *this;
}

void WorkspaceContextSubscription::Reset() noexcept
{
	// Disarm first, even if cleanup reenters Reset or throws.
	if (auto unsubscribe = std::exchange(m_unsubscribe, nullptr)) {
		(void)platform::foundation::CallbackBoundary::Try(unsubscribe);
	}
}

CWorkspaceContextService::CWorkspaceContextService(std::wstring emptyWindowIdentity, std::uint64_t generation)
	: m_state(std::make_shared<State>(std::move(emptyWindowIdentity), generation))
{
	if (generation == 0 || !IsBoundedExternalIdentifier(m_state->emptyWindowIdentity)) {
		throw std::invalid_argument("workspace context service requires a bounded non-empty empty-window identity and generation");
	}
	const auto prepared = PrepareEmpty({ "initial", std::nullopt }, generation, m_state->emptyWindowIdentity);
	if (!prepared.Valid()) {
		throw std::invalid_argument("workspace context service cannot build its empty workspace identity");
	}
	m_state->snapshot = prepared.Snapshot();
}

CWorkspaceContextService::~CWorkspaceContextService()
{
	m_state->observers->Close();
}

WorkspaceContextSnapshot CWorkspaceContextService::Snapshot() const
{
	const auto lock = m_state->Lock();
	return m_state->snapshot;
}

WorkspaceContextResult CWorkspaceContextService::SetEmpty(const WorkspaceContextOperation& operation)
{
	if (!IsBoundedOperationId(operation.operationId)) {
		const auto lock = m_state->Lock();
		return m_state->CurrentResultLocked(EWorkspaceContextOutcome::Failed, "operationId must be a bounded printable ASCII identifier");
	}
	const auto state = m_state;
	return state->Apply(operation, PrepareEmpty(operation, m_state->generation, m_state->emptyWindowIdentity));
}

WorkspaceContextResult CWorkspaceContextService::SetFolder(const SetFolderRequest& request)
{
	if (!IsBoundedOperationId(request.operation.operationId)) {
		const auto lock = m_state->Lock();
		return m_state->CurrentResultLocked(EWorkspaceContextOutcome::Failed, "operationId must be a bounded printable ASCII identifier");
	}
	const auto state = m_state;
	return state->Apply(request.operation, PrepareFolder(request, m_state->generation, m_state->emptyWindowIdentity));
}

WorkspaceContextResult CWorkspaceContextService::SetWorkspace(const SetWorkspaceRequest& request)
{
	if (!IsBoundedOperationId(request.operation.operationId)) {
		const auto lock = m_state->Lock();
		return m_state->CurrentResultLocked(EWorkspaceContextOutcome::Failed, "operationId must be a bounded printable ASCII identifier");
	}
	const auto state = m_state;
	return state->Apply(request.operation, PrepareWorkspace(request, m_state->generation, m_state->emptyWindowIdentity));
}

WorkspaceContextSubscription CWorkspaceContextService::ObserveChanges(WorkspaceContextListener listener)
{
	return m_state->observers->Observe(std::move(listener));
}

} // namespace config
