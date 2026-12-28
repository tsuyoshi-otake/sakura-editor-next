/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/editor/SenpOwnerTextResources.h"

#include <string>

namespace workbench::editor {
namespace {

constexpr wchar_t kProfile[] = L"0123456789abcdef0123456789abcdef";

std::wstring Digest(const wchar_t fill = L'a')
{
	return std::wstring(64, fill);
}

struct OwnerValues final {
	const std::wstring extensionId = L"sakura.github";
	const std::wstring packageDigest = Digest();
	const std::int64_t workspaceRevision = 3;
	const std::int64_t accountGeneration = 11;
};
senp::ContributionOwnerIdentity Owner(const std::int64_t generation = 7, const OwnerValues& values = {})
{
	return { values.extensionId, values.packageDigest, generation, values.workspaceRevision, values.accountGeneration };
}

SenpReadonlyScope Document(const std::int64_t generation = 7)
{
	return { "sakura.github", generation, 3, 11 };
}

senp::effect::TextResourceSection Section(std::wstring handle = L"log-1")
{
	senp::effect::TextResourceSection section;
	section.handle = std::move(handle);
	// Deliberately wrong: the extension's own account of a resource the control
	// side owns. A resolution that read it would be attributing this claim.
	section.length = 999999;
	return section;
}

TEST(SenpOwnerTextResources, ProjectsALiveOwnerOntoTheCohortItsResourcesAreCreatedUnder)
{
	CSenpOwnerTextResources resources(kProfile);
	ASSERT_TRUE(resources.Usable());
	ASSERT_TRUE(resources.Admit(Owner()));

	const auto scope = resources.Resolve(Document(), Section());
	ASSERT_TRUE(scope.has_value());
	EXPECT_EQ("0123456789abcdef0123456789abcdef", scope->ProfileId());
	EXPECT_EQ("sakura.github", scope->ExtensionId());
	EXPECT_EQ(std::string(64, 'a'), scope->PackageDigest());
	EXPECT_EQ(7, scope->OwnerGeneration());
	EXPECT_EQ(3, scope->WorkspaceRevision());
	EXPECT_EQ(11, scope->AccountGeneration());
	// The control side creates its resources under the owner generation, and a
	// chunk carrying any other revision is refused by the view rather than shown.
	EXPECT_EQ(7, scope->Revision());
	// No grant is minted on this side, so the scope names none.
	EXPECT_TRUE(scope->GrantId().empty());
	EXPECT_TRUE(resources.IsCurrent(*scope, L"log-1"));
}

TEST(SenpOwnerTextResources, RefusesToResolveForAnOwnerItWasNeverToldAbout)
{
	CSenpOwnerTextResources resources(kProfile);
	EXPECT_FALSE(resources.Resolve(Document(), Section()).has_value());
	EXPECT_EQ(0u, resources.OwnerCount());

	ASSERT_TRUE(resources.Admit(Owner()));
	// A different activation of the same extension is a different owner, and the
	// document that named it is not the document this one publishes.
	EXPECT_FALSE(resources.Resolve(Document(8), Section()).has_value());
}

TEST(SenpOwnerTextResources, StopsAgreeingWithAScopeOnceItsOwnerIsRetired)
{
	CSenpOwnerTextResources resources(kProfile);
	ASSERT_TRUE(resources.Admit(Owner()));
	const auto scope = resources.Resolve(Document(), Section());
	ASSERT_TRUE(scope.has_value());

	resources.Retire(Owner());
	EXPECT_EQ(0u, resources.OwnerCount());
	// The scope keeps its values - it describes a cohort, not a permission - but
	// nothing this window shows may still be attributed to it.
	EXPECT_FALSE(resources.IsCurrent(*scope, L"log-1"));
	EXPECT_FALSE(resources.Resolve(Document(), Section()).has_value());
}

TEST(SenpOwnerTextResources, AnswersNothingWhenTheProfileIsNotAnOpaqueProfileIdentity)
{
	CSenpOwnerTextResources resources(L"profile/../other");
	EXPECT_FALSE(resources.Usable());
	EXPECT_FALSE(resources.Admit(Owner()));
	EXPECT_EQ(0u, resources.OwnerCount());
	EXPECT_FALSE(resources.Resolve(Document(), Section()).has_value());

	const senp::TextResourceScope scope{ {}, "sakura.github", {}, {}, 7, 0, 0, 0 };
	EXPECT_FALSE(resources.IsCurrent(scope, L"log-1"));
}

TEST(SenpOwnerTextResources, RefusesAnOwnerWhoseIdentityCannotBeCarriedByAResourceScope)
{
	CSenpOwnerTextResources resources(kProfile);

	const auto uppercase = Owner(7, { .extensionId = L"Sakura.GitHub" });
	EXPECT_FALSE(resources.Admit(uppercase));

	const auto empty = Owner(7, { .extensionId = L"" });
	EXPECT_FALSE(resources.Admit(empty));

	const auto shortDigest = Owner(7, { .packageDigest = std::wstring(63, L'a') });
	EXPECT_FALSE(resources.Admit(shortDigest));

	const auto uppercaseDigest = Owner(7, { .packageDigest = std::wstring(64, L'A') });
	EXPECT_FALSE(resources.Admit(uppercaseDigest));

	// The store refuses a scope whose owner generation is not positive, so an
	// owner carrying one could never hold a resource to attribute.
	auto ungenerated = Owner(0);
	EXPECT_FALSE(resources.Admit(ungenerated));

	const auto negative = Owner(7, { .workspaceRevision = -1 });
	EXPECT_FALSE(resources.Admit(negative));

	const auto unaccounted = Owner(7, { .accountGeneration = -1 });
	EXPECT_FALSE(resources.Admit(unaccounted));

	EXPECT_EQ(0u, resources.OwnerCount());
}

TEST(SenpOwnerTextResources, RefusesASecondPackageClaimingOneOwnerIdentityAndKeepsTheFirst)
{
	CSenpOwnerTextResources resources(kProfile);
	ASSERT_TRUE(resources.Admit(Owner()));

	// Admitting the same owner again states nothing new.
	EXPECT_TRUE(resources.Admit(Owner()));
	EXPECT_EQ(1u, resources.OwnerCount());

	const auto other = Owner(7, { .packageDigest = Digest(L'b') });
	EXPECT_FALSE(resources.Admit(other));
	EXPECT_EQ(1u, resources.OwnerCount());

	const auto scope = resources.Resolve(Document(), Section());
	ASSERT_TRUE(scope.has_value());
	EXPECT_EQ(std::string(64, 'a'), scope->PackageDigest());
}

TEST(SenpOwnerTextResources, SeparatesOwnersThatDifferOnlyInGenerationWorkspaceOrAccount)
{
	CSenpOwnerTextResources resources(kProfile);
	const auto workspace = Owner(7, { .workspaceRevision = 4 });
	const auto account = Owner(7, { .accountGeneration = 12 });
	ASSERT_TRUE(resources.Admit(Owner()));
	ASSERT_TRUE(resources.Admit(Owner(8)));
	ASSERT_TRUE(resources.Admit(workspace));
	ASSERT_TRUE(resources.Admit(account));
	EXPECT_EQ(4u, resources.OwnerCount());

	const auto first = resources.Resolve(Document(), Section());
	const auto second = resources.Resolve(Document(8), Section());
	ASSERT_TRUE(first.has_value());
	ASSERT_TRUE(second.has_value());
	EXPECT_NE(*first, *second);
	EXPECT_TRUE(resources.IsCurrent(*first, L"log-1"));
	EXPECT_TRUE(resources.IsCurrent(*second, L"log-1"));

	// Retiring one activation leaves the others answering for themselves.
	resources.Retire(Owner(8));
	EXPECT_TRUE(resources.IsCurrent(*first, L"log-1"));
	EXPECT_FALSE(resources.IsCurrent(*second, L"log-1"));
}

TEST(SenpOwnerTextResources, AgreesWithAHandleItHasNeverSeenButNotWithOneNamingNothing)
{
	CSenpOwnerTextResources resources(kProfile);
	ASSERT_TRUE(resources.Admit(Owner()));
	const auto scope = resources.Resolve(Document(), Section());
	ASSERT_TRUE(scope.has_value());

	// Whether a handle names a resource is the control-side store's answer, and
	// reading it is how that answer is obtained. Refusing here would be this
	// side stating an absence it cannot observe.
	EXPECT_TRUE(resources.IsCurrent(*scope, L"never-read-anything"));
	EXPECT_FALSE(resources.IsCurrent(*scope, L""));
	EXPECT_FALSE(resources.IsCurrent(*scope,
		std::wstring(CSenpOwnerTextResources::MaximumHandleCharacters() + 1, L'x')));

	EXPECT_FALSE(resources.Resolve(Document(), Section(L"")).has_value());
	EXPECT_FALSE(resources.Resolve(Document(),
		Section(std::wstring(CSenpOwnerTextResources::MaximumHandleCharacters() + 1, L'x'))).has_value());
}

TEST(SenpOwnerTextResources, RefusesToRecordMoreOwnersThanItHoldsRoomFor)
{
	CSenpOwnerTextResources resources(kProfile);
	for (std::size_t index = 0; index < CSenpOwnerTextResources::MaximumOwners(); ++index) {
		ASSERT_TRUE(resources.Admit(Owner(static_cast<std::int64_t>(index) + 1)));
	}
	EXPECT_EQ(CSenpOwnerTextResources::MaximumOwners(), resources.OwnerCount());

	EXPECT_FALSE(resources.Admit(Owner(static_cast<std::int64_t>(CSenpOwnerTextResources::MaximumOwners()) + 1)));
	EXPECT_EQ(CSenpOwnerTextResources::MaximumOwners(), resources.OwnerCount());
	// One already recorded still answers, because it takes no new room.
	EXPECT_TRUE(resources.Admit(Owner(1)));
}

} // namespace
} // namespace workbench::editor
