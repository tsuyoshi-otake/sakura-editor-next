/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <sakura/storage/StorageTypes.h>
#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"

#include <string>
#include <string_view>
#include <utility>

namespace {

using workbench::editor::persistence::CWorkingCopyPersistenceCodec;
using workbench::editor::persistence::EditorSessionInputDescriptor;
using workbench::editor::persistence::EditorSessionManifest;
using workbench::editor::persistence::EWorkingCopyEol;
using workbench::editor::persistence::EWorkingCopyPersistenceCodecStatus;
using workbench::editor::persistence::EWorkingCopyTextEncoding;
using workbench::editor::persistence::WorkingCopyBackup;
using workbench::editor::persistence::WorkingCopyPersistenceIdentity;
using workbench::editor::persistence::WorkingCopyPersistenceScope;
using workbench::editor::persistence::kMaximumEditorSessionInputs;

WorkingCopyPersistenceScope SampleScope()
{
	return { "profile.primary", "workspace.7f4ce4" };
}

WorkingCopyPersistenceIdentity SampleIdentity()
{
	return {
		std::string(workbench::editor::persistence::kWorkingCopyTextInputTypeId),
		"file:///C%3A/workspace/example.txt",
		std::nullopt,
	};
}

WorkingCopyBackup SampleBackup(std::string content = "first line\r\nsecond line\r\n",
	bool dirty = true, WorkingCopyPersistenceIdentity identity = SampleIdentity())
{
	return { SampleScope(), std::move(identity), 17, 42, CWorkingCopyPersistenceCodec::ComputeContentChecksum(content),
		EWorkingCopyTextEncoding::Utf8, EWorkingCopyEol::CrLf, dirty, std::move(content) };
}

EditorSessionManifest SampleSession()
{
	return { SampleScope(), 18, "workbench.editorGroup.primary", "input.example", {
		{ "input.example", "workbench.editor.text", SampleIdentity(), 1, "{\"viewState\":\"text\"}", 17 },
	} };
}

} // namespace

TEST(WorkingCopyPersistenceCodec, BackupRoundTripIsDeterministicAndPreservesLogicalIdentity)
{
	const auto backup = SampleBackup();
	const auto first = CWorkingCopyPersistenceCodec::EncodeBackup(backup);
	const auto second = CWorkingCopyPersistenceCodec::EncodeBackup(backup);
	ASSERT_TRUE(first.Succeeded()) << first.Diagnostic();
	ASSERT_TRUE(second.Succeeded()) << second.Diagnostic();
	EXPECT_EQ(first.Payload(), second.Payload());
	EXPECT_EQ(std::string::npos, first.Payload().find("hwnd"));
	EXPECT_EQ(std::string::npos, first.Payload().find("displayTitle"));

	const auto decoded = CWorkingCopyPersistenceCodec::DecodeBackup(first.Payload());
	ASSERT_TRUE(decoded.Succeeded()) << decoded.Diagnostic();
	EXPECT_EQ("profile.primary", decoded.backup->scope.ProfileId());
	ASSERT_TRUE(decoded.backup->scope.WorkspaceId().has_value());
	EXPECT_EQ("workspace.7f4ce4", *decoded.backup->scope.WorkspaceId());
	EXPECT_EQ(SampleIdentity().TypeId(), decoded.backup->identity.TypeId());
	EXPECT_EQ(SampleIdentity().CanonicalResource(), decoded.backup->identity.CanonicalResource());
	EXPECT_EQ(SampleIdentity().OpaqueId(), decoded.backup->identity.OpaqueId());
	EXPECT_EQ(17U, decoded.backup->generation);
	EXPECT_EQ(42U, decoded.backup->contentVersion);
	EXPECT_EQ(backup.checksum, decoded.backup->checksum);
	EXPECT_EQ(backup.content, decoded.backup->content);
	EXPECT_EQ(first.Payload(), CWorkingCopyPersistenceCodec::EncodeBackup(*decoded.backup).Payload());
}

TEST(WorkingCopyPersistenceCodec, BackupEqualityDistinguishesGenerationFromDocumentVersion)
{
	const auto original = SampleBackup();
	const auto copy = [&](std::uint64_t generation, std::uint64_t contentVersion) {
		return WorkingCopyBackup{ original.scope, original.identity, generation, contentVersion,
			original.checksum, original.encoding, original.eol, original.dirty, original.content };
	};
	EXPECT_EQ(original, copy(original.generation, original.contentVersion));
	EXPECT_NE(original, copy(original.generation + 1, original.contentVersion));
	EXPECT_NE(original, copy(original.generation, original.contentVersion + 1));
}

