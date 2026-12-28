/*!
    @file TerminalNativeFrameBridge.h
    @brief Lifetime-fenced bridge from terminal viewports to the frame runtime.
*/
#pragma once

#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/rendering/FramePresentationOwner.h"

#include <functional>
#include <cstdint>
#include <memory>
#include <atomic>
#include <utility>

namespace terminal {

//! A small, lifetime-fenced adapter used by terminal viewports.
//!
//! CTerminalWnd can outlive a frame-runtime owner during window teardown and
//! its CPU publisher can finish on a reaper thread.  The callbacks therefore
//! never capture a raw runtime pointer directly: the composition root owns one
//! shared bridge, closes it before retiring the runtime, and every callback is
//! invoked under this bridge's close fence.  The callbacks themselves must be
//! nonblocking runtime mailbox operations; GPU work remains on the runtime's
//! presentation-owner thread.
class TerminalNativeFrameBridge final {
public:
	//! The callbacks enqueue work. Delivered means the callback returned
	//! normally, not that the runtime has presented the frame.
	enum class Delivery : std::uint8_t {
		Delivered,
		Unbound,
		Closed,
		InvalidFrame,
		CallbackFailed,
	};

	using RegistrationCallback = std::function<void(
		const workbench::rendering::FrameNativeSurfaceRegistration&)>;
	using UpdateCallback = RegistrationCallback;
	using CloseCallback = std::function<void(
		workbench::rendering::FrameSurfaceId, std::uint64_t)>;
	using SubmitCallback = std::function<void(
		std::shared_ptr<const workbench::rendering::FrameNativeSurfaceFrame>)>;

	TerminalNativeFrameBridge(
		RegistrationCallback registerSurface,
		UpdateCallback updateSurface,
		CloseCallback closeSurface,
		SubmitCallback submitFrame)
		: m_callbacks(std::make_shared<const Callbacks>(
			std::move(registerSurface), std::move(updateSurface),
			std::move(closeSurface), std::move(submitFrame)))
	{
	}

	TerminalNativeFrameBridge(const TerminalNativeFrameBridge&) = delete;
	TerminalNativeFrameBridge& operator=(const TerminalNativeFrameBridge&) = delete;

	//! The cadence source owns this observation.  A bridge starts at epoch one
	//! so a terminal can publish before the first cadence callback, and the
	//! composition root advances it whenever FrameCadenceSource observes a new
	//! display epoch.  This is metadata only; it never schedules a frame.
	void SetDisplayEpoch(const std::uint64_t epoch) noexcept
	{
		if (epoch != 0) m_displayEpoch.store(epoch, std::memory_order_release);
	}

	[[nodiscard]] std::uint64_t DisplayEpoch() const noexcept
	{
		const auto epoch = m_displayEpoch.load(std::memory_order_acquire);
		return epoch == 0 ? 1 : epoch;
	}

	//! The runtime owner closes the whole bridge after all panes detach.
	//! Acquiring the callback snapshot admits a delivery. Close withdraws that
	//! snapshot for future calls without waiting for a delivery already in
	//! progress. Its last caller releases the captures, even on reentrant close.
	void Close() noexcept
	{
		m_callbacks.store({}, std::memory_order_release);
	}

	Delivery Register(const workbench::rendering::FrameNativeSurfaceRegistration& registration) noexcept
	{
		return Dispatch(&Callbacks::registerSurface, registration);
	}

	Delivery Update(const workbench::rendering::FrameNativeSurfaceRegistration& registration) noexcept
	{
		return Dispatch(&Callbacks::updateSurface, registration);
	}

	//! Withdrawing one viewport leaves other panes on this bridge active.
	Delivery CloseSurface(
		const workbench::rendering::FrameSurfaceId surfaceId,
		const std::uint64_t surfaceLifetimeEpoch) noexcept
	{
		return Dispatch(&Callbacks::closeSurface, surfaceId, surfaceLifetimeEpoch);
	}

	Delivery Submit(std::shared_ptr<const workbench::rendering::FrameNativeSurfaceFrame> frame) noexcept
	{
		if (!frame) return Delivery::InvalidFrame;
		return Dispatch(&Callbacks::submitFrame, std::move(frame));
	}

private:
	struct Callbacks final {
		Callbacks(RegistrationCallback registerSurface,
			UpdateCallback updateSurface, CloseCallback closeSurface,
			SubmitCallback submitFrame) noexcept
			: registerSurface(std::move(registerSurface))
			, updateSurface(std::move(updateSurface))
			, closeSurface(std::move(closeSurface))
			, submitFrame(std::move(submitFrame))
		{
		}
		const RegistrationCallback registerSurface;
		const UpdateCallback updateSurface;
		const CloseCallback closeSurface;
		const SubmitCallback submitFrame;
	};

	template<class Callback, class... Args>
	[[nodiscard]] Delivery Dispatch(Callback Callbacks::*member, Args&&... args) const noexcept
	{
		const auto callbacks = m_callbacks.load(std::memory_order_acquire);
		if (!callbacks) return Delivery::Closed;
		const auto& callback = callbacks.get()->*member;
		if (!callback) return Delivery::Unbound;
		return platform::foundation::CallbackBoundary::Try([&] {
			callback(std::forward<Args>(args)...);
		}) ? Delivery::Delivered : Delivery::CallbackFailed;
	}

	std::atomic<std::shared_ptr<const Callbacks>> m_callbacks;
	std::atomic<std::uint64_t> m_displayEpoch{ 1 };
};

using TerminalNativeFrameBridgePtr = std::shared_ptr<TerminalNativeFrameBridge>;

} // namespace terminal
