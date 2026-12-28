/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"

#include "workbench/outline/OutlineParserWorker.h"

#include "doc/CDocOutline.h"
#include "outline/CFuncInfo.h"
#include "outline/CFuncInfoArr.h"
#include "types/CType.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <stdexcept>
#include <utility>

namespace workbench::outline {

namespace {

using SteadyClock = std::chrono::steady_clock;

[[nodiscard]] std::uint64_t NowUs() noexcept
{
	return static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(SteadyClock::now().time_since_epoch()).count());
}

[[nodiscard]] bool IsCancelled( const OutlineParserWorker::CancelToken& token ) noexcept
{
	return token != nullptr && token->load(std::memory_order_acquire);
}

[[nodiscard]] std::wstring CopyNativeString( const CNativeW& value )
{
	const wchar_t* const text = value.GetStringPtr();
	return text != nullptr ? std::wstring(text) : std::wstring();
}

[[nodiscard]] std::vector<std::wstring> SplitQualifiedName( std::wstring_view name )
{
	std::vector<std::wstring> parts;
	std::size_t start = 0;
	int templateDepth = 0;
	for( std::size_t index = 0; index < name.size(); ++index ) {
		switch( name[index] ) {
		case L'<':
			++templateDepth;
			break;
		case L'>':
			if( templateDepth > 0 ) --templateDepth;
			break;
		case L':':
			if( templateDepth == 0 && index + 1 < name.size() && name[index + 1] == L':' ) {
				parts.emplace_back(name.substr(start, index - start));
				start = index + 2;
				++index;
			}
			break;
		default:
			break;
		}
	}
	parts.emplace_back(name.substr(start));
	return parts;
}

[[nodiscard]] std::wstring AppendOutlineLabel(
	const OutlineParseResult& result,
	std::wstring label,
	int info )
{
	if( info != FL_OBJ_DEFINITION && info != FL_OBJ_NAMESPACE && info != FL_OBJ_GLOBAL ) {
		if( const auto found = result.AppendText().find(info); found != result.AppendText().end() ) {
			label += found->second;
		}
	}
	return label;
}

std::vector<OutlineTreeNodeDto> BuildTreePlan(
	const OutlineParseResult& result, const OutlineParserWorker::CancelToken& cancelToken )
{
	std::vector<OutlineTreeNodeDto> nodes;
	nodes.reserve(result.Symbols().size() + result.Symbols().size() / 2);
	std::map<std::wstring, int> classNodes;
	int globalNode = -1;

	for( std::size_t symbolIndex = 0; symbolIndex < result.Symbols().size(); ++symbolIndex ) {
		if( IsCancelled(cancelToken) ) {
			return {};
		}
		const auto& symbol = result.Symbols()[symbolIndex];
		const auto parts = SplitQualifiedName(symbol.Name());
		int parentNode = -1;
		if( parts.size() > 1 ) {
			std::wstring path;
			for( std::size_t partIndex = 0; partIndex + 1 < parts.size(); ++partIndex ) {
				path.append(parts[partIndex]);
				path.push_back(L'\0');
				const auto found = classNodes.find(path);
				if( found != classNodes.end() ) {
					parentNode = found->second;
					continue;
				}
				const int classInfo = symbol.Info() == FL_OBJ_NAMESPACE ? FL_OBJ_NAMESPACE : FL_OBJ_CLASS;
				const std::wstring label = AppendOutlineLabel(
					result,
					parts[partIndex],
					classInfo);
				const int nodeIndex = static_cast<int>(nodes.size());
				nodes.emplace_back(
					-1,
					parentNode,
					classInfo,
					static_cast<int>(partIndex),
					true,
					label);
				classNodes.emplace(path, nodeIndex);
				parentNode = nodeIndex;
			}
		}else if( symbol.Info() < FL_OBJ_CLASS || symbol.Info() > FL_OBJ_ELEMENT_MAX ) {
			if( globalNode < 0 ) {
				globalNode = static_cast<int>(nodes.size());
				std::wstring label;
				if( const auto found = result.AppendText().find(FL_OBJ_GLOBAL); found != result.AppendText().end() ) {
					label = found->second;
				}
				nodes.emplace_back(-1, -1, FL_OBJ_GLOBAL, 0, true, std::move(label));
			}
			parentNode = globalNode;
		}

		const std::wstring label = AppendOutlineLabel(
			result,
			parts.empty() ? symbol.Name() : parts.back(),
			symbol.Info());
		const int symbolNodeIndex = static_cast<int>(nodes.size());
		nodes.emplace_back(
			static_cast<int>(symbolIndex),
			parentNode,
			symbol.Info(),
			static_cast<int>(parts.size() > 0 ? parts.size() - 1 : 0),
			false,
			label);
		if( parts.size() == 1 && symbol.Info() >= FL_OBJ_CLASS && symbol.Info() <= FL_OBJ_ELEMENT_MAX ) {
			classNodes.emplace(parts[0] + std::wstring(1, L'\0'), symbolNodeIndex);
		}
	}
	return nodes;
}

} // namespace

