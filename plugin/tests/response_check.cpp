// Standalone check against the Delirium SDK. Run with plugin/data/skyrim_character.json.
#include "body/stance.h"
#include "reactions/impact.h"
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
	assert(argc == 2);
	std::ifstream file(argv[1]);
	const std::string json{ std::istreambuf_iterator<char>(file), {} };
	assert(nm_init_character_file(argv[1]) >= 0);
	auto* build = nm_build_from_character(json.c_str());
	auto* world = nm_world_create();
	assert(build && world && nm_world_add_floor(world, 0, 0, 0, 50) >= 0);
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
