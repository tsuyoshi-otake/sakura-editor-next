/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/editor/persistence/EditorCoreWorkingCopyCaptureContextSource.h"
#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"

#include <string>
#include <utility>

namespace workbench::editor::persistence {
namespace {

EditorDocumentIdentity ResourceIdentity(const wchar_t* value)
{
	auto uri = platform::uri::Uri::Parse(value);
	EXPECT_TRUE(uri);
	return uri ? EditorDocumentIdentity::FromResource(std::move(uri).TakeValue())
		: EditorDocumentIdentity{};
}

EditorOperationResult Open(EditorCoreService& core, std::string operationId,
	std::string inputId, const EditorDocumentIdentity& identity,
	std::uint64_t documentRevision, bool activate = true)
{
	return core.OpenResolvedInput({
		.operation = { .operationId = std::move(operationId) },
		.input = { .inputId = std::move(inputId), .documentIdentity = identity },
		.resolvedDocument = ResolvedEditorDocument{
			.identity = identity,
			.documentRevision = documentRevision,
		},
		.activate = activate,
	});
}

TEST(EditorCoreWorkingCopyCaptureContextSource, ReturnsTheActiveInputExactIdentityAndDocumentRevisionFromOneSnapshot)
{
	EditorCoreService core;
	const auto identity = ResourceIdentity(L"file:///C:/workspace/current.txt");
	ASSERT_EQ(EEditorOperationStatus::Succeeded, Open(core, "open", "input.current", identity, 7).status);

	EditorCoreWorkingCopyCaptureContextSource source(core);
	const auto context = source.CurrentCaptureContext();

	ASSERT_TRUE(context);
	EXPECT_EQ("input.current", context->inputId);
	EXPECT_EQ(kWorkingCopyTextInputTypeId, context->inputTypeId);
	EXPECT_EQ(7U, context->documentRevision);
	ASSERT_TRUE(context->documentIdentity.Resource());
	EXPECT_EQ(identity.Resource()->ToString(), context->documentIdentity.Resource()->ToString());
	EXPECT_FALSE(context->documentIdentity.OpaqueId());
}

TEST(EditorCoreWorkingCopyCaptureContextSource, RefusesEmptyInactiveAndRevisionZeroCurrentState)
{
	EditorCoreService core;
	EditorCoreWorkingCopyCaptureContextSource source(core);
	EXPECT_FALSE(source.CurrentCaptureContext());

	const auto inactiveIdentity = EditorDocumentIdentity::FromOpaque("untitled.inactive");
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		Open(core, "open-inactive", "input.inactive", inactiveIdentity, 4, false).status);
	EXPECT_FALSE(source.CurrentCaptureContext());
	const auto inactiveSnapshot = core.Snapshot();
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		core.CloseInput({ { "close-inactive", inactiveSnapshot.revision }, "input.inactive" }).status);

	const auto zeroRevisionIdentity = EditorDocumentIdentity::FromOpaque("untitled.zero");
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		Open(core, "open-zero", "input.zero", zeroRevisionIdentity, 0).status);
	EXPECT_FALSE(source.CurrentCaptureContext());
}

TEST(EditorCoreWorkingCopyCaptureContextSource, FollowsTheActiveInputWithoutReconstructingOpaqueIdentity)
{
	EditorCoreService core;
	const auto inactiveIdentity = EditorDocumentIdentity::FromOpaque("untitled.inactive");
	const auto activeIdentity = EditorDocumentIdentity::FromOpaque("untitled.active.exact");
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		Open(core, "open-inactive", "input.inactive", inactiveIdentity, 3, false).status);
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		Open(core, "open-active", "input.active", activeIdentity, 11).status);

	EditorCoreWorkingCopyCaptureContextSource source(core);
	const auto context = source.CurrentCaptureContext();

	ASSERT_TRUE(context);
	EXPECT_EQ("input.active", context->inputId);
	EXPECT_EQ(11U, context->documentRevision);
	EXPECT_EQ(std::optional<std::string>("untitled.active.exact"), context->documentIdentity.OpaqueId());
	EXPECT_FALSE(context->documentIdentity.Resource());
}

TEST(EditorCoreWorkingCopyCaptureContextSource, CapturesTheSoleRetainedTextInputWhileReadonlyInputIsActive)
{
	EditorCoreService core;
	const auto retainedIdentity = EditorDocumentIdentity::FromOpaque("untitled.retained.dirty");
	const auto readonlyIdentity = ResourceIdentity(L"senp://sample.details/3/4/5/00690073007300750065");
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		Open(core, "open-retained", "legacy.editor.1", retainedIdentity, 19, false).status);
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		Open(core, "open-readonly", "senp.readonly.1", readonlyIdentity, 0).status);

	EditorCoreWorkingCopyCaptureContextSource source(core);
	const auto context = source.CurrentCaptureContext();

	ASSERT_TRUE(context);
	EXPECT_EQ("legacy.editor.1", context->inputId);
	EXPECT_EQ(19U, context->documentRevision);
	EXPECT_EQ(retainedIdentity.OpaqueId(), context->documentIdentity.OpaqueId());
}

TEST(EditorCoreWorkingCopyCaptureContextSource, RefusesAnAmbiguousInactiveWorkingCopyFallback)
{
	EditorCoreService core;
	const auto first = EditorDocumentIdentity::FromOpaque("untitled.retained.first");
	const auto second = EditorDocumentIdentity::FromOpaque("untitled.retained.second");
	const auto readonly = ResourceIdentity(L"senp://sample.details/3/4/5/006c006f0067");
	ASSERT_EQ(EEditorOperationStatus::Succeeded, Open(core, "first", "first", first, 4, false).status);
	ASSERT_EQ(EEditorOperationStatus::Succeeded, Open(core, "second", "second", second, 8, false).status);
	ASSERT_EQ(EEditorOperationStatus::Succeeded, Open(core, "readonly", "readonly", readonly, 0).status);

	EditorCoreWorkingCopyCaptureContextSource source(core);
	EXPECT_FALSE(source.CurrentCaptureContext());
	EXPECT_FALSE(source.CurrentChange());
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		core.CloseInput({ .operation = { .operationId = "close-first" }, .inputId = "first" }).status);
	const auto retained = source.CurrentChange();
	ASSERT_TRUE(retained);
	EXPECT_EQ(second.OpaqueId(), retained->Identity().OpaqueId());
	EXPECT_EQ(8U, retained->ContentVersion());
}

} // namespace
} // namespace workbench::editor::persistence
