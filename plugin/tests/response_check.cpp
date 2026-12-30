// Standalone check against the Delirium SDK. Run with plugin/data/skyrim_character.json.
#include "body/stance.h"
#include "reactions/impact.h"
#include "reactions/grip.h"
#include "reactions/grasp.h"
#include "reactions/flight.h"
#include <delirium_physics.h>
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#ifdef NDEBUG
#error This check requires assertions
#endif

using namespace delirium;

struct Sdk
{
	decltype(&::nm_agent_get_part_transform) nm_agent_get_part_transform = ::nm_agent_get_part_transform;
	decltype(&::nm_agent_apply_impulse) nm_agent_apply_impulse = ::nm_agent_apply_impulse;
	decltype(&::nm_agent_add_velocity) nm_agent_add_velocity = ::nm_agent_add_velocity;
};

void CheckGrip()
{
	auto moving = [](float x, float z) {
		grip::Motion motion;
		const float inverse[]{ 1, 1, 1, 0.2f }, linear[]{ x, 0, z }, angular[]{ 0, 1, 0 };
		for (int i = 0; i < 12; ++i) {
			motion.Add(inverse, linear, angular);
		}
		return motion;
	};
	const auto throwBody = moving(4, -2);
	grip::Hold hold;
	assert(hold.Grab(1, 10) && hold.StillHeld(10));
	assert(!hold.Grab(1, 11) && !hold.Grab(2, 12));
	assert(!hold.Drop(1) && hold.StillHeld(10));
	assert(!hold.Sample(0.2f, throwBody, 2) && !hold.Sample(0.22f, throwBody, 2));
	assert(hold.Drop(2) && !hold.StillHeld(10));
	assert(!hold.Sample(0.1f, throwBody, 2) && !hold.Sample(0.13f, throwBody, 2));
	assert(hold.Sample(0.15f, moving(4, -2.2f), 2));
	assert(hold.Grab(2, 13) && !hold.ready && !hold.StillHeld(10));
	assert(!hold.Grab(1, 14) && hold.Drop(2, true));  // suppressed first drop on same rigid body
	assert(!hold.hands && !hold.Drop(1));
	const float inverse[]{ 1, 1, 1, 1 }, flick[]{ 22, 0, 0 }, spin[]{ 0, 0, 0 };
	auto wrist = moving(0, 0);
	wrist.Add(inverse, flick, spin);
	assert(!wrist.Moving(2));
	auto spike = throwBody;
	const float burst[]{ 0, 500, 0 };
	spike.Add(inverse, burst, spin);
	assert(!spike.Moving(2));
	auto invalid = throwBody;
	const float keyframed[]{ 0, 0, 0, 0 };
	invalid.Add(keyframed, flick, spin);
	assert(!invalid.Moving(2));
	assert(!hold.Sample(0.14f, throwBody, 2));
	assert(!hold.Sample(0.16f, spike, 2));
	assert(!hold.Sample(0.18f, throwBody, 2));
	assert(!hold.Sample(0.20f, moving(-4, -2), 2));  // abrupt reversal
	assert(!hold.Sample(0.22f, moving(0, -3), 2));
	assert(hold.Sample(0.24f, moving(0, -3.2f), 2));
}

