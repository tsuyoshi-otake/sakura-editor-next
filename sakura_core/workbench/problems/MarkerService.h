/*! @file
 * @brief Pure, owner-fenced marker and Problems snapshot service.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "platform/foundation/ListenerRegistry.h"
#include <sakura/uri/UriIdentity.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <tuple>
#include <utility>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace workbench::problems {

//! A reloaded extension receives a new generation; an older generation can never replace its markers.
class MarkerOwner final {
public:
	MarkerOwner() = default;
	MarkerOwner(std::string id, std::uint64_t generation) noexcept
		: m_id(std::move(id)), m_generation(generation) {}

	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] bool operator==(const MarkerOwner& other) const noexcept
	{
		return m_generation == other.m_generation && m_id == other.m_id;
	}

private:
	std::string m_id;
	std::uint64_t m_generation{};
};

//! One key for both the collection registry and deterministic Problems ordering.
class MarkerCollectionIdentity final {
public:
	MarkerCollectionIdentity() = default;
	MarkerCollectionIdentity(MarkerOwner owner, std::string id) noexcept
		: m_owner(std::move(owner)), m_id(std::move(id)) {}

	[[nodiscard]] const MarkerOwner& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] bool operator==(const MarkerCollectionIdentity& other) const noexcept
	{
		return m_owner == other.m_owner && m_id == other.m_id;
	}
	[[nodiscard]] bool operator<(const MarkerCollectionIdentity& other) const noexcept
	{
		if (m_owner.Id() != other.m_owner.Id()) return m_owner.Id() < other.m_owner.Id();
		if (m_owner.Generation() != other.m_owner.Generation()) return m_owner.Generation() < other.m_owner.Generation();
		return m_id < other.m_id;
	}

private:
	MarkerOwner m_owner;
	std::string m_id;
};

//! Zero-based, half-open text coordinates. A marker cannot span backwards.
struct MarkerRange final {
	std::uint32_t startLine{};
	std::uint32_t startColumn{};
	std::uint32_t endLine{};
	std::uint32_t endColumn{};

	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] constexpr std::array<std::uint32_t, 4> Coordinates() const noexcept
	{
		return { startLine, startColumn, endLine, endColumn };
	}
	[[nodiscard]] constexpr bool operator==(const MarkerRange& other) const noexcept
	{
		return Coordinates() == other.Coordinates();
	}
};

enum class EMarkerSeverity : std::uint8_t {
	Error = 0,
	Warning = 1,
	Information = 2,
	Hint = 3,
};

//! VS Code's IRelatedInformation: a secondary location attached to one marker.
class ProblemRelatedInformation final {
public:
	ProblemRelatedInformation(platform::uri::Uri resource, MarkerRange range, std::string message)
		: m_resource(std::move(resource)), m_range(range), m_message(std::move(message)) {}

	[[nodiscard]] const platform::uri::Uri& Resource() const noexcept { return m_resource; }
	[[nodiscard]] const MarkerRange& Range() const noexcept { return m_range; }
	[[nodiscard]] const std::string& Message() const noexcept { return m_message; }
	[[nodiscard]] bool operator==(const ProblemRelatedInformation& other) const noexcept
	{
		return m_range == other.m_range && m_message == other.m_message
			&& m_resource.Scheme() == other.m_resource.Scheme()
			&& m_resource.HasAuthority() == other.m_resource.HasAuthority()
			&& m_resource.Authority() == other.m_resource.Authority()
			&& m_resource.Path() == other.m_resource.Path()
			&& m_resource.Query() == other.m_resource.Query()
			&& m_resource.Fragment() == other.m_resource.Fragment();
	}

private:
	platform::uri::Uri m_resource;
	MarkerRange m_range;
	std::string m_message;
};

//! Value copied at the API boundary; no document, HWND, transport, or I/O handle escapes into the model.
class ProblemMarker final {
public:
	ProblemMarker(MarkerRange range, EMarkerSeverity severity, std::string message)
		: ProblemMarker(range, severity, std::move(message), {}, {}, {}) {}
	ProblemMarker(MarkerRange range, EMarkerSeverity severity, std::string message,
		std::optional<std::string> code, std::optional<std::string> source,
		std::vector<ProblemRelatedInformation> related)
		: m_range(range), m_severity(severity), m_message(std::move(message)),
		  m_code(std::move(code)), m_source(std::move(source)), m_related(std::move(related)) {}

	[[nodiscard]] const MarkerRange& Range() const noexcept { return m_range; }
	[[nodiscard]] EMarkerSeverity Severity() const noexcept { return m_severity; }
	[[nodiscard]] const std::string& Message() const noexcept { return m_message; }
	[[nodiscard]] const std::optional<std::string>& Code() const noexcept { return m_code; }
	[[nodiscard]] const std::optional<std::string>& Source() const noexcept { return m_source; }
	[[nodiscard]] const std::vector<ProblemRelatedInformation>& RelatedInformation() const noexcept { return m_related; }

	//! Secondary locations affect content equality, but never move the main diagnostic.
	[[nodiscard]] bool Before(const ProblemMarker& other) const noexcept
	{
		if (m_range != other.m_range) return m_range.Coordinates() < other.m_range.Coordinates();
		return std::tie(m_severity, m_source, m_code, m_message)
			< std::tie(other.m_severity, other.m_source, other.m_code, other.m_message);
	}
	[[nodiscard]] bool operator==(const ProblemMarker& other) const noexcept
	{
		return m_range == other.m_range && m_severity == other.m_severity && m_message == other.m_message
			&& m_code == other.m_code && m_source == other.m_source && m_related == other.m_related;
	}

private:
	MarkerRange m_range;
	EMarkerSeverity m_severity;
	std::string m_message;
	std::optional<std::string> m_code;
	std::optional<std::string> m_source;
	std::vector<ProblemRelatedInformation> m_related;
};

struct ReplaceMarkersRequest final {
	const MarkerCollectionIdentity collection{};
	const platform::uri::Uri resource;
	const std::optional<std::uint64_t> expectedRevision{};
	const std::vector<ProblemMarker> markers{};
};

struct DeleteMarkersRequest final {
	const MarkerCollectionIdentity collection{};
	const platform::uri::Uri resource;
	const std::optional<std::uint64_t> expectedRevision{};
};

//! Value request for the VS Code DiagnosticCollection.clear() equivalent.
struct ClearCollectionRequest final {
	const MarkerCollectionIdentity collection{};
	const std::optional<std::uint64_t> expectedRevision{};
};

struct DisposeMarkerOwnerRequest final {
	const MarkerOwner owner{};
	const std::optional<std::uint64_t> expectedRevision{};
};

enum class EMarkerOperationStatus : std::uint8_t {
	Replaced,
	Deleted,
	CollectionCleared,
	OwnerDisposed,
	Stopped,
	AlreadyStopped,
	NotApplicable,
	InvalidOwner,
	InvalidCollection,
	InvalidResource,
	InvalidMarker,
	//! The service retains a bounded owner-generation fence for every unique owner ID.
	MaximumOwnersExceeded,
	MaximumCollectionsExceeded,
	MaximumResourcesExceeded,
	MaximumMarkersExceeded,
	MaximumPayloadExceeded,
	StaleGeneration,
	StaleRevision,
	RevisionExhausted,
};

struct MarkerOperationResult final {
	EMarkerOperationStatus status{ EMarkerOperationStatus::NotApplicable };
	std::uint64_t revision{};
	bool callbackDrainDeferred{};

	[[nodiscard]] bool Succeeded() const noexcept;
};

struct ProblemsSnapshotQuery final {
	const std::optional<platform::uri::Uri> resource{};
	const std::optional<MarkerOwner> owner{};
	const std::optional<MarkerCollectionIdentity> collection{};
	//! Includes Error through this severity, using VS Code's severity ordering.
	const std::optional<EMarkerSeverity> maximumSeverity{};
};

class ProblemResourceSnapshot final {
public:
	ProblemResourceSnapshot(platform::uri::Uri resource, MarkerCollectionIdentity collection,
		std::vector<ProblemMarker> markers)
		: m_resource(std::move(resource)), m_collection(std::move(collection)), m_markers(std::move(markers)) {}
	[[nodiscard]] const platform::uri::Uri& Resource() const noexcept { return m_resource; }
	[[nodiscard]] const MarkerCollectionIdentity& Collection() const noexcept { return m_collection; }
	[[nodiscard]] const std::vector<ProblemMarker>& Markers() const noexcept { return m_markers; }
private:
	platform::uri::Uri m_resource;
	MarkerCollectionIdentity m_collection;
	std::vector<ProblemMarker> m_markers;
};

//! Resources, collections, and markers are returned in a deterministic Problems ordering.
class ProblemsSnapshot final {
public:
	ProblemsSnapshot() = default;
	ProblemsSnapshot(std::uint64_t revision, bool stopped, std::uint64_t dropped,
		std::vector<ProblemResourceSnapshot> resources) noexcept
		: m_revision(revision), m_stopped(stopped), m_dropped(dropped), m_resources(std::move(resources)) {}

	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool Stopped() const noexcept { return m_stopped; }
	[[nodiscard]] std::uint64_t DroppedNotificationCount() const noexcept { return m_dropped; }
	[[nodiscard]] const std::vector<ProblemResourceSnapshot>& Resources() const noexcept { return m_resources; }

private:
	std::uint64_t m_revision{};
	bool m_stopped{};
	std::uint64_t m_dropped{};
	std::vector<ProblemResourceSnapshot> m_resources;
};

enum class EMarkerChangeKind : std::uint8_t {
	Replaced,
	Deleted,
	CollectionCleared,
	OwnerDisposed,
};

class MarkerChange final {
public:
	MarkerChange(std::uint64_t sequence, EMarkerChangeKind event, MarkerOwner owner,
		std::optional<MarkerCollectionIdentity> collection, std::optional<platform::uri::Uri> resource)
		: revision(sequence), kind(event), m_owner(std::move(owner)), m_collection(std::move(collection)),
		  m_resource(std::move(resource)) {}

	const std::uint64_t revision;
	const EMarkerChangeKind kind;
	[[nodiscard]] const MarkerOwner& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const std::optional<MarkerCollectionIdentity>& Collection() const noexcept { return m_collection; }
	[[nodiscard]] const std::optional<platform::uri::Uri>& Resource() const noexcept { return m_resource; }

private:
	MarkerOwner m_owner;
	std::optional<MarkerCollectionIdentity> m_collection;
	std::optional<platform::uri::Uri> m_resource;
};

using MarkerSubscriptionId = std::uint64_t;
using MarkerChangeListener = std::function<void(const MarkerChange&)>;

enum class EMarkerSubscriptionStatus : std::uint8_t {
	Subscribed,
	Stopped,
	InvalidListener,
	SubscriptionLimitExceeded,
	RevisionExhausted,
};

//! The caller owns the registration. Reset prevents future snapshots of this
//! listener. A dispatch that already acquired a batch may still complete.
class IMarkerSubscription {
public:
	virtual ~IMarkerSubscription() = default;
};
using MarkerSubscription = std::unique_ptr<IMarkerSubscription>;

class MarkerSubscriptionResult final {
public:
	explicit MarkerSubscriptionResult(EMarkerSubscriptionStatus failure) noexcept : status(failure) {}
	explicit MarkerSubscriptionResult(MarkerSubscription subscription) noexcept
		: status(subscription ? EMarkerSubscriptionStatus::Subscribed : EMarkerSubscriptionStatus::SubscriptionLimitExceeded)
		, m_subscription(std::move(subscription)) {}

	const EMarkerSubscriptionStatus status;
	[[nodiscard]] MarkerSubscription Take() && noexcept { return std::move(m_subscription); }

private:
	MarkerSubscription m_subscription;
};

//! Lifetime limits for the pure marker authority. Disposed owner IDs remain counted so a late
//! callback can never resurrect their fenced generation; hosts must create a new service after
//! reaching this explicit lifetime capacity.
struct MarkerServiceLimits final {
	std::size_t maximumOwners{ 128U };
};

/*!
	@brief Thread-safe, IMarkerService-shaped storage for diagnostics.

	`Replace` is atomic per collection/resource. An empty marker vector means an
	explicit clear and returns `Deleted`. Invalid, stale, and oversized requests
	leave the last accepted marker state unchanged. The class is intentionally a
	pure model; composition owns any extension RPC, document conversion, Problems
	view, and native-window integration.
*/
class MarkerService final {
public:
	explicit MarkerService(MarkerServiceLimits limits = {});
	~MarkerService();
	MarkerService(const MarkerService&) = delete;
	MarkerService& operator=(const MarkerService&) = delete;

