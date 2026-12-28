/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "workbench/SenpOwnerComposition.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <utility>

namespace workbench {
using platform::foundation::CallbackBoundary;

class CSenpOwnerComposition::Call final {
public:
	explicit Call(bool& entered) noexcept : m_entered(entered) { m_entered = true; }
	~Call() { m_entered = false; }

	// Both activation overloads enter before adapting the synchronous factory.
	// No publication callback or candidate is retained by the composition.
	template<class Factory>
	static senp::OwnerChangeResult Prepare(CSenpOwnerComposition& composition, senp::EffectRuntimeLaunch launch,
		std::wstring digest, Factory&& publication, senp::CSenpRuntimeSession::Time now) noexcept
	{
		if (composition.m_closed) return senp::OwnerChangeResult{ senp::OwnerChangeStatus::Stopped };
		if (composition.m_entered) return senp::OwnerChangeResult{ senp::OwnerChangeStatus::Busy };
		Call call(composition.m_entered);
		return CallbackBoundary::Invoke([&] {
			return composition.m_owners.Prepare(std::move(launch), std::move(digest),
				[&](const senp::ContributionOwnerIdentity& candidate, const senp::ContributionOwnerIdentity* previous) {
					auto options = publication(candidate);
					if (!options) return std::unique_ptr<senp::ISenpOwnerPublication>{};
					return composition.m_publications.Prepare(candidate, previous, std::move(*options));
				}, now);
		}, []() noexcept { return senp::OwnerChangeResult{ senp::OwnerChangeStatus::Failed }; });
	}
private:
	bool& m_entered;
};

CSenpOwnerComposition::CSenpOwnerComposition(
	layout::WorkbenchContributionRegistry& contributions,
	viewcontainer::CViewContainerPages& pages)
	: CSenpOwnerComposition(contributions, pages, {}) {}

CSenpOwnerComposition::CSenpOwnerComposition(
	layout::WorkbenchContributionRegistry& contributions,
	viewcontainer::CViewContainerPages& pages,
	senp::EffectRuntimeFactory runtimeFactory)
	: m_owners(std::move(runtimeFactory)), m_publications(m_owners, contributions, pages) {}

CSenpOwnerComposition::~CSenpOwnerComposition() { (void)Close(); }

senp::OwnerChangeResult CSenpOwnerComposition::Activate(senp::EffectRuntimeLaunch launch,
	std::wstring packageDigest, SenpOwnerPublicationOptions publication,
	const senp::CSenpRuntimeSession::Time now) noexcept
{
	return Call::Prepare(*this, std::move(launch), std::move(packageDigest),
		[&](const senp::ContributionOwnerIdentity&) {
			return std::optional<SenpOwnerPublicationOptions>(std::move(publication));
		}, now);
}

senp::OwnerChangeResult CSenpOwnerComposition::Activate(senp::EffectRuntimeLaunch launch,
	std::wstring packageDigest, SenpOwnerPublicationFactory publication,
	const senp::CSenpRuntimeSession::Time now) noexcept
{
	if (!publication && !m_closed && !m_entered) return senp::OwnerChangeResult{ senp::OwnerChangeStatus::Unsupported };
	return Call::Prepare(*this, std::move(launch), std::move(packageDigest), publication, now);
}

bool CSenpOwnerComposition::PublishWorkspace(const senp::effect::WorkspaceChanged& workspace) noexcept
{
	if (m_closed || m_entered || m_owners.Snapshot().closed) return false;
	Call call(m_entered);
	return m_publications.PublishWorkspace(workspace);
}

bool CSenpOwnerComposition::Poll(const senp::CSenpRuntimeSession::Time now) noexcept
{
	// A foreign-thread owner snapshot is closed. Never enter native Pump
	// if the owner service would refuse the preceding drain.
	if (m_closed || m_entered || m_owners.Snapshot().closed) return false;
	Call call(m_entered);
	if (!CallbackBoundary::Try([&] { m_owners.Poll(now); })) return false;
	return m_publications.Pump(now);
}

bool CSenpOwnerComposition::Revoke(const std::wstring_view extensionId,
	const senp::effect::StopReason reason) noexcept
{
	if (m_closed || m_entered) return false;
	Call call(m_entered);
	return CallbackBoundary::Invoke([&] { return m_owners.Revoke(extensionId, reason); },
		[]() noexcept { return false; });
}

std::optional<senp::OwnerChangeResult> CSenpOwnerComposition::TakeTransition() noexcept
{
	if (m_entered) return {};
	return m_owners.TakeTransition();
}

senp::ContributionOwnersSnapshot CSenpOwnerComposition::Snapshot() const noexcept
{
	return m_owners.Snapshot();
}

bool CSenpOwnerComposition::Close() noexcept
{
	if (m_entered || (!m_closed && m_owners.Snapshot().closed)) return false;
	Call call(m_entered);
	m_closed = true;
	const bool stopped = m_owners.Close();
	m_publications.Close();
	return stopped;
}

bool CSenpOwnerComposition::IsCurrent(const senp::ContributionOwnerIdentity& owner) const noexcept
{
	return !m_closed && m_owners.IsCurrent(owner);
}

} // namespace workbench