void CheckGrasp(NmBuild* build, NmWorld* world)
{
	using namespace grasp;
	Bones p{}, centres{};
	std::array<Q, 21> rot{};
	const float origin[3]{};
	auto* a = nm_agent_create(build, origin, 0, 0.3f);
	assert(a && nm_agent_set_mode(a, NM_MODE_FOLLOW) == 0);
	for (int i = 0; i < 21; ++i) {
		float j[3]{}, c[3]{}, q[4]{};
		assert(nm_build_part_joint(build, i, j) >= 0);
		assert(nm_agent_get_part_transform(a, i, c, q) == 0);
		p[i] = { j[0], j[1], j[2] };
		centres[i] = { c[0], c[1], c[2] };
		rot[i] = { q[0], q[1], q[2], q[3] };
	}
	const Frame frame(p);
	assert(frame.up.z > 0.85f);
	for (int part = 0; part < 21; ++part) {
		State g;
		g.contacts.parts[0] = part;
		g.pose = rot;
		g.fade = 1;
		g.Reach(p, rot, frame, 1);
		assert(!g.contacts.Free(part) && g.weight[part] == 0);
		for (int i = 0; i < 21; ++i) {
			const auto q = g.pose[i];
			assert(std::abs(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w - 1) < 0.001f);
		}
		if (part >= 13 && part <= 16) {
			assert(g.weight[14] == 0 && g.weight[15] == 0 && g.weight[16] == 0 && g.weight[18] > 0);
		}
		if (part == 11 || part == 12) {
			for (int arm : { 14, 18 }) {
				assert(g.weight[arm] == 1 && g.weight[arm + 1] == 1 && g.weight[arm + 2] == 1);
				V3 wrist = p[arm];
				for (int j = arm; j < arm + 2; ++j) {
					const Q change = Mul(g.pose[j], Conj(rot[j]));
					wrist = Add(wrist, Rot(change, Sub(p[j + 1], p[j])));
				}
				const V3 palm = Add(wrist, Rot(g.pose[arm + 2], { 0, -0.075f, 0 }));
				const V3 rel = Sub(palm, p[11]);
				assert(Length(rel) < 0.14f && Dot(rel, frame.front) > 0.045f);
				assert(Dot(rel, frame.left) * (arm == 14 ? 1 : -1) > 0.055f);
			}
			g.contacts.parts[1] = 19;
			g.weight.fill(0);
			g.Reach(p, rot, frame, 1);
			assert(g.weight[14] == 1 && g.weight[18] == 0 && g.weight[20] == 0);
		}
	}
	// Targets follow the NPC, even when the head is off the world axis on a dangling body.
	for (float scale : { 0.75f, 1.0f, 1.3f }) {
		for (int i = 0; i < 12; ++i) {
			const float angle = i * 0.2617994f;
			const Q yaw{ 0, 0, std::sin(angle), std::cos(angle) };
			const Q turn = Mul(yaw, { 0.24740396f, 0, 0, 0.96891242f });
			Bones moved{};
			auto rotated = rot;
			for (int j = 0; j < 21; ++j) {
				moved[j] = Add(Rot(turn, Scl(p[j], scale)), { -4, 3, 2 });
				rotated[j] = Mul(turn, rot[j]);
			}
			const Frame f(moved);
			State g;
			g.contacts.parts[0] = 11;
			g.pose = rotated;
			g.fade = 1;
			g.Reach(moved, rotated, f, scale);
			for (int arm : { 14, 18 }) {
				V3 palm = moved[arm];
				for (int k = arm; k < arm + 2; ++k) {
					palm = Add(palm, Rot(Mul(g.pose[k], Conj(rotated[k])), Sub(moved[k + 1], moved[k])));
				}
				palm = Add(palm, Rot(g.pose[arm + 2], { 0, -0.075f * scale, 0 }));
				const V3 rel = Scl(Sub(palm, moved[11]), 1.0f / scale);
				assert(std::abs(Dot(rel, f.left) - (arm == 14 ? 0.078f : -0.078f)) < 0.01f);
				assert(std::abs(Dot(rel, f.front) - 0.075f) < 0.01f);
			}
		}
	}
	// Compare a dangle just above solid ground with a cliff, a gripped leg and a set-down.
	const float floorZ = p[3].z - 0.095f;
	auto floor = [&](V3, float& z) { z = floorZ; return true; };
	const auto standing = ProbeFeet(p, frame, {}, 1, p[0], {}, true, floor);
	assert(standing.reachable[0] && standing.reachable[1] && standing.supported);
	const auto cliff = ProbeFeet(p, frame, {}, 1, p[0], {}, true, [](V3, float&) { return false; });
	assert(!cliff.NearGround());
	Contacts leg;
	leg.parts[0] = 2;
	const auto oneLeg = ProbeFeet(p, frame, leg, 1, p[0], {}, true, floor);
	assert(!oneLeg.reachable[0] && oneLeg.reachable[1]);
	for (const float h : { 0.16f, 0.70f }) {
		auto raised = p;
		for (auto& j : raised) {
			j.z += h;
		}
		const auto hanging = ProbeFeet(raised, frame, {}, 1, raised[0], {}, true, floor);
		assert(!hanging.supported && hanging.NearGround() == (h < 0.2f));
	}
	assert(!ProbeFeet(p, frame, {}, 1, p[0], {}, false, floor).NearGround());
	for (float range : { 0.0f, 0.2f, 0.7f, 5.0f }) {
		const auto bend = Solve({}, { 0, 0, -range }, { 0, 1, 0 }, 0.49f, 0.42f);
		assert(std::abs(Length(bend.joint) - 0.49f) < 1e-4f && std::abs(Length(Sub(bend.end, bend.joint)) - 0.42f) < 1e-4f);
	}
	for (int fps : { 45, 60, 90, 120 }) {
		const float dt = 1.0f / fps;
		State g;
		g.contacts.parts[0] = 11;
		g.pose = rot;
		assert(nm_msg_begin(a, "bodyBalance") >= 0);
		assert(nm_msg_set_bool(a, "start", 1) >= 0);
		assert(nm_msg_send(a, world) >= 0);
		for (int tick = 0; tick < fps; ++tick) {
			const bool nearGround = tick >= fps / 3, planted = tick >= fps * 2 / 3;
			assert(g.Update(dt, true, true, nearGround, planted, {}));
			if (!nearGround) {
				assert(g.support == 0);
			}
			g.Reach(p, rot, frame, 1);
			g.Limb(p, rot, 1, p[3], frame.front, g.support);
			g.Limb(p, rot, 4, p[6], frame.front, g.support);
			std::array<float, 21 * 7> tf{};
			std::array<float, 20> weights{};
			for (int i = 0; i < 21; ++i) {
				const float c[]{ centres[i].x, centres[i].y, centres[i].z }, q[]{ rot[i].x, rot[i].y, rot[i].z, rot[i].w };
				assert(nm_agent_set_part_state(a, i, c, q, origin, origin) == 0);
				const auto t = g.pose[i];
				const float tr[]{ c[0], c[1], c[2], t.x, t.y, t.z, t.w };
				std::copy_n(tr, 7, tf.data() + i * 7);
				if (i > 0) {
					weights[i - 1] = g.weight[i] * (i >= 13 ? 1.0f : 0.55f);
				}
			}
			assert(nm_agent_set_incoming_transforms(a, tf.data(), 21) >= 0);
			assert(nm_agent_set_joint_pose_weights(a, weights.data(), 20, 12.5f) >= 0);
			assert(nm_agent_step(a, world, dt) >= 0);
			std::array<float, 63> acc{};
			assert(nm_agent_get_joint_accels(a, acc.data(), 21) == 21);
			for (const auto v : acc) {
				assert(std::isfinite(v));
			}
			for (int i : { 14, 18 }) {
				assert(std::hypot(acc[i * 3], acc[i * 3 + 1], acc[i * 3 + 2]) > 0.001f);
			}
		}
		assert(g.fade > 0.99f && g.support > 0.99f && g.planted > 0.15f);
		for (const V3 velocity : { V3{ 3, 0, 0 }, V3{ 0, 0, 4 }, V3{ 0, 0, -3 } }) {
			auto thrown = g;
			assert(!thrown.Update(dt, false, true, true, true, velocity));
		}
		assert(!g.Update(dt, false, true, false, false, {}));
		assert(!g.Update(dt, false, false, true, true, {}));
		assert(g.Update(dt, false, true, true, true, {}) && g.recovering);
		auto tugged = g;
		tugged.recovering = false;
		tugged.recoveryAge = 0.0f;
		for (int i = 0; i < fps; ++i) {
			assert(tugged.Update(dt, false, true, true, true, {}, true));
		}
		assert(!tugged.Update(dt, false, true, false, false, {}, true));
		auto caught = g;
		assert(caught.Update(dt, true, true, true, true, {}) && !caught.recovering);
		while (g.Update(dt, false, true, true, true, {})) {
			assert(g.recoveryAge < 0.70f);
		}
		assert(g.recoveryAge <= 0.701f + dt && g.fade < 0.002f);
	}
	nm_agent_destroy(a);
}

