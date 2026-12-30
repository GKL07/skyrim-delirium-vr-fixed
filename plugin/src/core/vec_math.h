#pragma once

#include "engine.h"
#include "vec_ops.h"

namespace delirium
{
	inline Q FromMat(const RE::NiMatrix3& m)
	{
		const float r00 = m.entry[0][0], r11 = m.entry[1][1], r22 = m.entry[2][2];
		Q           q;
		const float tr = r00 + r11 + r22;
		if (tr > 0) {
			const float s = std::sqrt(tr + 1.0f) * 2;
			q = { (m.entry[2][1] - m.entry[1][2]) / s, (m.entry[0][2] - m.entry[2][0]) / s, (m.entry[1][0] - m.entry[0][1]) / s, 0.25f * s };
		} else if (r00 > r11 && r00 > r22) {
			const float s = std::sqrt(1.0f + r00 - r11 - r22) * 2;
			q = { 0.25f * s, (m.entry[0][1] + m.entry[1][0]) / s, (m.entry[0][2] + m.entry[2][0]) / s, (m.entry[2][1] - m.entry[1][2]) / s };
		} else if (r11 > r22) {
			const float s = std::sqrt(1.0f + r11 - r00 - r22) * 2;
			q = { (m.entry[0][1] + m.entry[1][0]) / s, 0.25f * s, (m.entry[1][2] + m.entry[2][1]) / s, (m.entry[0][2] - m.entry[2][0]) / s };
		} else {
			const float s = std::sqrt(1.0f + r22 - r00 - r11) * 2;
			q = { (m.entry[0][2] + m.entry[2][0]) / s, (m.entry[1][2] + m.entry[2][1]) / s, 0.25f * s, (m.entry[1][0] - m.entry[0][1]) / s };
		}
		const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
		return { q.x / n, q.y / n, q.z / n, q.w / n };
	}

	inline float Angle(Q a, const Q& b)
	{
		const float d = std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
		return 2.0f * std::acos(std::min(d, 1.0f));
	}

	inline RE::NiMatrix3 ToMat(const Q& q)
	{
		RE::NiMatrix3 m;
		const float   xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z, xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
		const float   wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
		m.entry[0][0] = 1 - 2 * (yy + zz);
		m.entry[0][1] = 2 * (xy - wz);
		m.entry[0][2] = 2 * (xz + wy);
		m.entry[1][0] = 2 * (xy + wz);
		m.entry[1][1] = 1 - 2 * (xx + zz);
		m.entry[1][2] = 2 * (yz - wx);
		m.entry[2][0] = 2 * (xz - wy);
		m.entry[2][1] = 2 * (yz + wx);
		m.entry[2][2] = 1 - 2 * (xx + yy);
		return m;
	}
}
