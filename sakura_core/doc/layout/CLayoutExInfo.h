/*! @file */
/*
	Copyright (C) 2011, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CLAYOUTEXINFO_735DC1F2_72C6_4B21_934B_7D9F8C234154_H_
#define SAKURA_CLAYOUTEXINFO_735DC1F2_72C6_4B21_934B_7D9F8C234154_H_
#pragma once

#include <memory>

class CLayoutColorInfo{
public:
	CLayoutColorInfo(){}
	virtual ~CLayoutColorInfo(){};
	virtual bool IsEqual(const CLayoutColorInfo*)const = 0;
};

class CLayoutExInfo
{
public:
	CLayoutExInfo() = default;
	CLayoutExInfo(const CLayoutExInfo&) = delete;
	CLayoutExInfo& operator=(const CLayoutExInfo&) = delete;

	void SetColorInfo(std::unique_ptr<CLayoutColorInfo> color) noexcept {
		m_colorInfo = std::move(color);
	}
	void SetColorInfo(CLayoutColorInfo* p) noexcept {
		if (p != m_colorInfo.get()) m_colorInfo.reset(p);
	}
	const CLayoutColorInfo* GetColorInfo() const noexcept {
		return m_colorInfo.get();
	}
	[[nodiscard]] CLayoutColorInfo* DetachColorInfo() noexcept {
		return m_colorInfo.release();
	}
private:
	std::unique_ptr<CLayoutColorInfo> m_colorInfo;
};
#endif /* SAKURA_CLAYOUTEXINFO_735DC1F2_72C6_4B21_934B_7D9F8C234154_H_ */