void CheckFlight(NmBuild* build)
{
	auto* world = nm_world_create();
	assert(world && nm_world_add_floor(world, 0, 0, 0, 20) == 0);
	const auto ray = [&](const float* from, const float* dir, float len, float* d, float* n) {
		return nm_world_raycast(world, from, dir, len, d, n);
	};
	const float low[]{ 0, 0, 0.5f }, high[]{ 0, 0, 4 };
	const float level[]{ 5, 0, 0 }, upward[]{ 0, 0, 5 }, down[]{ 0, 0, -12 };
	const auto ground = flight::Predict(low, level, ray);
	assert(ground && ground->floor && std::abs(ground->time - std::sqrt(1.0f / 9.8f)) < 0.01f);
	assert(!flight::Predict(low, upward, ray) && !flight::Predict(high, level, ray));
	const auto drop = flight::Predict(high, down, ray);
	assert(drop && drop->floor && drop->approach > 12);
	const float vertices[]{ 1, -2, 0, 1, -2, 2, 1, 2, 2, 1, 2, 0 };
	const std::uint32_t triangles[]{ 0, 1, 2, 0, 2, 3 };
	assert(nm_world_add_mesh(world, vertices, 4, triangles, 2, nullptr) >= 0);
	const auto wall = flight::Predict(low, level, ray);
	assert(wall && !wall->floor && std::abs(wall->time - 0.2f) < 0.001f);
	assert(wall->position[2] < 0.35f && wall->approach > 4.9f);
	const float behind[]{ -5, 0, 0 };
	const auto away = flight::Predict(low, behind, ray);
	assert(away && away->floor);
	const float grazing[]{ 1, 5, 0 };
	const float close[]{ 0.9f, 0, 0.5f };
	assert(!flight::Predict(close, grazing, ray));
	for (int fps : { 45, 60, 90, 120 }) {
		flight::Descent state;
		const float dt = 1.0f / fps;
		assert(!state.Landed(0.5f, dt, 0, false));  // apex
		assert(!state.Landed(3.5f, dt, -9, true));  // still falling
		assert(!state.Landed(3.6f, dt, 2, true));   // bounce
		int frames = 1;
		while (!state.Landed(3.6f + frames * dt, dt, 0.1f, true)) {
			++frames;
		}
		assert(frames * dt >= 0.04f && frames * dt < 0.04f + dt);
		assert(state.Severity() > 0.75f && state.Severity() < 1);
	}
	// Deliver the new brace parameters to a real SDK character and step it through contact.
	auto* agent = nm_agent_create(build, low, 0, 0.3f);
	assert(agent && nm_agent_set_mode(agent, NM_MODE_LEAD) == 0);
	assert(nm_agent_add_velocity(agent, level) == 0);
	assert(nm_msg_begin(agent, "highFall") >= 0);
	assert(nm_msg_set_bool(agent, "start", 1) >= 0);
	assert(nm_msg_send(agent, world) >= 0);
	for (const auto& hit : { *wall, *ground }) {
		assert(nm_msg_begin(agent, "braceForImpact") >= 0);
		assert(nm_msg_set_bool(agent, "start", 1) >= 0);
		assert(nm_msg_set_vec3(agent, "pos", hit.position) >= 0);
		assert(nm_msg_set_vec3(agent, "look", hit.position) >= 0);
		assert(nm_msg_set_float(agent, "bodyStiffness", std::clamp(7.0f + 0.5f * hit.approach, 8.0f, 12.0f)) >= 0);
		assert(nm_msg_send(agent, world) >= 0);
		for (int i = 0; i < 30; ++i) {
			assert(nm_agent_step(agent, world, 1.0f / 60) >= 0);
			assert(std::isfinite(nm_agent_get_kinetic_energy(agent)));
		}
	}
	nm_agent_destroy(agent);
	nm_world_destroy(world);
}

