/*! @file
    Copyright (C) 2026, Sakura Editor Organization
    SPDX-License-Identifier: Zlib
*/
#pragma once

#include "env/CAppNodeManager.h"
#include <bit>
#include <cstddef>
#include <cstring>
#include <span>
#include <stdexcept>

//! Model a peer using the established mapping layout, including a corrupt
//! count or a stale slot outside the active range. Never alias that peer's
//! records as native objects or expose a write path in the editor.
class EditNodeFixture final {
	struct EditorImage final {
		const int index{};
		const int group{};
		const cxx::WindowMessage::Handle window;
		const int number{};
		const WCHAR caption[_MAX_PATH]{};
		const WCHAR path[_MAX_PATH]{};
		const bool grep{};
		const UINT restore{};
		const BOOL closing{};
	};
	struct TableImage final {
		const int count{};
		const EditorImage editors[MAX_EDITWINDOWS]{};
		const LONG sequence{};
		const LONG untitled{};
		const LONG group{};
	};

	static_assert(sizeof(EditorImage) == sizeof(EditNode) && alignof(EditorImage) == alignof(EditNode));
	static_assert(sizeof(TableImage) == sizeof(SShare_Nodes) && alignof(TableImage) == alignof(SShare_Nodes));

	[[nodiscard]] static std::size_t Offset(int index)
	{
		if (index < 0 || index >= MAX_EDITWINDOWS) throw std::out_of_range("edit node index");
		return offsetof(TableImage, editors) + static_cast<std::size_t>(index) * sizeof(EditorImage);
	}

	template<class T>
	[[nodiscard]] static T Read(const SShare_Nodes& nodes, std::size_t offset)
	{
		T result{};
		const auto bytes = std::as_bytes(std::span{ &nodes, 1 });
		std::memcpy(&result, bytes.data() + offset, sizeof(result));
		return result;
	}

public:
	static EditNode Node(cxx::WindowMessage::Handle window, int group, int index = 0, int number = 0)
	{
		return std::bit_cast<EditNode>(EditorImage{ index, group, window, number });
	}

	static void SetCount(SShare_Nodes& nodes, int count)
	{
		auto bytes = std::as_writable_bytes(std::span{ &nodes, 1 });
		std::memcpy(bytes.data() + offsetof(TableImage, count), &count, sizeof(count));
	}

	static void Set(SShare_Nodes& nodes, int index, const EditNode& node)
	{
		auto bytes = std::as_writable_bytes(std::span{ &nodes, 1 });
		std::memcpy(bytes.data() + Offset(index), &node, sizeof(node));
	}

	static const EditNode& Append(SShare_Nodes& nodes, const EditNode& node)
	{
		const int index = nodes.Count();
		Set(nodes, index, node);
		SetCount(nodes, index + 1);
		return *nodes.At(index);
	}

	[[nodiscard]] static EditNode Slot(const SShare_Nodes& nodes, int index)
	{
		return Read<EditNode>(nodes, Offset(index));
	}

	[[nodiscard]] static LONG Sequence(const SShare_Nodes& nodes)
	{
		return Read<LONG>(nodes, offsetof(TableImage, sequence));
	}

	[[nodiscard]] static LONG UntitledSequence(const SShare_Nodes& nodes)
	{
		return Read<LONG>(nodes, offsetof(TableImage, untitled));
	}
};