TEST(WorkingCopyPersistenceCodec, BackupRoundTripSupportsContentBeyondStorageEntryLimit)
{
	const auto backup = SampleBackup(std::string(platform::storage::kMaximumStorageStringBytes + 32 * 1024, 'x'));

	const auto encoded = CWorkingCopyPersistenceCodec::EncodeBackup(backup);
	ASSERT_TRUE(encoded.Succeeded()) << encoded.Diagnostic();
	const auto decoded = CWorkingCopyPersistenceCodec::DecodeBackup(encoded.Payload());
	ASSERT_TRUE(decoded.Succeeded()) << decoded.Diagnostic();
	EXPECT_EQ(backup.content, decoded.backup->content);
}

TEST(WorkingCopyPersistenceCodec, BackupChecksumMismatchIsTerminalAndDoesNotExposePartialRecord)
{
	auto payload = CWorkingCopyPersistenceCodec::EncodeBackup(SampleBackup()).Payload();
	const auto content = payload.find("first line");
	ASSERT_NE(std::string::npos, content);
	payload[content] = 'F';

	const auto decoded = CWorkingCopyPersistenceCodec::DecodeBackup(payload);
	EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::ChecksumMismatch, decoded.status);
	EXPECT_FALSE(decoded.backup);
}

TEST(WorkingCopyPersistenceCodec, UnsupportedSchemaAndPartialCorruptionAreDistinctTerminalFailures)
{
	const auto unsupported = CWorkingCopyPersistenceCodec::DecodeBackup(R"json({
		"formatVersion":2,"scope":{"profileId":"profile.primary"},
		"identity":{"typeId":"workbench.editor.text","opaqueId":"untitled.1"},
		"generation":1,"contentVersion":1,"checksum":"cbf29ce484222325",
		"encoding":"utf8","eol":"lf","dirty":true,"content":""
	})json");
	EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::UnsupportedSchema, unsupported.status);
	EXPECT_FALSE(unsupported.backup);

	const auto partial = CWorkingCopyPersistenceCodec::DecodeBackup(
		R"json({"formatVersion":1,"scope":{"profileId":"profile.primary"})json");
	EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::CorruptPayload, partial.status);
	EXPECT_FALSE(partial.backup);
}

TEST(WorkingCopyPersistenceCodec, InvalidNumericFieldsNeverPublishABackupOrSession)
{
	const auto backup = CWorkingCopyPersistenceCodec::EncodeBackup(SampleBackup());
	const auto session = CWorkingCopyPersistenceCodec::EncodeSession(SampleSession());
	ASSERT_TRUE(backup.Succeeded());
	ASSERT_TRUE(session.Succeeded());
	constexpr std::string_view generation = R"("generation":17)";
	constexpr std::string_view reference = R"("backupGeneration":17)";
	const auto number = backup.Payload().find(generation);
	const auto link = session.Payload().find(reference);
	ASSERT_NE(std::string::npos, number);
	ASSERT_NE(std::string::npos, link);
	for (const auto* invalid : { "true", "\"17\"", "-1", "1.25", "1e30" }) {
		auto backupText = backup.Payload();
		backupText.replace(number + generation.size() - 2, 2, invalid);
		const auto badBackup = CWorkingCopyPersistenceCodec::DecodeBackup(backupText);
		EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::CorruptPayload, badBackup.status);
		EXPECT_FALSE(badBackup.backup);

		auto sessionText = session.Payload();
		sessionText.replace(link + reference.size() - 2, 2, invalid);
		const auto badSession = CWorkingCopyPersistenceCodec::DecodeSession(sessionText);
		EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::CorruptPayload, badSession.status);
		EXPECT_FALSE(badSession.manifest);
	}
}

TEST(WorkingCopyPersistenceCodec, BackupPayloadLimitIsTerminal)
{
	const std::string oversized(platform::storage::kMaximumStorageSnapshotPayloadBytes + 1, 'x');
	const auto decoded = CWorkingCopyPersistenceCodec::DecodeBackup(oversized);
	EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::PayloadTooLarge, decoded.status);
	EXPECT_FALSE(decoded.backup);
}

TEST(WorkingCopyPersistenceCodec, BackupRequiresDirtyContentAndBoundsCanonicalResourceIdentity)
{
	const auto clean = SampleBackup(SampleBackup().content, false);
	const auto cleanResult = CWorkingCopyPersistenceCodec::EncodeBackup(clean);
	EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::InvalidRecord, cleanResult.status);

	const auto oversizedResource = SampleBackup(SampleBackup().content, true, { SampleIdentity().TypeId(),
		std::string(workbench::editor::persistence::kMaximumWorkingCopyPersistenceResourceBytes + 1, 'r') });
	const auto resourceResult = CWorkingCopyPersistenceCodec::EncodeBackup(oversizedResource);
	EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::InvalidRecord, resourceResult.status);
}

