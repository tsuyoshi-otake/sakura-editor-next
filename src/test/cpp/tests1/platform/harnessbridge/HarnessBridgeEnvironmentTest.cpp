#include "pch.h"

#include <sakura/harnessbridge/HarnessBridgeEnvironment.h>

namespace platform::harnessbridge {
namespace {

TEST(HarnessBridgeEnvironment, RoundTripsExactEndpointTargetAndCapability)
{
	const std::wstring hash(64, L'a');
	const auto endpoint = EncodeHarnessEndpointEnvironment(hash);
	ASSERT_TRUE(endpoint);
	EXPECT_EQ(std::optional{ hash }, DecodeHarnessEndpointEnvironment(*endpoint));

	const HarnessBridgeTargetDescriptor target{ "default", 2, { 1 }, 3, 4, 5, 6, 7, 8, 9 };
	const auto encodedTarget = EncodeHarnessTargetEnvironment(target);
	ASSERT_TRUE(encodedTarget);
	EXPECT_EQ(target, DecodeHarnessTargetEnvironment(*encodedTarget));

	HarnessCapabilityCredential credential{ HarnessOpaqueId{ { 10 } }, { 11 },
		EHarnessGrant::Message | EHarnessGrant::ConsoleRead };
	const auto encodedCredential = EncodeHarnessCapabilityEnvironment(credential);
	ASSERT_TRUE(encodedCredential);
	const auto decodedCredential = DecodeHarnessCapabilityEnvironment(*encodedCredential);
	ASSERT_TRUE(decodedCredential);
	EXPECT_EQ(credential.id, decodedCredential->id);
	EXPECT_TRUE(credential.Secret() == decodedCredential->Secret());
	EXPECT_EQ(credential.grants, decodedCredential->grants);
	credential.ClearSecret();
	EXPECT_FALSE(EncodeHarnessCapabilityEnvironment(credential));
	EXPECT_TRUE(EncodeHarnessCapabilityEnvironment(*decodedCredential).has_value());
}

TEST(HarnessBridgeEnvironment, RejectsMalformedAndIncompleteValues)
{
	EXPECT_FALSE(DecodeHarnessEndpointEnvironment(L"she1.not-a-hash"));
	EXPECT_FALSE(DecodeHarnessTargetEnvironment(L"sht1.A"));
	EXPECT_FALSE(DecodeHarnessCapabilityEnvironment(L"shc1.AAAA="));

	const HarnessBridgeTargetDescriptor target{ .profileId = "default" };
	EXPECT_FALSE(EncodeHarnessTargetEnvironment(target));
	HarnessCapabilityCredential credential;
	EXPECT_FALSE(EncodeHarnessCapabilityEnvironment(credential));
}

} // namespace
} // namespace platform::harnessbridge