	[[nodiscard]] MarkerOperationResult Replace(const ReplaceMarkersRequest& request);
	[[nodiscard]] MarkerOperationResult Delete(const DeleteMarkersRequest& request);
	//! Atomically removes every resource belonging to exactly one collection.
	[[nodiscard]] MarkerOperationResult ClearCollection(const ClearCollectionRequest& request);
	[[nodiscard]] MarkerOperationResult DisposeOwner(const DisposeMarkerOwnerRequest& request);
	//! External callers wait for an active listener dispatch; a reentrant listener Stop returns deferred.
	//! A listener borrows this service and must not destroy it from inside the callback.
	[[nodiscard]] MarkerOperationResult Stop() noexcept;
	[[nodiscard]] std::uint64_t Revision() const noexcept;
	[[nodiscard]] ProblemsSnapshot Snapshot(const ProblemsSnapshotQuery& query = {}) const;
	//! Retain the result or take the registration. Either may outlive this service.
	[[nodiscard]] MarkerSubscriptionResult Observe(MarkerChangeListener listener);

	[[nodiscard]] static bool IsValidStableId(std::string_view value) noexcept;
	//! Marker producers, queries and views must agree on resource identity.
	//! Linux authorities and drive-like path components retain their exact case.
	[[nodiscard]] static std::wstring ResourceKey(const platform::uri::Uri& resource);

private:
	[[nodiscard]] MarkerOperationResult ResultLocked(EMarkerOperationStatus status) const noexcept;
	[[nodiscard]] bool IsStopped() const noexcept;
	[[nodiscard]] bool IsExpectedRevisionCurrentLocked(const std::optional<std::uint64_t>& expectedRevision) const noexcept;
	[[nodiscard]] bool CanAdvanceRevisionLocked() const noexcept;
	void AdvanceRevisionLocked() noexcept;
	void RemoveOwnerDataLocked(const MarkerOwner& owner) noexcept;
	[[nodiscard]] bool EraseResourceLocked(const MarkerCollectionIdentity& collection, const std::wstring& resourceKey);
	[[nodiscard]] bool EnqueueNotificationLocked(EMarkerChangeKind kind, const MarkerOwner& owner,
		const MarkerCollectionIdentity* collection, const platform::uri::Uri* resource) noexcept;
	void DrainNotifications() noexcept;
	[[nodiscard]] bool WaitForNotificationDrain() noexcept;
	[[nodiscard]] bool IsNotificationDispatchThreadLocked() const noexcept;
	static void SaturatingIncrement(std::uint64_t& value) noexcept;

	using ListenerRegistry = platform::foundation::ListenerRegistry<
		MarkerSubscriptionId, MarkerChangeListener, IMarkerSubscription>;
	class Model;
	class Delivery;
	const std::unique_ptr<Model> m_model;
	const std::unique_ptr<Delivery> m_delivery;
};

} // namespace workbench::problems