void CheckResponse()
{
	const auto direct = impact::RunIn(1, 0, 4, 0);
	const auto brush = impact::RunIn(1, 0, 0.5f, 4);
	assert(direct.scale == 1 && direct.x == 1 && direct.y == 0);
	assert(brush.scale < 0.2f && brush.y > 0 && brush.y < brush.x);
	assert(impact::RunIn(1, 0, -2, 3).scale == 0);
	assert(impact::RunIn(1, 0, 20, 0).scale == 1.5f);
	for (int part = 0; part < 21; ++part) {
		for (float pelvis : { 0.0f, 0.25f, 1.0f }) {
			for (float push : { 0.0f, 10.0f, 75.0f, 200.0f }) {
				const auto s = impact::Distribute(push, part, 1.0f, pelvis, 0.3f);
				assert(s.local >= 0 && s.local <= 8 && s.shared >= 0 && s.head >= 0 && s.head <= 16);
				assert(std::abs(s.local + s.head + s.pelvis + s.shared - push) < 0.0001f);
				if (part <= 6 || part == 12) {
					assert(s.head == 0);
				}
			}
		}
	}
	const float left[]{ -0.2f, 0, 0 }, right[]{ 0.2f, 0, 0 }, com[]{ 0, 0, 1 };
	const float still[]{ 0, 0, 0 }, side[]{ 1, 0, 0 }, forward[]{ 0, 1, 0 };
	assert(stance::Estimate(left, right, com, still, 1).risk == 0);
	const auto across = stance::Estimate(left, right, com, side, 1);
	assert(across.right == 1 && across.risk < stance::Estimate(left, right, com, forward, 1).risk);
	assert(stance::Estimate(right, left, com, side, 1).right == 0);
	assert(stance::Estimate(left, left, com, side, 1).right == 0.5f);
	assert(stance::LegStrength(0.55f, 0.8f, 1) > stance::LegStrength(0.55f, 0.8f, 0));
	for (int fps : { 45, 60, 90, 120 }) {
		float value = 0.0f;
		for (int i = 0; i < fps; ++i) {
			value = stance::Approach(value, 1.0f, 1.0f / fps, 0.17f);
		}
		assert(std::abs(value - stance::Approach(0, 1, 1, 0.17f)) < 1e-5f);
	}
}

