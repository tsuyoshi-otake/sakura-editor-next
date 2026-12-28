/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <array>
#include <coroutine>
#include <cstddef>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace platform::foundation {

//! Synchronous fault containment for platform callbacks. No queue, allocation,
//! ownership transfer or retry. The caller owns the failure policy and cleanup.
//! Run the fallback in the active exception handler, after unwinding the action.
//! A throwing fallback propagates to its caller, as it would in a handler.
class CallbackBoundary final {
	// Only the entry point and a pointer cross the coroutine boundary.
	// The action, fallback and typed result live in the caller on this thread.
	using Entry = void(*)(void*, bool);
	// The caller owns the writable stack storage and the immutable dispatch
	// descriptor. No allocation or coroutine may outlive that stack frame.
	using Frame = std::array<std::byte, 256>;
	struct Call final {
		Call(void* context, Entry entry, Frame& frame) noexcept
			: state(context), dispatch(entry), storage(frame) {}

		void* const state;
		const Entry dispatch;
		Frame& storage;
	};

	// A promise owns the single terminal transition on exceptional completion.
	// No awaitable escapes Invoke. The handle destroys the frame on both normal
	// and exceptional return, including when the failure policy itself throws.
	class Invocation final {
	public:
		struct promise_type final {
			explicit promise_type(const Call& invocation) noexcept : call(invocation) {}
			static void* operator new(std::size_t size, const Call& call) noexcept
			{
				return size <= call.storage.size() ? call.storage.data() : nullptr;
			}
			static void operator delete(void*, std::size_t) noexcept {}
			static Invocation get_return_object_on_allocation_failure() noexcept { return Invocation{}; }
			Invocation get_return_object() noexcept { return Invocation{ Handle::from_promise(*this) }; }
			static std::suspend_always initial_suspend() noexcept { return {}; }
			static std::suspend_always final_suspend() noexcept { return {}; }
			static void return_void() noexcept {}
			void unhandled_exception() const { call.dispatch(call.state, false); }

		private:
			const Call& call;
		};
		~Invocation() { if (handle) handle.destroy(); }
		Invocation(const Invocation&) = delete;
		Invocation& operator=(const Invocation&) = delete;
		void Run(const Call& call) const
		{
			if (handle) {
				handle.resume();
				return;
			}
			// The failure callback is entitled to an active exception even
			// if a toolchain cannot fit its frame in the available storage.
			try {
				throw std::bad_alloc{};
			}
			catch (const std::bad_alloc&) {
				call.dispatch(call.state, false);
			}
		}

	private:
		using Handle = std::coroutine_handle<promise_type>;
		explicit Invocation(Handle current = {}) noexcept : handle(current) {}
		Handle handle;
	};

	static Invocation Start(const Call& call)
	{
		call.dispatch(call.state, true);
		co_return;
	}

	template<class Function>
	static void Execute(Function& function)
	{
		alignas(std::max_align_t) Frame storage;
		const Call call{ std::addressof(function),
			[](void* state, bool run) { (*static_cast<Function*>(state))(run); }, storage };
		Start(call).Run(call);
	}
public:
	template<class Action, class Failure>
	static auto Invoke(Action&& action, Failure&& failure)
		noexcept(noexcept(failure())) -> decltype(action())
	{
		using Result = decltype(action());
		static_assert(std::is_same_v<Result, decltype(failure())>);
		if constexpr (noexcept(action())) {
			return action();
		}
		else if constexpr (std::is_void_v<Result>) {
			auto invoke = [&](bool run) { run ? action() : failure(); };
			Execute(invoke);
		}
		else if constexpr (std::is_reference_v<Result>) {
			std::remove_reference_t<Result>* result = nullptr;
			auto invoke = [&](bool run) {
				auto&& ref = run ? action() : failure();
				result = std::addressof(ref);
			};
			Execute(invoke);
			return static_cast<Result>(*result);
		}
		else {
			static_assert(std::is_nothrow_move_constructible_v<Result>);
			std::optional<Result> result;
			auto invoke = [&](bool run) { result.emplace(run ? action() : failure()); };
			Execute(invoke);
			return std::move(*result);
		}
	}

	//! Use for void actions whose caller needs only success or failure.
	template<class Action>
	[[nodiscard]] static bool Try(Action&& action) noexcept
	{
		bool success = true;
		Invoke([&] { action(); }, [&]() noexcept { success = false; });
		return success;
	}
};

} // namespace platform::foundation
