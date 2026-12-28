/*! @file
 * @brief Control-platform composition adapter for workbench layout persistence.
 */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/controlipc/EditorControlPlatformRuntime.h"
#include "workbench/layout/IWorkbenchLayoutMementoStore.h"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

//! Composition-root adapter; the workbench sees only IWorkbenchLayoutMementoStore.
namespace workbench::layout {

/*! 
	@brief Narrow test seam around the existing editor control-platform facade.

	Production construction binds these operations to one
	CEditorControlPlatformRuntime. The seam deliberately has no file or endpoint
	access, so tests can cover persistence terminal behavior without IPC.
*/
struct ControlPlatformWorkbenchLayoutMementoStoreDependencies final {
	std::function<platform::controlipc::EditorControlStorageCacheCoordinateResult()> storageCacheCoordinates;
	std::function<std::optional<platform::storage::StorageEntry>(const platform::storage::StorageAddress&)> find;
	std::function<platform::controlipc::EditorControlStorageApplyResult(
		const platform::storage::StorageMutationRequest&)> apply;
	std::function<std::string()> operationIdFactory;
};

} // namespace workbench::layout

//! Control-platform composition adapter kept global to match the other _main owners.
class CControlPlatformWorkbenchLayoutMementoStore final : public workbench::layout::IWorkbenchLayoutMementoStore {
public:
	CControlPlatformWorkbenchLayoutMementoStore(
		platform::controlipc::CEditorControlPlatformRuntime& runtime, std::string canonicalProfileId);
	CControlPlatformWorkbenchLayoutMementoStore(
		std::string canonicalProfileId, workbench::layout::ControlPlatformWorkbenchLayoutMementoStoreDependencies dependencies);

	[[nodiscard]] workbench::layout::WorkbenchLayoutMementoLoadResult Load() override;
	[[nodiscard]] workbench::layout::WorkbenchLayoutMementoSaveResult Save(
		const workbench::layout::WorkbenchLayoutStateSnapshot& snapshot) override;

private:
	// The canonical payload and the revision at which it is valid belong
	// to the same observation. Only an accepted CAS can advance that pair.
	class CapturedState final {
	public:
		explicit CapturedState(platform::controlipc::EditorControlStorageCacheCoordinates coordinates,
			std::optional<std::string> payload = {}) noexcept
			: m_coordinates(std::move(coordinates)), m_payload(std::move(payload)) {}
		[[nodiscard]] bool Matches(const std::string& payload) const noexcept { return m_payload && *m_payload == payload; }
		[[nodiscard]] std::uint64_t Revision() const noexcept { return m_coordinates.StorageRevision(); }
		void RecordCommit(const platform::controlipc::EditorControlStorageApplyResult& result, std::string payload) noexcept
		{
			if (!result.Succeeded()) return;
			m_coordinates.Observe(result);
			m_payload = std::move(payload);
		}

	private:
		platform::controlipc::EditorControlStorageCacheCoordinates m_coordinates;
		std::optional<std::string> m_payload;
	};

	[[nodiscard]] std::optional<platform::storage::StorageAddress> Address() const noexcept;
	[[nodiscard]] bool HasUsableDependencies() const noexcept;
	[[nodiscard]] workbench::layout::WorkbenchLayoutMementoLoadResult CoordinateFailure(
		const platform::controlipc::EditorControlStorageCacheCoordinateResult& result) const;

	const std::string m_canonicalProfileId;
	const workbench::layout::ControlPlatformWorkbenchLayoutMementoStoreDependencies m_dependencies;
	// Load establishes the writer's CAS revision. Keep Save and its one
	// bounded replay serialized with Load until the revision is committed.
	std::mutex m_mutex;
	std::optional<CapturedState> m_captured;
	//! Sticky until this adapter is discarded: corrupt durable data must not be overwritten.
	bool m_invalidStoredMemento = false;
};
