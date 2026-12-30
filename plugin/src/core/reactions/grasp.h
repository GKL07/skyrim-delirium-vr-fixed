// Held reactions work in metres in the same world frame as the Delirium character.
#pragma once

#include "vec_ops.h"
#include <algorithm>
#include <array>
#include <cstdint>

namespace delirium::grasp
{
	struct Contacts
	{
		int parts[2]{ -1, -1 };
		std::uint64_t revision{};

		bool Has(int first, int last) const
		{
			return (parts[0] >= first && parts[0] <= last) || (parts[1] >= first && parts[1] <= last);
		}
		bool Free(int part) const
		{
			// Leave the whole constrained limb alone, including when a second hand joins.
			if (part >= 13) {
				return part <= 16 ? !Has(13, 16) : !Has(17, 20);
			}
			if (part >= 1 && part <= 6) {
				return part <= 3 ? !Has(1, 3) : !Has(4, 6);
			}
			return part >= 7 && part <= 10 && !Has(7, 12);
		}
	};

	inline float Dot(V3 x, V3 y) { return x.x * y.x + x.y * y.y + x.z * y.z; }
	inline V3 Cross(V3 x, V3 y)
	{
		return { x.y * y.z - x.z * y.y, x.z * y.x - x.x * y.z, x.x * y.y - x.y * y.x };
	}
	inline float Length(V3 v) { return std::sqrt(Dot(v, v)); }
	inline V3 Unit(V3 v, V3 fallback)
	{
		const float len = Length(v);
		return len > 1e-5f ? Scl(v, 1.0f / len) : fallback;
	}
	inline V3 Limit(V3 v, float cap)
	{
		const float len = Length(v);
		return len > cap ? Scl(v, cap / len) : v;
	}
	inline Q Swing(V3 from, V3 to)
	{
		from = Unit(from, { 0, 0, 1 });
		to = Unit(to, from);
		V3 v = Cross(from, to);
		const float w = 1.0f + Dot(from, to);
		if (w < 1e-5f) {
			v = Unit(Cross(from, std::abs(from.x) < 0.7f ? V3{ 1, 0, 0 } : V3{ 0, 1, 0 }), { 0, 0, 1 });
			return { v.x, v.y, v.z, 0 };
		}
		const float s = 1.0f / std::sqrt(w * w + Dot(v, v));
		return { v.x * s, v.y * s, v.z * s, w * s };
	}

	// Solve for a wrist or ankle with fixed segment lengths. Keep a little bend at full extension.
	struct Bend
	{
		V3 joint, end;
	};
	inline Bend Solve(V3 root, V3 goal, V3 pole, float upper, float lower)
	{
		if (!(upper > 0.01f && lower > 0.01f)) {
			return { root, root };
		}
		const V3 delta = Sub(goal, root);
		const V3 axis = Unit(delta, { 0, 0, -1 });
		const float span = std::clamp(Length(delta), std::abs(upper - lower) + 0.01f, upper + lower - 0.003f);
		const float along = (span * span + upper * upper - lower * lower) / (2.0f * span);
		const float width = std::sqrt(std::max(0.0f, upper * upper - along * along));
		const V3 side = Unit(Cross(axis, std::abs(axis.z) < 0.9f ? V3{ 0, 0, 1 } : V3{ 1, 0, 0 }), { 0, 1, 0 });
		const V3 bend = Unit(Sub(pole, Scl(axis, Dot(axis, pole))), side);
		return { Add(root, Add(Scl(axis, along), Scl(bend, width))), Add(root, Scl(axis, span)) };
	}

	using Bones = std::array<V3, 21>;
	struct Frame
	{
		V3 left, up, front;
		explicit Frame(const Bones& p)
		{
			up = Unit(Sub(p[11], p[0]), { 0, 0, 1 });
			left = Unit(Sub(p[14], p[18]), { -1, 0, 0 });
			front = Unit(Cross(left, up), { 0, 1, 0 });
			left = Cross(up, front);
		}
	};

	struct Footing
	{
		V3 ankle[2]{}, front{};
		bool reachable[2]{}, supported{};
		bool NearGround() const { return supported || reachable[0] || reachable[1]; }
	};

	template <class Floor>
	Footing ProbeFeet(const Bones& p, const Frame& frame, Contacts contacts, float scale, V3 com, V3 velocity, bool upright, Floor floor)
	{
		const V3 lead = Limit({ com.x - p[0].x + velocity.x * 0.16f, com.y - p[0].y + velocity.y * 0.16f, 0 }, 0.17f * scale);
		const V3 left = Unit({ frame.left.x, frame.left.y, 0 }, { -1, 0, 0 });
		Footing result;
		result.front = { left.y, -left.x, 0 };
		for (int side = 0; side < 2; ++side) {
			const int hip = 1 + side * 3;
			if (!contacts.Free(hip) || !upright) {
				continue;
			}
			// Probe under the intended foot and the existing foot separately. A target
			// across a gap can invite a step, but only a loaded foot permits a set-down.
			const V3 foot = p[hip + 2];
			const float length = Length(Sub(p[hip], p[hip + 1])) + Length(Sub(p[hip + 1], foot));
			result.ankle[side] = Add(Add(p[0], lead), Scl(left, (side == 0 ? 0.155f : -0.155f) * scale));
			float ground{};
			if (floor(result.ankle[side], ground)) {
				result.ankle[side].z = ground + 0.095f * scale;
				result.reachable[side] = p[hip].z > ground + 0.42f * scale &&
					Length(Sub(result.ankle[side], p[hip])) < length + 0.24f * scale;
			}
			if (floor(foot, ground) && p[hip].z > ground + 0.56f * scale &&
			    std::abs(foot.z - ground - 0.095f * scale) < 0.105f * scale &&
			    std::hypot(com.x - foot.x, com.y - foot.y) < 0.38f * scale) {
				result.supported = true;
			}
		}
		return result;
	}

