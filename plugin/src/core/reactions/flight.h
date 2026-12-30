// Short, repeatedly sampled prediction in Delirium metres. Only selects reactions.
// Skyrim or the SDK still integrates the actual motion.
#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace delirium::flight
{
	struct Contact
	{
		float position[3]{};
		float time{}, approach{};
		bool floor{};
	};

	template <class Ray>
	std::optional<Contact> Predict(const float* position, const float* velocity, Ray ray)
	{
		constexpr float gravity = 9.8f, step = 0.12f;
		float from[]{ position[0], position[1], position[2] };
		if (!(std::hypot(velocity[0], velocity[1], velocity[2]) > 1.0f)) {
			return {};
		}
		// Three chords of the flight arc, in time order. A single tangent misses a floor
		// on a level throw and can put the hands above a low wall.
		for (int i = 0; i < 3; ++i) {
			const float t = (i + 1) * step;
			const float to[]{ position[0] + velocity[0] * t, position[1] + velocity[1] * t,
				position[2] + velocity[2] * t - 0.5f * gravity * t * t };
			float dir[]{ to[0] - from[0], to[1] - from[1], to[2] - from[2] };
			const float len = std::hypot(dir[0], dir[1], dir[2]);
			if (len > 1e-4f) {
				for (float& value : dir) {
					value /= len;
				}
				float dist{}, normal[3]{};
				if (ray(from, dir, len, &dist, normal) > 0) {
					Contact contact;
					contact.time = step * (i + std::clamp(dist / len, 0.0f, 1.0f));
					contact.approach = -(normal[0] * velocity[0] + normal[1] * velocity[1] +
						normal[2] * (velocity[2] - gravity * contact.time));
					if (!(contact.approach > 1.25f)) {
						return {};  // grazing or moving away
					}
					for (int j = 0; j < 3; ++j) {
						contact.position[j] = from[j] + dir[j] * dist;
					}
					contact.floor = normal[2] > 0.5f;
					return contact;
				}
			}
			std::copy_n(to, 3, from);
		}
		return {};
	}

	struct Descent
	{
		float peak{}, settled{};
		bool bracedWall{}, bracedFloor{};

		bool Landed(float time, float dt, float vz, bool nearSurface)
		{
			peak = std::max(peak, -vz);
			// Require arrested motion, so a low pass or the apex of a throw cannot count.
			// A sustained stop following a descent also covers dynamic bodies absent from the mesh.
			const bool stopped = std::abs(vz) < 1.0f;
			settled = stopped ? settled + dt : 0.0f;
			return time > 8.0f || (time >= 0.12f && ((nearSurface && settled >= 0.04f) ||
				(peak > 1.5f && settled >= 0.18f)));
		}

		float Severity() const
		{
			// Scale with vertical kinetic energy. A 3 m/s drop is mild, 10 m/s reaches the configured cap.
			return std::clamp((peak * peak - 9.0f) / 91.0f, 0.0f, 1.0f);
		}
	};
}
