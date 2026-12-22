// Environment-aware reactions (reactions/env.h): walls, low railings / stalls / boxes, ledges,
// stairs/slopes, water, perched-on-clutter slide-off, and active dangling / trapped-limb struggle.
// Probed via Delirium's local world BVH raycast (collision.cpp) and Skyrim's cell water height.
#include "shared.h"

namespace delirium
{
	namespace
	{
		void StopMsg(NmAgent* a_agent, NmWorld* a_world, const char* a_name)
		{
			dl.nm_msg_begin(a_agent, a_name);
			dl.nm_msg_set_bool(a_agent, "start", 0);
			dl.nm_msg_send(a_agent, a_world);
		}

		void StartDangleStruggle(NmAgent* a_agent, NmWorld* a_world)
		{
			dl.nm_msg_begin(a_agent, "bodyWrithe");
			dl.nm_msg_set_bool(a_agent, "start", 1);
			dl.nm_msg_set_float(a_agent, "armStiffness", 11.5f);
			dl.nm_msg_set_float(a_agent, "backStiffness", 9.0f);
			dl.nm_msg_set_float(a_agent, "legStiffness", 6.5f);
			dl.nm_msg_set_float(a_agent, "armPeriod", 0.75f);
			dl.nm_msg_set_float(a_agent, "backPeriod", 1.15f);
			dl.nm_msg_set_float(a_agent, "legPeriod", 0.90f);
			dl.nm_msg_set_float(a_agent, "armAmplitude", 1.45f);
			dl.nm_msg_set_float(a_agent, "backAmplitude", 1.05f);
			dl.nm_msg_set_float(a_agent, "legAmplitude", 0.95f);
			dl.nm_msg_set_float(a_agent, "elbowAmplitude", 1.35f);
			dl.nm_msg_set_float(a_agent, "kneeAmplitude", 0.90f);
			dl.nm_msg_set_float(a_agent, "armDamping", 1.0f);
			dl.nm_msg_set_float(a_agent, "backDamping", 1.0f);
			dl.nm_msg_set_float(a_agent, "legDamping", 1.0f);
			dl.nm_msg_send(a_agent, a_world);
		}
	}

	void Engine::StopEnv(Active& a, bool a_keepWater)
	{
		if (a.env.wall) {
			StopMsg(a.agent, a.world, "balancerCollisionsReaction");
			StopMsg(a.agent, a.world, "fallOverWall");
			a.env.wall = false;
		}
		if (a.env.teeter) {
			StopMsg(a.agent, a.world, "teeter");
			a.env.teeter = false;
		}
		if (a.env.stairs) {
			StopMsg(a.agent, a.world, "rollDownStairs");
			a.env.stairs = false;
			a.env.stairsStill = 0.0f;
		}
		if (a.env.dangling) {
			StopMsg(a.agent, a.world, "bodyWrithe");
			a.env.dangling = false;
			a.env.danglingFor = 0.0f;
		}
		if (!a_keepWater && a.env.water) {
			StopMsg(a.agent, a.world, "buoyancy");
			a.env.water = false;
		}
		a.env.perched = false;
		a.env.perchedFor = 0.0f;
	}