OutlineParserWorker::OutlineParserWorker()
	: OutlineParserWorker(ParseSnapshot)
{
}

OutlineParseResult OutlineParserWorker::ParseSnapshot(
	const OutlineDocumentSnapshot& snapshot,
	int outlineType,
	int listType,
	const CancelToken& cancelToken )
{
	if( !snapshot.IsValid() ) {
		throw std::invalid_argument("Malformed Outline document snapshot");
	}
	OutlineParseResult result(snapshot, outlineType, listType);
	if( IsCancelled(cancelToken) ) return result;

	CFuncInfoArr parsed;
	CDocOutline outline(
		snapshot,
		[cancelToken] { return IsCancelled(cancelToken); });
	const auto parserBegin = NowUs();

	switch( static_cast<EOutlineType>(outlineType) ) {
	case OUTLINE_C:
	case OUTLINE_C_CPP:
	case OUTLINE_CPP: {
		EOutlineType effectiveType = static_cast<EOutlineType>(outlineType);
		outline.MakeFuncList_C(&parsed, effectiveType, CDocOutline::MemberDeclarations::Include);
		result.m_outlineType = static_cast<int>(effectiveType);
		break;
	}
	case OUTLINE_JAVA:
		outline.MakeFuncList_Java(&parsed);
		break;
	default:
		// Every other legacy parser still reads live document/global state and is
		// intentionally kept on the synchronous UI boundary.
		throw std::invalid_argument("Outline snapshot parser is not available for this outline type");
	}
	result.m_timings.m_parserUs = NowUs() - parserBegin;

	const auto dtoBegin = NowUs();
	result.m_symbols.reserve(static_cast<std::size_t>(std::max(0, parsed.GetNum())));
	for( int index = 0; index < parsed.GetNum(); ++index ) {
		if( IsCancelled(cancelToken) ) break;
		const CFuncInfo* const info = parsed.GetAt(static_cast<std::size_t>(index));
		if( info == nullptr ) continue;
		result.m_symbols.emplace_back(
			static_cast<int>(info->m_nFuncLineCRLF),
			static_cast<int>(info->m_nFuncColCRLF),
			CopyNativeString(info->m_cmemFuncName),
			CopyNativeString(info->m_cmemFileName),
			info->m_nInfo,
			info->m_nDepth);
	}
	for( int info = 0; info < FL_OBJ_ELEMENT_MAX; ++info ) {
		std::wstring append = parsed.GetAppendText(info);
		if( !append.empty() ) result.m_appendText[info] = std::move(append);
	}
	result.m_treeNodes = BuildTreePlan(result, cancelToken);
	result.m_timings.m_dtoConstructionUs = NowUs() - dtoBegin;
	result.m_timings.m_totalUs = NowUs() - parserBegin;
	return result;
}

} // namespace workbench::outline
