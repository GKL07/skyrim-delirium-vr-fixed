#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

namespace delirium::impact
{
	// Relative velocity in m/s. The contact normal points from the runner to the
	// person they bump. Sliding past a shoulder transfers little tangential speed.
	struct Bump
	{
		float x, y, scale;
	};

	inline Bump RunIn(float nx, float ny, float vx, float vy)
	{
		const float approach = std::max(0.0f, nx * vx + ny * vy);
		const float tx = vx * ny - vy * nx;
		const float drag = std::clamp(0.22f * tx, -0.45f * approach, 0.45f * approach);
		const float speed = std::sqrt(approach * approach + drag * drag);
		if (speed < 0.05f) {
			return { nx, ny, 0.0f };
		}
		return { (approach * nx + drag * ny) / speed, (approach * ny - drag * nx) / speed,
			std::min(speed / 4.0f, 1.5f) };
	}

	// Ground-plane velocities in m/s, sampled at the bump before Skyrim changes either
	// controller. A fast pedestrian hitting a stationary horse is not a charge.
	struct Contact
	{
		Bump bump{};
		float relative{}, closing{}, mountSpeed{};
		float along{}, up{}, offset{};  // whole-body speed change and signed chest contact offset (m)
	};

	inline Contact RunInto(float nx, float ny, float sx, float sy, float tx, float ty, bool mount, float push)
	{
		const float vx = sx - tx, vy = sy - ty;
		Contact c;
		c.relative = std::hypot(vx, vy);
		c.closing = nx * vx + ny * vy;
		if (!std::isfinite(c.relative) || !std::isfinite(c.closing)) {
			return {};
		}
		c.bump = RunIn(nx, ny, vx, vy);
		if (!mount || !(push > 0.0f)) {
			return c;
		}
		c.mountSpeed = std::hypot(sx, sy);
		const float into = nx * sx + ny * sy;
		if (c.mountSpeed < 6.0f || into < 2.5f || c.closing < 3.5f) {
			// A solid slower contact costs a bigger recovery step. A brush stays light.
			if (into > 1.5f && c.closing > 2.0f) {
				c.bump.scale *= 1.35f;
			}
			return c;
		}
		// The horse carries the torso through contact. A glancing blow turns the
		// shoulder nearest the horse. Limit lift and speed even for modded mounts.
		const float strength = std::clamp(push / 50.0f, 0.0f, 1.5f);
		c.along = std::min(6.2f, 0.62f * c.closing * strength);
		c.up = std::min(1.15f, c.along * 0.18f);
		c.offset = 0.15f * std::clamp((nx * sy - ny * sx) / c.mountSpeed, -1.0f, 1.0f);
		return c;
	}

	// Apply the turning impulse to the chest even when a hand is in front of it.
	// The force point shifts toward the passing shoulder on an oblique hit.
	template <class Api, class Agent>
	float HorseTumble(const Api& api, Agent* agent, int chest, float dx, float dy, float offset, float scale)
	{
		const float speed = std::hypot(dx, dy);
		float at[3]{};
		if (!(speed > 0.0f) || !(scale > 0.0f) || api.nm_agent_get_part_transform(agent, chest, at, nullptr) < 0) {
			return 0.0f;
		}
		const float t = std::min(25.0f, 4.0f * speed * scale);
		at[0] -= offset * dy / speed;
		at[1] += offset * dx / speed;
		const float j[]{ t * dx / speed, t * dy / speed, 0.0f };
		return api.nm_agent_apply_impulse(agent, chest, at, j) < 0 ? 0.0f : t;
	}

	struct Split
	{
		float local, head, pelvis, shared;
	};

	// Keep one impulse budget. Light parts saturate first (8 m/s of local
	// recoil), passing the rest through the body without a second torque.
	inline Split Distribute(float push, int part, float mass, float pelvisShare, float headShare)
	{
		const float pelvis = push * std::clamp(pelvisShare, 0.0f, 1.0f);
		// A strike to the legs should not whip the head independently. A direct
		// head hit already has a local impulse there.
		const float coupling = part >= 7 && part <= 11 ? 1.0f : part >= 13 ? 0.25f : 0.0f;
		const float head = std::min(16.0f, (push - pelvis) * std::clamp(headShare * coupling, 0.0f, 0.25f));
		const float available = push - pelvis - head;
		const float limit = 8.0f * std::max(mass, 0.1f);
		const float ratio = available / limit;
		const float local = available / std::sqrt(1.0f + ratio * ratio);
		return { local, head, pelvis, available - local };
	}

	// Same code runs against the dynamically loaded DLL and the offline SDK test.
	template <class Api, class Agent>
	void Apply(const Api& api, Agent* agent, const std::array<float, 21>& masses, int part,
		const float* at, const float* dir, float push, float pelvisShare, float headShare)
	{
		const float total = std::accumulate(masses.begin(), masses.end(), 0.0f);
		if (total <= 0.0f) {
			const float j[3]{ dir[0] * push, dir[1] * push, dir[2] * push };
			api.nm_agent_apply_impulse(agent, part, at, j);
			return;
		}
		const auto s = Distribute(push, part, masses[part], pelvisShare, headShare);
		auto impulse = [&](int index, float amount, const float* contact) {
			if (amount <= 0.0f) {
				return;
			}
			float p[3]{};
			api.nm_agent_get_part_transform(agent, index, p, nullptr);
			if (contact) {
				// A delayed event may carry a position well outside the current body.
				const float x = contact[0] - p[0], y = contact[1] - p[1], z = contact[2] - p[2];
				const float radius = std::sqrt(x * x + y * y + z * z);
				const float scale = 0.16f / std::max(0.16f, radius);
				p[0] += x * scale;
				p[1] += y * scale;
				p[2] += z * scale;
			}
			const float j[3]{ dir[0] * amount, dir[1] * amount, dir[2] * amount };
			api.nm_agent_apply_impulse(agent, index, p, j);
		};
		impulse(part, s.local, at);
		impulse(12, s.head, nullptr);
		impulse(0, s.pelvis, nullptr);
		if (s.shared > 0.0f) {
			const float speed = s.shared / total;
			const float dv[3]{ dir[0] * speed, dir[1] * speed, dir[2] * speed };
			api.nm_agent_add_velocity(agent, dv);
		}
	}
}
