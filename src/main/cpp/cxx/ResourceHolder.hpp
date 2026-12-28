/*!	@file */
/*
	Copyright (C) 2025, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */

#ifndef SAKURA_RESOURCEHOLDER_0BDC8DF8_F2AC_486F_8BF7_FD7E5D1B76DE_H_
#define SAKURA_RESOURCEHOLDER_0BDC8DF8_F2AC_486F_8BF7_FD7E5D1B76DE_H_
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>

#include "cxx/type_of_Nth_arg.hpp"

namespace cxx {

/*!
 * 解放関数の最後の引数が所有するハンドル。先行引数は解放時に渡すコンテキスト。
 * DeleteObject のように複数の型を受け取る関数には、具体的なハンドル型を指定できる。
 */
template<auto Deleter, typename T = type_of_last_arg<decltype(Deleter)>>
	requires std::is_convertible_v<T, type_of_last_arg<decltype(Deleter)>>
struct ResourceHolder
{
	using FuncDecl = decltype(Deleter);
	static_assert(std::is_function_v<std::remove_pointer_t<FuncDecl>>, "Expected a release function pointer.");
	static_assert(size_of_args<FuncDecl> >= 1, "Deleter must have at least 1 argument.");
	static_assert(std::is_pointer_v<type_of_last_arg<FuncDecl>>, "Deleter's last argument must be a pointer type.");

	using resource_type = T;
	static_assert(std::is_pointer_v<resource_type>, "Resource must be a pointer type.");

	static constexpr std::size_t bound_count = size_of_args<FuncDecl> - 1;

	template<std::size_t... I>
	static auto make_bound_types(std::index_sequence<I...>) -> std::tuple<type_of_Nth_arg<I, FuncDecl>...>;

	using bound_indices = std::make_index_sequence<bound_count>;
	using bound_tuple_t = decltype(make_bound_types(bound_indices{}));

	class Releaser
	{
	public:
		Releaser() = default;
		explicit Releaser(bound_tuple_t context) noexcept : m_bound(std::move(context)) {}

		void operator()(resource_type p) const noexcept
		{
			if (p) Release(p, bound_indices{});
		}

	private:
		friend struct ResourceHolder;
		template<std::size_t... I>
		void Release(resource_type p, std::index_sequence<I...>) const noexcept
		{
			(void)std::invoke(Deleter, std::get<I>(m_bound)..., p);
		}

		bound_tuple_t m_bound{};
	};

	using holder_type = std::unique_ptr<std::remove_pointer_t<resource_type>, Releaser>;
	using Me = ResourceHolder<Deleter, T>;

	using pointer = resource_type;
	using element_type = std::remove_pointer_t<pointer>;

	//! Adopting a raw handle transfers responsibility for releasing it.
	explicit ResourceHolder(resource_type t) noexcept requires (0 == bound_count)
		: m_Holder(t, Releaser{})
	{
	}

	template<typename... Bound>
	explicit ResourceHolder(Bound&&... bound) noexcept
		requires (sizeof...(Bound) == bound_count && std::is_constructible_v<bound_tuple_t, Bound&&...>)
		: m_Holder(nullptr, Releaser{ bound_tuple_t{ std::forward<Bound>(bound)... } })
	{
	}

	ResourceHolder(const Me&) = delete;
	Me& operator=(const Me&) = delete;

	ResourceHolder(Me&& other) noexcept = default;
	Me& operator=(Me&& rhs) noexcept = default;

	//! ハンドルを解放・交換せず、次の解放に使うコンテキストだけを更新する。
	template<typename... Bound>
	void updateBound(Bound&&... bound) noexcept
		requires (sizeof...(Bound) == bound_count && std::is_constructible_v<bound_tuple_t, Bound&&...>)
	{
		m_Holder.get_deleter().m_bound = bound_tuple_t{ std::forward<Bound>(bound)... };
	}

	pointer get() const noexcept { return m_Holder.get(); }
	pointer release() noexcept { return m_Holder.release(); }
	void reset(resource_type p) { m_Holder.reset(p); }

	Me& operator = (resource_type t)
	{
		reset(t);
		return *this;
	}

	explicit operator bool() const noexcept { return static_cast<bool>(m_Holder); }

	/* implicit */ operator resource_type() const noexcept { return get(); }

private:
	holder_type m_Holder;
};

} // end of namespace cxx

#endif /* SAKURA_RESOURCEHOLDER_0BDC8DF8_F2AC_486F_8BF7_FD7E5D1B76DE_H_ */