	void Engine::StepEnv(Active& a, RE::Actor* a_actor, float a_dt)
	{
		if (!environment_ || !collision_ || !a_actor) {
			a.env.perched = false;
			a.env.dangling = false;
			return;
		}
		float cp[3]{}, cv[3]{};
		dl.nm_agent_get_com(a.agent, cp, cv);
		const float hSpeed = std::sqrt(cv[0] * cv[0] + cv[1] * cv[1]);

		// active rollDownStairs: turn off once settled, water-submerged, or corpse relaxed
		if (a.env.stairs) {
			a.env.stairsStill = hSpeed < 0.35f ? a.env.stairsStill + a_dt : 0.0f;
			if (a.env.stairsStill >= 0.5f || a.relaxed || a.env.water) {
				StopMsg(a.agent, a.world, "rollDownStairs");
				a.env.stairs = false;
				a.env.stairsStill = 0.0f;
			}
		}

		if (a.env.perched) {
			a.env.perchedFor += a_dt;
		}
		if (a.env.dangling) {
			a.env.danglingFor += a_dt;
		}

		if (a.age < a.env.nextCheck) {
			return;
		}
		a.env.nextCheck = a.age + 0.1f;

		const bool isDown = a.knockQueued || a.ragdolled;

		// 1. Water immersion (while down or dying on her feet, not mid-flight)
		if ((isDown || a.pinned) && a.flying == 0) {
			if (auto* cell = a_actor->GetParentCell()) {
				const RE::NiPoint3 worldPos = a.origin + RE::NiPoint3(cp[0], cp[1], cp[2]) / kUnit;
				float              waterZ = 0.0f;
				const bool         hasWater = cell->GetWaterHeight(worldPos, waterZ) && std::isfinite(waterZ) && waterZ > -1e6f && waterZ < 1e6f;
				const float        depthU = waterZ - worldPos.z;
				const bool         submerged = hasWater && depthU > 25.0f && depthU < 500.0f;
				if (submerged && !a.env.water) {
					if (a.env.stairs) {
						StopMsg(a.agent, a.world, "rollDownStairs");
						a.env.stairs = false;
						a.env.stairsStill = 0.0f;
					}
					const float wz = (waterZ - a.origin.z) * kUnit;
					const float pt[3]{ cp[0], cp[1], wz };
					const float up[3]{ 0.0f, 0.0f, 1.0f };
					const bool  inTorque = TorqueMode(a);
					dl.nm_msg_begin(a.agent, "buoyancy");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_vec3(a.agent, "surfacePoint", pt);
					dl.nm_msg_set_vec3(a.agent, "surfaceNormal", up);
					dl.nm_msg_set_float(a.agent, "buoyancy", inTorque ? 0.85f : (a.death ? 1.08f : 1.15f));
					dl.nm_msg_set_float(a.agent, "chestBuoyancy", inTorque ? 0.15f : 0.4f);
					dl.nm_msg_set_float(a.agent, "damping", 3.0f);
					dl.nm_msg_set_bool(a.agent, "righting", inTorque ? 0 : 1);
					dl.nm_msg_set_float(a.agent, "rightingStrength", 0.2f);
					dl.nm_msg_set_float(a.agent, "rightingTime", 2.0f);
					if (dl.nm_msg_send(a.agent, a.world) < 0) {
						logger::error("  buoyancy: {}", LastError());
					} else {
						a.env.water = true;
						logger::info("{:08X}: submerged (surface {:.2f} m): buoyancy", a_actor->GetFormID(), wz);
					}
				} else if (!submerged && a.env.water) {
					StopMsg(a.agent, a.world, "buoyancy");
					a.env.water = false;
				}
			}
		}

		// 2. Dangling / hooked-limb struggle & perched-on-clutter slide-off while down (living NPCs, not mid-flight).
		if (a.ragdolled && !a.death && !a.env.water && a.flying == 0) {
			float pp[3]{}, hd[3]{}, fl[3]{}, fr[3]{}, q[4]{};
			dl.nm_agent_get_part_transform(a.agent, 0, pp, q);
			dl.nm_agent_get_part_transform(a.agent, kHead, hd, q);
			dl.nm_agent_get_part_transform(a.agent, 3, fl, q);
			dl.nm_agent_get_part_transform(a.agent, 6, fr, q);
			const float down[3]{ 0.0f, 0.0f, -1.0f };
			const float probe[3]{ pp[0], pp[1], pp[2] + 0.25f };
			float       pd = 0.0f, pn[3]{};
			const bool  pHit = dl.nm_world_raycast(a.world, probe, down, 1.8f, &pd, pn) > 0;
			const float underZ = pHit ? (probe[2] - pd) : (pp[2] - 1.8f);
			// Sample 4 surrounding points (0.55 m away) to detect elevated edges & open ground direction
			float                  minAroundZ = underZ;
			V3                     openDir{ 0.0f, 0.0f, 0.0f };
			static constexpr float kOff[4][2]{ { 0.55f, 0.0f }, { -0.55f, 0.0f }, { 0.0f, 0.55f }, { 0.0f, -0.55f } };
			for (const auto& o : kOff) {
				const float sp[3]{ pp[0] + o[0], pp[1] + o[1], pp[2] + 0.25f };
				float       sd = 0.0f, sn[3]{};
				if (dl.nm_world_raycast(a.world, sp, down, 2.2f, &sd, sn) > 0) {
					const float sz = sp[2] - sd;
					if (sz < minAroundZ) {
						minAroundZ = sz;
						openDir = { o[0] / 0.55f, o[1] / 0.55f, 0.0f };
					}
				}
			}
			const float maxFootZ = std::max(fl[2], fr[2]);
			const float pelvisAbove = pp[2] - underZ;
			const float downAge = a.age - a.ragdollAge;
			const bool  slowEnough = hSpeed < 0.65f && std::abs(cv[2]) < 0.50f;
			const bool  footHooked = downAge >= 0.45f && (maxFootZ > pp[2] + 0.30f) && (pelvisAbove > 0.28f || hd[2] < pp[2] - 0.18f);
			const bool  suspendedAir = downAge >= 0.45f && (!pHit || pelvisAbove > 0.50f);
			const bool  wasDangling = a.env.dangling;
			const bool  enterDangle = slowEnough && (footHooked || suspendedAir);
			const bool  stayDangle = wasDangling && hSpeed < 1.8f && std::abs(cv[2]) < 1.5f && (footHooked || !pHit || pelvisAbove > 0.25f);
			a.env.dangling = (enterDangle || stayDangle) && a.env.danglingFor < dangleHoldMax_;

			if (a.env.dangling) {
				if (!wasDangling) {
					StartDangleStruggle(a.agent, a.world);
					a.env.dangleNudgeAt = a.age + 0.65f;
					logger::info("{:08X}: dangling/trapped ({}; pelvis {:.2f} m above floor, foot +{:.2f} m): active arm struggle",
						a_actor->GetFormID(), footHooked ? "foot hooked" : "suspended", pelvisAbove, maxFootZ - pp[2]);
				} else if (a.age >= a.env.dangleNudgeAt && a.kicks.size() < 4) {
					a.env.dangleNudgeAt = a.age + 0.65f;
					// Gentle pull-free / twist kick on torso toward open ground so a snagged ankle can work loose naturally
					V3 pushDir = openDir;
					if (pushDir.x == 0.0f && pushDir.y == 0.0f) {
						const float ang = Rand(0.0f, 6.2831853f);
						pushDir = { std::cos(ang), std::sin(ang), 0.0f };
					}
					a.kicks.push_back({ kChest, Scl(pushDir, 18.0f), { 0.0f, 0.0f, 0.15f } });
				}
				a.env.perched = false;
			} else {
				if (wasDangling) {
					StopMsg(a.agent, a.world, "bodyWrithe");
					if (a.env.danglingFor >= dangleHoldMax_) {
						// Safety unstick nudge if Havok wedged a limb past the struggle cap
						V3 pushDir = openDir;
						if (pushDir.x == 0.0f && pushDir.y == 0.0f) {
							pushDir = { 0.0f, 0.0f, 1.0f };
						}
						a.kicks.push_back({ 0, Scl(pushDir, 28.0f), {} });
					}
					logger::info("{:08X}: dangling ended after {:.1f} s", a_actor->GetFormID(), a.env.danglingFor);
				}
				const bool steepSurface = pHit && pn[2] < 0.78f;
				const bool elevatedEdge = (underZ - minAroundZ) > 0.28f;
				const bool wasPerched = a.env.perched;
				a.env.perched = (steepSurface || elevatedEdge) && a.env.perchedFor < perchedHoldMax_;
				if (a.env.perched && !wasPerched) {
					logger::info("{:08X}: draped on uneven clutter (normal z {:.2f}, drop {:.2f} m): softening limbs to slide off",
						a_actor->GetFormID(), pHit ? pn[2] : 0.0f, underZ - minAroundZ);
				}
			}
		} else {
			if (a.env.dangling) {
				StopMsg(a.agent, a.world, "bodyWrithe");
				a.env.dangling = false;
			}
			a.env.perched = false;
		}

		// 3. Stairs / steep slope while down in Skyrim's ragdoll (before limp, never mid-air)
		if (TorqueMode(a) && a.flying == 0 && !a.env.stairs && !a.env.water && !a.env.dangling && !a.relaxed && hSpeed > 0.7f) {
			const float dir[3]{ cv[0] / hSpeed, cv[1] / hSpeed, 0.0f };
			const float down[3]{ 0.0f, 0.0f, -1.0f };
			const float p0[3]{ cp[0], cp[1], cp[2] + 0.3f };
			const float p1[3]{ cp[0] + dir[0] * 0.65f, cp[1] + dir[1] * 0.65f, cp[2] + 0.4f };
			float       d0 = 0.0f, n0[3]{}, d1 = 0.0f, n1[3]{};
			const bool  hit0 = dl.nm_world_raycast(a.world, p0, down, 1.5f, &d0, n0) > 0;
			const bool  hit1 = dl.nm_world_raycast(a.world, p1, down, 2.5f, &d1, n1) > 0;
			const float z0 = p0[2] - d0, z1 = p1[2] - d1;
			const bool  steep = hit0 && n0[2] > 0.1f && n0[2] < 0.86f && (n0[0] * dir[0] + n0[1] * dir[1]) > 0.2f;
			const bool  dropStep = hit0 && hit1 && (z0 - z1) > 0.28f;
			if (steep || dropStep) {
				const float rollDir[3]{ dir[0], dir[1], -0.35f };
				dl.nm_msg_begin(a.agent, "rollDownStairs");
				dl.nm_msg_set_bool(a.agent, "start", 1);
				dl.nm_msg_set_bool(a.agent, "useCustomRollDir", 1);
				dl.nm_msg_set_vec3(a.agent, "customRollDir", rollDir);
				dl.nm_msg_set_float(a.agent, "forcemag", 0.7f);
				dl.nm_msg_set_float(a.agent, "stiffness", a.death ? 7.0f : 11.0f);
				dl.nm_msg_set_float(a.agent, "damping", 1.2f);
				dl.nm_msg_set_float(a.agent, "stiffnessDecayTime", 2.5f);
				dl.nm_msg_set_float(a.agent, "stiffnessDecayTarget", 4.0f);
				if (dl.nm_msg_send(a.agent, a.world) < 0) {
					logger::error("  rollDownStairs: {}", LastError());
				} else {
					a.env.stairs = true;
					a.env.stairsStill = 0.0f;
					logger::info("{:08X}: tumbling down {} ({:.1f} m/s): rollDownStairs", a_actor->GetFormID(),
						dropStep ? "stairs" : "a steep slope", hSpeed);
				}
			}
			return;
		}

		// 4. Stumbling on her feet (or dying on her feet): walls, low railings / fences / logs / boxes, and drop-offs
		const bool canProbeStanding = (!isDown || a.pinned) && a.flying == 0;
		if (!canProbeStanding || a.env.wall || a.env.teeter || hSpeed < 0.45f) {
			return;
		}

		float pp[3]{}, pq[4]{};
		dl.nm_agent_get_part_transform(a.agent, 0, pp, pq);
		const float dir[3]{ cv[0] / hSpeed, cv[1] / hSpeed, 0.0f };
		const float down[3]{ 0.0f, 0.0f, -1.0f };
		const float footZ = GroundZ(a, pp);

		// 4a. Wall, tall prop, waist-high fence/railing/stall, or shin-high log/curb along travel
		float       dist = 0.0f, n[3]{};
		float       hitFrom[3]{ pp[0], pp[1], pp[2] };
		bool        shinTrip = false;
		bool        obsHit = dl.nm_world_raycast(a.world, hitFrom, dir, 1.05f, &dist, n) > 0 &&
		                     std::abs(n[2]) < 0.55f && (n[0] * dir[0] + n[1] * dir[1]) < -0.35f;
		if (!obsHit) {
			hitFrom[2] = std::max(footZ + 0.45f, pp[2] - 0.35f);
			obsHit = dl.nm_world_raycast(a.world, hitFrom, dir, 0.95f, &dist, n) > 0 &&
			         std::abs(n[2]) < 0.55f && (n[0] * dir[0] + n[1] * dir[1]) < -0.35f;
		}
		if (!obsHit) {
			// Shin/ankle probe for fallen logs, low fence rails, crates, and stone curbs (20-35 cm tall)
			hitFrom[2] = footZ + 0.22f;
			obsHit = dl.nm_world_raycast(a.world, hitFrom, dir, 0.80f, &dist, n) > 0 &&
			         std::abs(n[2]) < 0.65f && (n[0] * dir[0] + n[1] * dir[1]) < -0.35f;
			shinTrip = obsHit;
		}
		if (obsHit) {
			const float hp[3]{ hitFrom[0] + dir[0] * dist, hitFrom[1] + dir[1] * dist, hitFrom[2] };
			const float hiFrom[3]{ pp[0], pp[1], footZ + 1.15f };
			float       hiDist = 0.0f, hiN[3]{};
			const bool  hiClear = dl.nm_world_raycast(a.world, hiFrom, dir, dist + 0.65f, &hiDist, hiN) <= 0 || hiDist > dist + 0.35f;
			if (hiClear) {
				const float behind[3]{ hp[0] + dir[0] * 0.50f, hp[1] + dir[1] * 0.50f, pp[2] + 0.35f };
				float       bDist = 0.0f, bN[3]{};
				const bool  bHit = dl.nm_world_raycast(a.world, behind, down, 2.6f, &bDist, bN) > 0;
				const float behindZ = bHit ? (behind[2] - bDist) : (footZ - 3.0f);
				const bool  balconyDrop = !bHit || behindZ < footZ - 0.55f;
				const bool  lowBarrier = shinTrip || (hSpeed > 0.45f && dist < 0.95f && behindZ < pp[2] - 0.10f);
				if (balconyDrop || lowBarrier) {
					const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1]);
					const float edge[3]{ nl > 1e-4f ? -n[1] / nl : 0.0f, nl > 1e-4f ? n[0] / nl : 1.0f, 0.0f };
					dl.nm_msg_begin(a.agent, "fallOverWall");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_bool(a.agent, "useSpecifiedPoint", 1);
					dl.nm_msg_set_vec3(a.agent, "fallOverPoint", hp);
					dl.nm_msg_set_vec3(a.agent, "fallOverEdge", edge);
					dl.nm_msg_set_float(a.agent, "bodyTwist", balconyDrop ? 0.70f : 0.75f);
					dl.nm_msg_set_float(a.agent, "magOfForce", shinTrip ? 0.65f : (balconyDrop ? 0.45f : 0.55f));
					dl.nm_msg_set_float(a.agent, "bodyStiffness", 9.0f);
					dl.nm_msg_set_float(a.agent, "damping", 0.5f);
					if (dl.nm_msg_send(a.agent, a.world) < 0) {
						logger::error("  fallOverWall: {}", LastError());
					} else {
						if (shinTrip) {
							float ch[3]{}, chq[4]{};
							dl.nm_agent_get_part_transform(a.agent, kChest, ch, chq);
							const float imp[3]{ dir[0] * 16.0f, dir[1] * 16.0f, 0.0f };
							dl.nm_agent_apply_push(a.agent, ch, imp);
						}
						a.env.wall = true;
						logger::info("{:08X}: stumbling over {} ({:.2f} m ahead): fallOverWall", a_actor->GetFormID(),
							balconyDrop ? "a low railing" : shinTrip ? "a low log/curb" : "a fence/barrier", dist);
					}
					return;
				}
			}
			// Full wall / pillar / tall stall / furniture -> balancerCollisionsReaction (brace + slump/drape)
			dl.nm_msg_begin(a.agent, "balancerCollisionsReaction");
			dl.nm_msg_set_bool(a.agent, "start", 1);
			dl.nm_msg_set_vec3(a.agent, "objectBehindVictimPos", hp);
			dl.nm_msg_set_vec3(a.agent, "objectBehindVictimNormal", n);
			dl.nm_msg_set_int(a.agent, "numStepsTillSlump", 2);
			dl.nm_msg_set_float(a.agent, "stable2SlumpTime", 0.75f);
			if (dl.nm_msg_send(a.agent, a.world) < 0) {
				logger::error("  balancerCollisionsReaction: {}", LastError());
			} else {
				a.env.wall = true;
				logger::info("{:08X}: stumbling into a wall/prop ({:.2f} m ahead): balancerCollisionsReaction", a_actor->GetFormID(), dist);
			}
			return;
		}

		// 4b. Drop-off / cliff / bridge edge ahead (works whether stumbling forward or backward) -> teeter
		if (pp[2] - footZ < 1.35f) {
			bool  dropAhead = false;
			float edgeDist = 0.45f;
			for (const float probeD : { 0.55f, 0.85f }) {
				const float ahead[3]{ pp[0] + dir[0] * probeD, pp[1] + dir[1] * probeD, pp[2] + 0.15f };
				float       aDist = 0.0f, aN[3]{};
				const bool  aHit = dl.nm_world_raycast(a.world, ahead, down, 3.2f, &aDist, aN) > 0;
				if (!aHit || (ahead[2] - aDist) < footZ - 1.0f) {
					dropAhead = true;
					edgeDist = probeD * 0.65f;
					break;
				}
			}
			if (dropAhead) {
				const float sx = -dir[1] * 0.6f, sy = dir[0] * 0.6f;
				const float ex = pp[0] + dir[0] * edgeDist, ey = pp[1] + dir[1] * edgeDist;
				const float eL[3]{ ex + sx, ey + sy, footZ };
				const float eR[3]{ ex - sx, ey - sy, footZ };
				dl.nm_msg_begin(a.agent, "teeter");
				dl.nm_msg_set_bool(a.agent, "start", 1);
				dl.nm_msg_set_vec3(a.agent, "edgeLeft", eL);
				dl.nm_msg_set_vec3(a.agent, "edgeRight", eR);
				dl.nm_msg_set_float(a.agent, "reactDistance", 0.65f);
				dl.nm_msg_set_bool(a.agent, "useHeadLook", 1);
				dl.nm_msg_set_bool(a.agent, "callHighFall", 1);
				dl.nm_msg_set_bool(a.agent, "leanAway", 1);
				dl.nm_msg_set_float(a.agent, "teeterTime", 1.8f);
				if (dl.nm_msg_send(a.agent, a.world) < 0) {
					logger::error("  teeter: {}", LastError());
				} else {
					a.env.teeter = true;
					logger::info("{:08X}: stumbling near a drop-off: teeter", a_actor->GetFormID());
				}
			}
		}
	}
}
