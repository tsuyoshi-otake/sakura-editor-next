/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "env/DLLSHAREDATA.h"
#include <sakura/shareddata/SharedDataAbiContract.h>

#include <cstddef>

namespace legacy::shareddata::abi {

//! Compare addresses within one union without reading the inactive mapping.
//! A byte array and the mapping share the same origin. This also works for
//! non-standard-layout member types. The probe exists only during evaluation.
[[nodiscard]] consteval bool IsFrozenDllShareDataLayout() noexcept
{
	union LayoutProbe {
		std::byte bytes[sizeof(DLLSHAREDATA)];
		DLLSHAREDATA mapping;
	};
	const LayoutProbe probe{ .bytes = {} };
	constexpr auto frozen = FrozenSharedDataAbiLayout();
	const auto matches = [&](const void* address, std::size_t offset) {
		return offset < sizeof(probe.bytes) && address == &probe.bytes[offset];
	};
	return sizeof(DLLSHAREDATA) == frozen.Size()
		&& alignof(DLLSHAREDATA) == frozen.Alignment()
		&& matches(&probe.mapping.m_vStructureVersion, frozen.StructureVersion())
		&& matches(&probe.mapping.m_nSize, frozen.MappingSize())
		&& matches(&probe.mapping.m_sVersion, frozen.Version())
		&& matches(&probe.mapping.m_sWorkBuffer, frozen.WorkBuffer())
		&& matches(&probe.mapping.m_sFlags, frozen.Flags())
		&& matches(&probe.mapping.m_sNodes, frozen.Nodes())
		&& matches(&probe.mapping.m_sHandles, frozen.Handles())
		&& matches(&probe.mapping.m_szIniFile, frozen.IniFile())
		&& matches(&probe.mapping.m_szPrivateIniFile, frozen.PrivateIniFile())
		&& matches(&probe.mapping.m_sCharWidth, frozen.CharWidth())
		&& matches(&probe.mapping.m_dwCustColors, frozen.CustomColors())
		&& matches(&probe.mapping.m_PlugCmdIcon, frozen.PluginCommandIcons())
		&& matches(&probe.mapping.m_maxTBNum, frozen.MaximumToolbarNumber())
		&& matches(&probe.mapping.m_Common, frozen.CommonSettings())
		&& matches(&probe.mapping.m_nTypesCount, frozen.TypeCount())
		&& matches(&probe.mapping.m_TypeBasis, frozen.TypeBasis())
		&& matches(&probe.mapping.m_TypeMini, frozen.TypeMini())
		&& matches(&probe.mapping.m_PrintSettingArr, frozen.PrintSettings())
		&& matches(&probe.mapping.m_nLockCount, frozen.LockCount())
		&& matches(&probe.mapping.m_sSearchKeywords, frozen.SearchKeywords())
		&& matches(&probe.mapping.m_sTagJump, frozen.TagJump())
		&& matches(&probe.mapping.m_sHistory, frozen.History())
		&& matches(&probe.mapping.m_nExecFlgOpt, frozen.ExecuteFlags())
		&& matches(&probe.mapping.m_nDiffFlgOpt, frozen.DiffFlags())
		&& matches(&probe.mapping.m_szTagsCmdLine, frozen.TagsCommandLine())
		&& matches(&probe.mapping.m_nTagsOpt, frozen.TagsOptions())
		&& matches(&probe.mapping.m_bLineNumIsCRLF_ForJump, frozen.LineNumberUsesCrLf());
}

static_assert(IsFrozenDllShareDataLayout(), "DLLSHAREDATA physical ABI drifted from its x86/x64 fixture");

} // namespace legacy::shareddata::abi
