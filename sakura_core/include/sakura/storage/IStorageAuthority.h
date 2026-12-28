/*! @file
	@brief Control-owned lifecycle port for an authoritative storage service.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <sakura/storage/IStorageService.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace platform::storage {

//! The bounded replay window is part of the storage protocol contract.
inline constexpr std::size_t kMaximumStorageCompletedOperations = 4096;

enum class EStorageAuthorityOpenStatus : std::uint8_t {
	Opened,
	AlreadyOpen,
	InvalidArgument,
	WriterBusy,
	IoError,
	CorruptData,
	UnsupportedFormat,
	GenerationRollback,
	OrphanedState,
};

//! Persisted state presence is part of the open receipt, including on
//! corrupt data or generation rollback. It never follows from success alone.
class StorageAuthorityOpenResult final {
public:
	StorageAuthorityOpenResult() noexcept : StorageAuthorityOpenResult(EStorageAuthorityOpenStatus::IoError) {}
	explicit StorageAuthorityOpenResult(EStorageAuthorityOpenStatus status) noexcept
		: StorageAuthorityOpenResult(status, {}) {}
	StorageAuthorityOpenResult(EStorageAuthorityOpenStatus status,
		std::string diagnostic, bool found = false) noexcept
		: m_status(status), m_diagnostic(std::move(diagnostic)), m_persistedStateFound(found) {}

	[[nodiscard]] EStorageAuthorityOpenStatus Status() const noexcept { return m_status; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] bool PersistedStateFound() const noexcept { return m_persistedStateFound; }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == EStorageAuthorityOpenStatus::Opened
			|| m_status == EStorageAuthorityOpenStatus::AlreadyOpen;
	}

private:
	EStorageAuthorityOpenStatus m_status;
	std::string m_diagnostic;
	bool m_persistedStateFound;
};

/*! @brief Control-owned lifecycle port for a stateful authoritative store.

	The authority owns its worker/queue/OS handles and must reach a terminal
	closed state before the composition root releases its last reference. The
	port deliberately exposes no file format, writer lock, or platform I/O seam;
	those belong to the selected implementation at the Control composition root.
*/
class IStorageAuthority : public IStorageService {
public:
	~IStorageAuthority() override = default;

	[[nodiscard]] virtual StorageAuthorityOpenResult Open() = 0;
	virtual void Close() noexcept = 0;
	[[nodiscard]] virtual bool IsOpen() const noexcept = 0;
};

} // namespace platform::storage
