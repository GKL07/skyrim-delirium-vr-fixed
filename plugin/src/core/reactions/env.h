#pragma once
// Environment-aware reactions (reactions/env.cpp): walls and tall props (balancerCollisionsReaction),
// low railings / stall counters / crates / fences (fallOverWall), drop-offs ahead (teeter),
// stairs/steep slopes while down (rollDownStairs), water immersion (buoyancy),
// perched clutter slide-off, and active dangling / trapped-limb struggle.

namespace delirium
{
	struct EnvState
	{
		float nextCheck{ 0.0f };     // age of next probe (throttled to ~10 Hz)
		bool  wall{};                // balancerCollisionsReaction or fallOverWall sent
		bool  teeter{};              // teeter sent near a drop-off
		bool  stairs{};              // rollDownStairs active on a slope / stairs
		float stairsStill{ 0.0f };   // seconds moving slowly while rollDownStairs is active
		bool  water{};               // buoyancy active in water
		bool  perched{};             // fallen body is draped over a steep/elevated clutter edge (box/stall/railing)
		float perchedFor{ 0.0f };    // seconds spent draped on clutter (softens joints to help slide off, capped)
		bool  dangling{};            // fallen body is suspended or has a foot hooked above pelvis/head (active arm struggle)
		float danglingFor{ 0.0f };   // seconds spent actively dangling/struggling (blocks default get-up)
		float dangleNudgeAt{ 0.0f }; // next periodic pull-free impulse timestamp while dangling
	};
}