TEST(WorkingCopyPersistenceCodec, SessionSupportsZeroInputsAndOptionalActiveInputWithoutDuplicatingBackupContent)
{
	const EditorSessionManifest empty{ SampleScope(), 3, "workbench.editorGroup.primary" };
	const auto encoded = CWorkingCopyPersistenceCodec::EncodeSession(empty);
	ASSERT_TRUE(encoded.Succeeded()) << encoded.Diagnostic();
	const auto decoded = CWorkingCopyPersistenceCodec::DecodeSession(encoded.Payload());
	ASSERT_TRUE(decoded.Succeeded()) << decoded.Diagnostic();
	EXPECT_TRUE(decoded.manifest->inputs.empty());
	EXPECT_FALSE(decoded.manifest->activeInputId.has_value());
}

TEST(WorkingCopyPersistenceCodec, RejectsDuplicateIdsAtCapacityWithoutReorderingLiveInputs)
{
	const auto base = SampleSession();
	const auto& sample = base.inputs.front();
	auto inputs = base.inputs;
	inputs.reserve(kMaximumEditorSessionInputs);
	for (std::size_t index = 1; index < kMaximumEditorSessionInputs; ++index) {
		inputs.emplace_back("input." + std::to_string(kMaximumEditorSessionInputs - index), sample.inputTypeId,
			sample.workingCopyIdentity, sample.stateVersion, sample.state, sample.backupGeneration);
	}
	const EditorSessionManifest manifest{ base.scope, base.generation, base.logicalGroupId, base.activeInputId, inputs };
	ASSERT_TRUE(manifest.IsValid());
	const auto encoded = CWorkingCopyPersistenceCodec::EncodeSession(manifest);
	ASSERT_TRUE(encoded.Succeeded());
	const auto decoded = CWorkingCopyPersistenceCodec::DecodeSession(encoded.Payload());
	ASSERT_TRUE(decoded.Succeeded());
	EXPECT_EQ(manifest.inputs, decoded.manifest->inputs);
	inputs.pop_back();
	inputs.push_back(sample);
	const EditorSessionManifest duplicate{ base.scope, base.generation, base.logicalGroupId,
		base.activeInputId, std::move(inputs) };
	EXPECT_FALSE(duplicate.IsValid());
	const auto invalid = CWorkingCopyPersistenceCodec::EncodeSession(duplicate);
	EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::InvalidRecord, invalid.status);
	EXPECT_TRUE(invalid.Payload().empty());
}

TEST(WorkingCopyPersistenceCodec, SessionInputReferencesBackupGenerationAndRejectsUnknownType)
{
	const auto manifest = SampleSession();
	const auto encoded = CWorkingCopyPersistenceCodec::EncodeSession(manifest);
	ASSERT_TRUE(encoded.Succeeded()) << encoded.Diagnostic();
	EXPECT_EQ(std::string::npos, encoded.Payload().find("first line"));
	const auto decoded = CWorkingCopyPersistenceCodec::DecodeSession(encoded.Payload());
	ASSERT_TRUE(decoded.Succeeded()) << decoded.Diagnostic();
	ASSERT_EQ(1U, decoded.manifest->inputs.size());
	ASSERT_TRUE(decoded.manifest->inputs.front().backupGeneration.has_value());
	EXPECT_EQ(17U, *decoded.manifest->inputs.front().backupGeneration);
	EXPECT_EQ(SampleIdentity().TypeId(), decoded.manifest->inputs.front().workingCopyIdentity.TypeId());
	EXPECT_EQ(SampleIdentity().CanonicalResource(), decoded.manifest->inputs.front().workingCopyIdentity.CanonicalResource());
	EXPECT_EQ(SampleIdentity().OpaqueId(), decoded.manifest->inputs.front().workingCopyIdentity.OpaqueId());

	const auto unknown = CWorkingCopyPersistenceCodec::DecodeSession(R"json({
		"formatVersion":1,"scope":{"profileId":"profile.primary"},"generation":1,
		"logicalGroupId":"workbench.editorGroup.primary","inputs":[{
			"inputId":"publisher.input","inputTypeId":"publisher.future",
			"identity":{"typeId":"workbench.editor.text","opaqueId":"opaque.1"},
			"stateVersion":1,"state":""
		}]
	})json");
	EXPECT_EQ(EWorkingCopyPersistenceCodecStatus::UnknownInputType, unknown.status);
	EXPECT_FALSE(unknown.manifest);
}
