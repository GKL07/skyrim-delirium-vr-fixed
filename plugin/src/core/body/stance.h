#pragma once

#include <algorithm>
#include <cmath>

namespace delirium::stance
{
	// Horizontal capture point of an inverted pendulum. Distance beyond the
	// segment between foot centres estimates how urgently a step is needed.
	// These are kinematic estimates, not contact flags (stairs may lift one foot).
	struct Support
	{
		float risk{};
		float right{ 0.5f };
	};

	inline Support Estimate(const float* left, const float* right, const float* com, const float* velocity, float scale)
	{
		const float height = std::clamp(com[2] - std::min(left[2], right[2]), 0.35f * scale, 1.25f * scale);
		const float horizon = std::sqrt(height / 9.81f);
		const float x = com[0] - left[0] + velocity[0] * horizon;
		const float y = com[1] - left[1] + velocity[1] * horizon;
		const float dx = right[0] - left[0], dy = right[1] - left[1];
		const float width2 = dx * dx + dy * dy;
		const float t = width2 > 1e-5f ? std::clamp((x * dx + y * dy) / width2, 0.0f, 1.0f) : 0.5f;
		const float ex = x - t * dx, ey = y - t * dy;
		const float beyond = std::sqrt(ex * ex + ey * ey) / scale;
		// Allow a foot length's worth of ankle correction before calling for a step.
		const float risk = std::clamp((beyond - 0.13f) / 0.32f, 0.0f, 1.0f);
		return { risk, t };
	}

	inline float Approach(float current, float target, float dt, float seconds)
	{
		return current + (target - current) * (1.0f - std::exp(-dt / seconds));
	}

	// Preserve more extensor strength under the body, let the free knee bend.
	inline float LegStrength(float yield, float instability, float load)
	{
		const float factor = 1.25f - 0.5f * load;
		return std::clamp(1.0f - yield * instability * factor, 0.38f, 1.0f);
	}
}
