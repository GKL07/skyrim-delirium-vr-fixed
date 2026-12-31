// Standalone check against the Delirium SDK. Run with plugin/data/skyrim_character.json.
#include "body/stance.h"
#include "body/pose_policy.h"
#include "reactions/impact.h"
#include "reactions/grip.h"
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

void CheckNativePose()
{
	struct State
	{
		bool vrExpectPlanck{}, vrPlanckDriven{}, vrPlanckLost{}, knockQueued{}, ragdolled{}, pinned{}, death{}, flying{};
	};
	// Simulate the entire ledge transition, including the frame after PLANCK stops
	// driving but before Skyrim acknowledges the queued knock. Cover pinned deaths too.
	for (int mask = 0; mask < 256; ++mask) {
		const State s{ bool(mask & 1), bool(mask & 2), bool(mask & 4), bool(mask & 8),
			bool(mask & 16), bool(mask & 32), bool(mask & 64), bool(mask & 128) };
		assert(pose::Native(s, true, true, false));
		assert(pose::Native(s, true, false, true));
		assert(pose::Native(s, true, false, false) == (mask != 0));
		assert(!pose::Native(s, false, false, true));
	}
	struct Body { int world; } root{ 1 }, hand{ 1 }, other{ 1 };
	struct Link { Body* body; };
	const std::array links{ Link{ &root }, Link{ &hand } };
	assert(pose::StillLinked(links, std::array{ &root, &other, &hand }));
	assert(!pose::StillLinked(links, std::array{ &root, &other }));
	assert(!pose::StillLinked(links, std::array{ &hand, &root }));
	assert(!pose::StillLinked(std::array<Link, 0>{}, std::array{ &root }));
	hand.world = 0;
	assert(!pose::StillLinked(links, std::array{ &root, &hand }));
	hand.world = 2;
	assert(!pose::StillLinked(links, std::array{ &root, &hand }));
}

void CheckHorse(NmBuild* build)
{
	using impact::RunInto;
	const auto straight = RunInto(1, 0, 9.49f, 0, 0, 0, true, 50);
	assert(straight.along > 5.5f && straight.up < 1.1f && straight.offset == 0);
	// Reconstruct a stationary target case consistent with the recorded 9.49 m/s
	// relative speed and x1.34 transfer. The original log lacks the individual vectors.
	const float across = std::sqrt(9.49f * 9.49f - 5.06f * 5.06f);
	const auto left = RunInto(1, 0, 5.06f, across, 0, 0, true, 50);
	const auto right = RunInto(1, 0, 5.06f, -across, 0, 0, true, 50);
	assert(std::abs(left.bump.scale - 1.34f) < 0.005f && left.along > 3 && left.along < straight.along);
	assert(left.offset > 0 && right.offset == -left.offset && left.bump.y == -right.bump.y);
	assert(RunInto(1, 0, 10, 0, 0, 0, false, 50).along == 0);  // pedestrian
	assert(RunInto(1, 0, 0, 0, -10, 0, true, 50).along == 0);  // stationary horse
	assert(RunInto(1, 0, 1, 10, 0, 0, true, 50).along == 0);  // graze
	assert(RunInto(1, 0, 10, 0, 8, 0, true, 50).along == 0);  // little closing speed
	assert(RunInto(1, 0, -10, 0, 0, 0, true, 50).bump.scale == 0);
	assert(RunInto(1, 0, 10, 0, 0, 0, true, 0).along == 0);
	const auto trot = RunInto(1, 0, 4, 0, 0, 0, true, 50);
	assert(trot.along == 0 && trot.bump.scale > 1);
	const auto fast = RunInto(1, 0, 90, 0, -5, 0, true, 500);
	assert(fast.along <= 6.2f && fast.up <= 1.15f);

	// Actual character rig and SDK, including the off-centre chest impulse. The
	// platform-specific Havok handoff is outside this standalone test.
	auto* world = nm_world_create();
	assert(world && nm_world_add_floor(world, 0, 0, 0, 50) >= 0);
	for (auto c : { straight, left, right, fast }) {
		for (int fps : { 45, 60, 90, 120 }) {
			for (const char* mode : { "highFall", "armsWindmillAdaptive" }) {
				const float origin[3]{}, v[]{ c.bump.x * c.along, c.bump.y * c.along, c.up };
				auto* agent = nm_agent_create(build, origin, 0, 0.3f);
				assert(agent && nm_agent_set_mode(agent, NM_MODE_LEAD) == 0);
				assert(nm_msg_begin(agent, mode) >= 0);
				assert(nm_msg_set_bool(agent, "start", 1) >= 0);
				assert(nm_msg_send(agent, world) >= 0);
				assert(nm_agent_add_velocity(agent, v) == 0);
				const float j = impact::HorseTumble(Sdk{}, agent, 10, v[0], v[1], c.offset, 1);
				assert(j > 0 && j <= 25);
				float p[3]{}, vel[3]{};
				assert(nm_agent_get_com(agent, p, vel) >= 0);
				const float start = p[0];
				assert(vel[0] > 0 && vel[2] <= 1.2f);
				for (int i = 0; i < fps * 2; ++i) {
					assert(nm_agent_step(agent, world, 1.0f / fps) >= 0);
					assert(nm_agent_get_com(agent, p, vel) >= 0);
					assert(std::isfinite(p[0] + p[1] + p[2] + nm_agent_get_kinetic_energy(agent)));
					if (i == fps / 10) {
						assert(p[0] - start > 0.12f);
					}
				}
				assert(p[2] < 0.85f && p[2] > -0.10f);
				nm_agent_destroy(agent);
			}
		}
	}
	nm_world_destroy(world);
}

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
	CheckNativePose();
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
	CheckHorse(build);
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