	struct State
	{
		bool active{}, ready{}, recovering{};
		Contacts contacts;
		float fade{}, support{}, recoveryAge{}, recoveryLimit{}, planted{};
		std::array<float, 21> weight{};
		std::array<Q, 21> pose{};  // desired Delirium part orientations, world

		// Smooth near-ground extension. Require a real, walkable surface and an upright
		// trunk for a set-down. Hanging over a ledge must never act like a planted foot.
		bool Update(float dt, bool held, bool upright, bool nearGround, bool supported, V3 velocity, bool ragdoll = false)
		{
			const float horizontal = std::hypot(velocity.x, velocity.y);
			const bool quiet = horizontal < 0.95f && std::abs(velocity.z) < 0.85f;
			support += ((nearGround && upright ? 1.0f : 0.0f) - support) * (1.0f - std::exp(-dt / 0.085f));
			if (held) {
				recovering = false;
				recoveryAge = 0;
				fade += (1.0f - fade) * (1.0f - std::exp(-dt / 0.105f));
				planted = supported && upright && quiet ? std::min(0.2f, planted + dt) : 0.0f;
				return true;
			}
			if (!recovering) {
				if (!supported || !upright || !quiet || planted < 0.045f) {
					return false;
				}
				recovering = true;
				// A tugged actor needs leg support until Skyrim starts its get-up.
				// The upright path hands back to PLANCK sooner.
				recoveryLimit = ragdoll ? 3.0f : 0.70f;
			}
			recoveryAge += dt;
			fade *= std::exp(-dt / 0.10f);
			return upright && nearGround && horizontal < 1.65f && std::abs(velocity.z) < 1.6f && recoveryAge < recoveryLimit;
		}

		void Limb(const Bones& p, const std::array<Q, 21>& rot, int first, V3 goal, V3 pole, float blend)
		{
			if (!contacts.Free(first) || blend < 0.001f) {
				return;
			}
			const V3 upper = Sub(p[first + 1], p[first]), lower = Sub(p[first + 2], p[first + 1]);
			const float u = Length(upper), l = Length(lower);
			if (!(u > 0.04f && l > 0.04f && u < 1.5f && l < 1.5f)) {
				return;
			}
			const auto solution = Solve(p[first], goal, pole, u, l);
			const V3 aim = Sub(solution.joint, p[first]), fore = Sub(solution.end, solution.joint);
			// Turn the elbow/knee hinge with the limb, preserving the original twist on a straight limb.
			const Q swing = Swing(upper, aim);
			const V3 bent = Rot(swing, lower);
			const V3 axis = Unit(aim, { 0, 0, -1 });
			const V3 a = Cross(axis, bent), b = Cross(axis, fore);
			const float turn = Length(a) > l * 0.15f ? std::atan2(Dot(axis, Cross(a, b)), Dot(a, b)) : 0.0f;
			const float s = std::sin(turn * 0.5f);
			const Q twist{ axis.x * s, axis.y * s, axis.z * s, std::cos(turn * 0.5f) };
			const Q delta = Mul(twist, swing);
			pose[first] = Mul(delta, rot[first]);
			pose[first + 1] = Mul(Mul(Swing(Rot(delta, lower), fore), delta), rot[first + 1]);
			weight[first] = weight[first + 1] = blend;
		}

		void Reach(const Bones& p, const std::array<Q, 21>& rot, const Frame& frame, float scale)
		{
			const bool neck = contacts.Has(11, 12);
			for (int i = 0; i < 2; ++i) {
				const int arm = i == 0 ? 14 : 18;
				if (!contacts.Free(arm)) {
					continue;
				}
				const V3 out = Scl(frame.left, i == 0 ? 1.0f : -1.0f);
				int part = contacts.parts[i] >= 0 ? contacts.parts[i] : contacts.parts[1 - i];
				if (part < 0 || part >= 21) {
					continue;
				}
				// Aim the palm at the collar, leaving room for the other hand and the player's grip.
				V3 palm = neck ? Add(p[11], Scl(Add(Scl(out, 0.078f), Add(Scl(frame.front, 0.075f), Scl(frame.up, 0.035f))), scale)) :
				                 Add(p[part], Scl(Add(Scl(out, 0.06f), Scl(frame.front, 0.07f)), scale));
				const V3 pole = Add(Scl(frame.up, -1.0f), Add(Scl(out, 0.65f), Scl(frame.front, 0.55f)));
				const auto hint = Solve(p[arm], palm, pole, Length(Sub(p[arm + 1], p[arm])) + 0.02f,
					Length(Sub(p[arm + 2], p[arm + 1])) + 0.08f * scale);
				const V3 fingers = Unit(Sub(palm, hint.joint), frame.up);
				const V3 wrist = Sub(palm, Scl(fingers, 0.075f * scale));
				Limb(p, rot, arm, wrist, pole, fade);
				if (weight[arm] > 0) {
					pose[arm + 2] = Mul(Swing(Rot(rot[arm + 2], { 0, -1, 0 }), fingers), rot[arm + 2]);
					weight[arm + 2] = fade;
				}
			}
		}
	};
}
