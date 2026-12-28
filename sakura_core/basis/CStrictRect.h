/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CSTRICTRECT_B41F0F96_8886_4ED1_B6FE_1B4EA70F58D8_H_
#define SAKURA_CSTRICTRECT_B41F0F96_8886_4ED1_B6FE_1B4EA70F58D8_H_
#pragma once

#include "util/std_macro.h"

template <class INT_TYPE, class POINT_TYPE> class CStrictRect{
private:
	typedef CStrictRect<INT_TYPE, POINT_TYPE> Me;
public:
	typedef INT_TYPE	IntType;
	typedef POINT_TYPE	PointType;
public:
	// A rectangle is a complete snapshot. Clipped bounds may intentionally
	// describe an empty area, so only paired selection points are normalized.
	const IntType left;
	const IntType top;
	const IntType right;
	const IntType bottom;

	[[nodiscard]] static Me FromCorners(const PointType& first, const PointType& second)
	{
		return { t_min(first.GetX2(), second.GetX2()), t_min(first.GetY2(), second.GetY2()),
			t_max(first.GetX2(), second.GetX2()), t_max(first.GetY2(), second.GetY2()) };
	}

	//!左上座標 (TopLeft)
	PointType UpperLeft() const
	{
		return PointType(left,top);
	}
	//!右下座標 (BottomRight)
	PointType LowerRight() const
	{
		return PointType(right,bottom);
	}

	//!ヒットチェック
	bool PtInRect(const PointType& pt) const
	{
		return pt.x>=left && pt.x<right && pt.y>=top && pt.y<bottom;
	}

	[[nodiscard]] Me United(const Me& other) const
	{
		return { t_min(left, other.left), t_min(top, other.top),
			t_max(right, other.right), t_max(bottom, other.bottom) };
	}
};
#endif /* SAKURA_CSTRICTRECT_B41F0F96_8886_4ED1_B6FE_1B4EA70F58D8_H_ */
