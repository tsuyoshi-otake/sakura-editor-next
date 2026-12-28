/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "workbench/WorkerRetirementService.h"

namespace markdown {

//! Preview workers retire only jthreads. The shared service owns all slots,
//! generation checks and joins, and starts on the first operation.
class MarkdownPreviewWorkerRetirement final {
public:
	MarkdownPreviewWorkerRetirement() = delete;
	using Reservation = workbench::WorkerRetirementService::Reservation;

	[[nodiscard]] static std::optional<Reservation> TryReserve() noexcept
	{
		return workbench::WorkerRetirementService::Instance().TryReserve();
	}

	template <typename Lifetime>
	static workbench::WorkerRetirementStatus Retire(std::jthread&& worker,
		Reservation&& reservation, std::shared_ptr<Lifetime> lifetime) noexcept
	{
		return workbench::WorkerRetirementService::Instance().Retire(
			std::move(worker), std::move(reservation), std::move(lifetime));
	}

	[[nodiscard]] static std::size_t ReservedOrPendingCount() noexcept
	{
		return workbench::WorkerRetirementService::Instance().ReservedOrPendingCount();
	}
};

} // namespace markdown
