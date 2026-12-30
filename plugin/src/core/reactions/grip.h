// One hold per actor, even during a hand swap. No engine references cross the callback boundary.
#pragma once

#include <cmath>
#include <cstdint>

namespace delirium::grip
{
	// In Havok units. A moving wrist alone is not a throw. Check the whole body's momentum
	// and reject temporarily keyframed bodies and mass/inertia or velocity spikes.
	struct Motion
	{
		float mass{}, px{}, py{}, pz{};
		int count{}, moving{};
		bool sane{ true };

		void Add(const float* inverse, const float* linear, const float* angular)
		{
			for (int i = 0; i < 3; ++i) {
				if (!(inverse[i] > 0 && std::isfinite(inverse[i])) || !(std::abs(angular[i]) <= 45.0f)) {
					sane = false;
					return;
				}
			}
			const float speed = std::hypot(linear[0], linear[1], linear[2]);
			if (!(inverse[3] >= 0.001f && inverse[3] <= 100.0f) || !(speed <= 32.0f)) {
				sane = false;
				return;
			}
			const float m = 1.0f / inverse[3];
			mass += m;
			px += m * linear[0];
			py += m * linear[1];
			pz += m * linear[2];
			++count;
			if (speed >= 1.0f) {
				++moving;
			}
		}

		bool Moving(float minimum) const
		{
			return sane && count >= 6 && moving * 2 >= count && std::hypot(px, py, pz) >= mass * minimum;
		}
	};

	struct Hold
	{
		unsigned hands{};
		std::uint64_t ticket{};
		bool dropped{}, ready{};
		Motion previous{};
		float sampleAt{};

		bool Grab(unsigned hand, std::uint64_t next)
		{
			const bool first = !hands;
			if (first) {
				*this = {};
				ticket = next;
			}
			hands |= hand;
			return first;
		}

		bool Drop(unsigned hand, bool otherReleased = false)
		{
			if (!(hands & hand)) {
				return false;
			}
			// HIGGS can suppress the first drop for a two-handed grip on the same body.
			hands = otherReleased ? 0u : hands & ~hand;
			dropped = !hands;
			return dropped;
		}

		bool StillHeld(std::uint64_t expected) const { return hands && ticket == expected; }

		bool Sample(float elapsed, const Motion& current, float minimum)
		{
			ready = false;
			if (!dropped || hands || elapsed < 0.12f || !current.Moving(minimum)) {
				previous = {};
				return false;
			}
			const float dt = elapsed - sampleAt;
			if (previous.count == current.count && dt >= 0.004f && dt <= 0.08f &&
			    std::abs(previous.mass - current.mass) <= current.mass * 0.02f) {
				const float change = std::hypot(current.px / current.mass - previous.px / previous.mass,
					current.py / current.mass - previous.py / previous.mass, current.pz / current.mass - previous.pz / previous.mass);
				ready = change <= 0.6f + 25.0f * dt;
			}
			previous = current;
			sampleAt = elapsed;
			return ready;
		}
	};
}