float Trial(NmWorld* world, NmBuild* build, const std::array<float, 21>& masses, int part, float push, bool revised)
{
	const float origin[3]{}, dir[]{ 0, 1, 0 };
	auto* agent = nm_agent_create(build, origin, 0, 0.3f);
	assert(agent && nm_agent_set_mode(agent, NM_MODE_LEAD) == 0);
	assert(nm_agent_set_damping(agent, 1.4f) == 0);
	assert(nm_agent_set_passive_damping(agent, 5.5f) == 0);
	assert(nm_agent_set_restitution(agent, 0.1f) == 0);
	assert(nm_agent_task_balance(agent, world, nullptr, nullptr) >= 0);
	constexpr float dt = 1.0f / 60;
	for (int i = 0; i < 60; ++i) {
		assert(nm_agent_step(agent, world, dt) >= 0);
	}
	float at[3]{};
	assert(nm_agent_get_part_transform(agent, part, at, nullptr) == 0);
	assert(nm_agent_nearest_part(agent, at) == part);
	if (revised) {
		impact::Apply(Sdk{}, agent, masses, part, at, dir, push, 0, 0);
	} else {
		const float j[]{ 0, push, 0 };
		assert(nm_agent_apply_push(agent, at, j) == 0);
	}
	float peak = 0;
	for (int i = 0; i < 180; ++i) {
		assert(nm_agent_step(agent, world, dt) >= 0);
		float v[3]{}, p[3]{}, cv[3]{};
		assert(nm_agent_get_part_velocity(agent, part, v, nullptr) == 0);
		assert(nm_agent_get_com(agent, p, cv) == 0);
		const float speed = std::hypot(v[0], v[1], v[2]);
		assert(std::isfinite(speed) && std::isfinite(p[2]) && std::isfinite(nm_agent_get_kinetic_energy(agent)));
		if (i < 6) {
			peak = std::max(peak, speed);
		}
	}
	nm_agent_destroy(agent);
	return peak;
}

int main(int argc, char** argv)
{
	CheckResponse();
	CheckGrip();
	assert(argc == 2);
	std::ifstream file(argv[1]);
	const std::string json{ std::istreambuf_iterator<char>(file), {} };
	assert(nm_init_character_file(argv[1]) >= 0);
	auto* build = nm_build_from_character(json.c_str());
	auto* world = nm_world_create();
	assert(build && world && nm_world_add_floor(world, 0, 0, 0, 50) >= 0);
	CheckFlight(build);
	CheckGrasp(build, world);
	std::array<float, 21> masses{};
	for (int i = 0; i < 21; ++i) {
		assert(nm_build_part_info(build, i, &masses[i], nullptr, nullptr, nullptr) >= 0);
	}
	std::cout << "part,impulse_Ns,original_peak_mps,revised_peak_mps" << std::endl;
	for (int part : { 2, 6, 10, 12, 15, 16, 20 }) {
		for (float push : { 36.0f, 80.0f, 150.0f }) {
			const float old = Trial(world, build, masses, part, push, false);
			const float now = Trial(world, build, masses, part, push, true);
			std::cout << part << ',' << push << ',' << old << ',' << now << std::endl;
			assert(now > 0.0f);
			if (part == 16 || part == 20) {
				assert(now < old);
			}
		}
	}
	nm_world_destroy(world);
	nm_build_destroy(build);
}
