// Every frame: after the animation (the physics steps), after the root move, after the pose.
#include "shared.h"

namespace delirium
{
	namespace
	{
		constexpr int   kMaxSteps = 4;

		constexpr float               kBlendOut = 0.4f;  // seconds from Delirium's pose back to the animation
		constexpr float               kCorpseHold = 30.0f;  // seconds a corpse is driven at most, still or not
		constexpr float               kRunawayKE = 50.0f;   // energy above which growth while down counts as running away
		constexpr int                 kRunawaySeconds = 5;  // seconds in a row of that before Skyrim's ragdoll takes over

		// Mu Joint Fix's height fix moves the body (its "MJF" nodes between COM and the pelvis) to keep standing feet out of
		// the ground, and turns itself off when it sees the pelvis touch it: on a falling body that throws the hips 20 cm
		// around and back. The ragdoll owns the hips while it falls, so the offset goes. True when one was there
		bool ClearJointFixOffset(RE::NiAVObject* a_pelvis, RE::NiAVObject* a_com)
		{
			bool had = false;
			for (RE::NiAVObject* n = a_pelvis ? a_pelvis->parent : nullptr; n && n != a_com; n = n->parent) {
				if (std::strncmp(n->name.c_str(), "MJF ", 4) == 0 && (n->local.translate.x != 0.0f || n->local.translate.y != 0.0f || n->local.translate.z != 0.0f)) {
					n->local.translate = {};
					had = true;
				}
			}
			return had;
		}

		// still the 3D she was taken on (Active::root): else every bone we hold is the old one's
		template <class A>
		bool Same3D(const A& a_active, RE::Actor* a_actor)
		{
			return a_actor->Get3D(false) == a_active.root.get();
		}
	}

	namespace
	{
		// Each node's previousWorld is what TAA, the upscaler and motion blur take as last frame. UpdateWorldData sets it to
		// the world it replaces, and in WriteBones that is Skyrim's fresh animated pose, never drawn: motion vectors would
		// point from a pose that was never on screen (in a stagger, far from ours).
		// Put back the world each node was drawn with last frame, then remember this frame's.
		void KeepPrevious(RE::NiAVObject* a_root, std::unordered_map<RE::NiAVObject*, RE::NiTransform>& a_drawn,
			std::unordered_map<RE::NiAVObject*, RE::NiTransform>& a_next, std::vector<RE::NiAVObject*>& a_stack)
		{
			a_next.clear();
			a_stack.clear();
			a_stack.push_back(a_root);
			while (!a_stack.empty()) {
				auto* n = a_stack.back();
				a_stack.pop_back();
				if (const auto it = a_drawn.find(n); it != a_drawn.end()) {
					n->previousWorld = it->second;
				}
				a_next.emplace(n, n->world);
				if (auto* node = n->AsNode()) {
					for (auto& c : node->GetChildren()) {
						if (c) {
							a_stack.push_back(c.get());
						}
					}
				}
			}
			a_drawn.swap(a_next);
		}
	}

	float Engine::GroundZ(const Active& a, const float* a_at) const
	{
		const float from[3]{ a_at[0], a_at[1], a_at[2] + 0.3f };
		const float down[3]{ 0.0f, 0.0f, -1.0f };
		float       dist = 0.0f, n[3]{};
		if (dl.nm_world_raycast(a.world, from, down, 4.0f, &dist, n) > 0) {
			return from[2] - dist;
		}
		float fl[3]{}, fr[3]{}, q[4]{};
		dl.nm_agent_get_part_transform(a.agent, 3, fl, q);
		dl.nm_agent_get_part_transform(a.agent, 6, fr, q);
		return std::min(fl[2], fr[2]) - 0.05f;
	}

	void Engine::AfterRootMove(RE::Actor* a_actor)
	{
		auto act = FindActive(a_actor);
		if (!act) {
			return;
		}
		if (vrmods::HiggsHolds(a_actor)) {
			return;
		}
		std::scoped_lock al(act->mtx);
		if (act->released) {
			return;
		}
		auto& a = *act;
		if (a.grasp.active) {
			return;
		}
		auto* top = a_actor->Get3D(false);
		if (!top || !Same3D(a, a_actor)) {
			return;  // a new 3D: our bones are the old one's (AfterAnimation lets her go)
		}
		if (!a.knockQueued || (a.vrPlanckDriven && !a.ragdolled && !a_actor->IsInRagdollState())) {
			// Upright (or 1-frame knockQueued gap before Skyrim enters ragdoll state): when PLANCK drives the active
			// ragdoll, ShownPose is off and Skyrim owns the root cleanly. Otherwise shift ShownPose rigidly with the root.
			if (!a.vrPlanckDriven && !a.vrExpectPlanck) {
				const RE::NiTransform newTop = top->parent ? (top->parent->world * top->local) : top->local;
				ShiftShown(a, newTop, false);
			}
			return;
		}
		struct TraceAfter
		{
			Engine* e;
			Active& a;
			RE::Actor* act;
			~TraceAfter() { e->Trace(a, act, "root move"); }
		} traceAfter{ this, a, a_actor };
		ClearJointFixOffset(a.ref[0], a.com);  // again: it can run between the pose copy and here
		std::array<RE::NiAVObject*, 16> chain{};
		std::size_t                     chainN = 0;
		for (auto* n = a.com->parent; n && n != top && chainN < chain.size(); n = n->parent) {
			chain[chainN++] = n;
		}
		if (!TorqueMode(a) && a.ragdolled && a.haveCom) {
			// lead-in: ours moved toward Skyrim's COM, straight from its body (bone = body * (mapR, mapT)^-1)
			for (const auto& b : a.sky.bodies) {
				if (b.node != a.com) {
					continue;
				}
				const auto& ms = b.body->motion.motionState;
				const auto* cl = reinterpret_cast<const float*>(&ms.sweptTransform.centerOfMassLocal);
				const auto* cw = reinterpret_cast<const float*>(&ms.sweptTransform.centerOfMass1);
				const auto* qc = reinterpret_cast<const float*>(&ms.sweptTransform.rotation1);
				const Q     qb{ qc[0], qc[1], qc[2], qc[3] };
				const V3    pb = Sub({ cw[0], cw[1], cw[2] }, Rot(qb, { cl[0], cl[1], cl[2] }));
				const Q     nr = Mul(qb, Conj(b.mapR));
				V3          np = Scl(Sub(pb, Rot(nr, Scl(b.mapT, a.scale))), 1.0f / kUnit);
				const float s = LeadShare(a);
				if (a.haveSkyCom) {
					// Skyrim's own pose copy draws COM a steady ~4 cm up from its body (seen in game, cause unknown), and
					// draws it so after the lead-in: the lead-in ends on its position, not the body's
					const RE::NiTransform skyTop = top->parent ? (top->parent->world * top->local) : top->local;
					RE::NiTransform       skyParent = skyTop;
					for (std::size_t k = chainN; k-- > 0;) {
						skyParent = skyParent * chain[k]->local;
					}
					const RE::NiTransform sky = skyParent * a.skyComLocal;
					if (trace_) {
						const RE::NiPoint3 d = (sky.translate - RE::NiPoint3(np.x, np.y, np.z)) * kUnit;
						const RE::NiPoint3 dl = skyTop.rotate.Transpose() * d;
						logger::info("    lag {:.3f} lead: Skyrim's COM vs body t1 {:.3f} m (top frame {:.3f} {:.3f} {:.3f}), top scale {:.3f}", a.age, d.Length(), dl.x, dl.y, dl.z,
							skyTop.scale);
						logger::info("    blend {:.3f} s {:.2f}: ours {:.1f} {:.1f} {:.1f} sky {:.1f} {:.1f} {:.1f} top {:.1f} {:.1f} {:.1f}", a.age, s, a.comWorld.translate.x,
							a.comWorld.translate.y, a.comWorld.translate.z, sky.translate.x, sky.translate.y, sky.translate.z, skyTop.translate.x, skyTop.translate.y,
							skyTop.translate.z);
					}
					np = { sky.translate.x, sky.translate.y, sky.translate.z };
				}
				if (std::isfinite(np.x + np.y + np.z + nr.w)) {
					a.comWorld.rotate = ToMat(Slerp(nr, FromMat(a.comWorld.rotate), s));
					a.comWorld.translate = RE::NiPoint3(np.x, np.y, np.z) + (a.comWorld.translate - RE::NiPoint3(np.x, np.y, np.z)) * s;
				}
			}
		}
		if (TorqueMode(a)) {
			// Skyrim's ragdoll poses the bones: compute COM's world read-only (never mutate live ->world in torque
			// mode while ShownPose is off and render threads read live bone worlds)
			const RE::NiTransform skyTop = top->parent ? (top->parent->world * top->local) : top->local;
			RE::NiTransform       skyParent = skyTop;
			for (std::size_t k = chainN; k-- > 0;) {
				skyParent = skyParent * chain[k]->local;
			}
			a.comWorld = skyParent * a.com->local;
		}
		// 1. the top node glides after Skyrim's instead of jumping (FSMP and SMP gear simulate relative to it)
		const bool      writeWorld = !TorqueMode(a);
		RE::NiTransform smoothTop = top->parent ? (top->parent->world * top->local) : top->local;
		SmoothRoot(a, a_actor, writeWorld, &smoothTop);
		if (!a.haveCom && !TorqueMode(a)) {
			return;
		}
		// 2. the nodes between it and COM, computed from smoothTop (in torque mode, locals only)
		RE::NiTransform pw = smoothTop;
		for (std::size_t k = chainN; k-- > 0;) {
			pw = pw * chain[k]->local;
			if (writeWorld) {
				chain[k]->world = pw;
			}
		}
		// 3. COM keeps the world transform the last pose copy gave it, and with it every bone below
		const auto  before = pw.rotate * (a.com->local.translate * pw.scale) + pw.translate;
		const float off = (before - a.comWorld.translate).Length();
		const auto  inv = pw.rotate.Transpose();
		a.com->local.rotate = inv * a.comWorld.rotate;
		a.com->local.translate = (inv * (a.comWorld.translate - pw.translate)) / pw.scale;
		a.com->local.scale = a.comWorld.scale / pw.scale;
		if (writeWorld) {
			a.com->world = a.comWorld;
			ShiftShown(a, smoothTop, true);
		}
		a.maxRootFix = std::max(a.maxRootFix, off);
		if (off > 1.0f && a.rootFixLog < 10) {
			++a.rootFixLog;
			logger::info("    root moved after the pose: COM would have moved {:.1f} units, held (age {:.3f}, top node lags {:.2f})", off, a.age,
				a.rootLag);
		}
	}

	void Engine::AfterAnimation(RE::Actor* a_actor, float a_delta)
	{
		if (!vrAfterAnimation_) {
			return;
		}
		ThrowStep(a_actor);
		if (vrMeet_) {
			Meet(a_actor);
		}
		if (vrTakeOver_ && takeOver_ && ready_ && !a_actor->IsPlayerRef()) {
			if (gripReactions_ && vrmods::Tracked(a_actor->GetFormID())) {
				TryGrip(a_actor);
			}
			if (a_actor->IsInRagdollState()) {
				TryTakeOver(a_actor, a_actor->IsDead());
			} else if (g_skip.load(std::memory_order_relaxed) != 0) {
				ForgetSkip(a_actor);
			}
		}
		if (g_held.load(std::memory_order_relaxed) != 0) {
			CheckHeld(a_actor);
		}
		if (vrFall_ && highFalls_ && ready_) {
			WatchFall(a_actor);  // returns at once unless she is in the air (it skips NPCs Delirium has)
		}
		auto act = FindActive(a_actor);
		if (!act) {
			return;
		}
		std::unique_lock al(act->mtx);
		if (act->released) {
			return;
		}
		{
			auto& a = *act;
			if (a.dfDismembered.load(std::memory_order_acquire)) {
				a.severed |= kHeadSeverMask;
				a.airDeath = false;
				ReleaseActive(a, "dismembered by DF (Blood Spray)");
				return;
			}
			if (!a_actor->Get3D(false) || a_actor->IsDisabled()) {
				ReleaseActive(a, "actor gone");
				return;
			}
			if (!Same3D(a, a_actor)) {
				ReleaseActive(a, "her 3D was replaced (a script: outfit, disable / enable, a scene)");
				return;
			}
			const bool holding = vrmods::HiggsHolds(a_actor);
			if (a.grasp.active) {
				if (!StepGrip(a, a_actor, a_delta, holding)) {
					ReleaseActive(a, "grip ended");
				}
				return;
			}
			if (holding) {
				// Retire the previous reaction. A fresh FOLLOW character can join the grip next frame.
				ReleaseActive(a, "grabbed by HIGGS");
				UnmarkSkipped(a.formId);
				return;
			}
			if (a.death && !a_actor->IsDead()) {
				ReleaseActive(a, "alive again");
				return;
			}
			if (a_actor->IsDead() && !a.death) {
				a.death = true;
				bool midAir = a.flying > 0;
				if (!midAir && !a.ragdolled && !a.pinned) {
					if (auto* cc = a_actor->GetCharController(); cc && cc->context.currentState == RE::hkpCharacterStateType::kInAir) {
						RE::NiPoint3 vel;
						a_actor->GetLinearVelocity(vel);
						if (vel.z * kUnit < -1.5f) {
							midAir = true;
							a.flying = 1;
							a.flyMode = 2;
							a.ledgeFall = true;
							a.flyAt = a.age;
						}
					}
				}
				// Skyrim's death ragdoll turns on immediately when an actor dies (even mid-air); TorqueMode takes over
				// cleanly after the 0.15 s velocity-transfer LeadIn so Havok carries the full airborne arc and weapons.
				a.knockQueued = true;
				a.vrExpectPlanck = false;
				a.vrPlanckDriven = false;
				a.writheAt = a.writheUntil = -1.0f;
				a.reelUntil = -1.0f;
				a.burnUntil = a.shockUntil = a.chillUntil = -1.0f;
				a.blend = 1.0f;
				a.blendingOut = false;
				a.settled = 0.0f;
				bool heldFromMap = false;
				{
					std::scoped_lock hl(heldDiedLock_);
					heldFromMap = heldDied_.erase(a_actor->GetFormID()) > 0;
				}
				const bool held = a.heldDeath || a.pinned || heldFromMap;
				if (midAir) {
					// SE v3.1 fix: died mid-air (blast, Fus Ro Dah, cliff drop): keep full airborne momentum with
					// smartFall instead of running a standing shot / deathPush mid-air; ground dying starts on impact.
					a.airDeath = true;
					a.relaxAt = a.age + 99.0f;
					StopEnv(a, true);
					dl.nm_msg_begin(a.agent, "stopAllBehaviours");
					dl.nm_msg_send(a.agent, a.world);
					const bool limpFall = Rand(0.0f, 1.0f) < 0.45f;
					dl.nm_msg_begin(a.agent, "smartFall");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_bool(a.agent, "alanRickman", limpFall);
					dl.nm_msg_set_bool(a.agent, "balance", 0);
					dl.nm_msg_set_bool(a.agent, "orientateBodyToFallDirection", 1);
					dl.nm_msg_set_float(a.agent, "bodyStiffness", limpFall ? 2.5f : 5.5f);
					dl.nm_msg_send(a.agent, a.world);
					if (a.lastElement == kShock) {
						StartShock(a);
					} else if (a.lastElement == kFire) {
						dl.nm_msg_begin(a.agent, "bodyWrithe");
						dl.nm_msg_set_bool(a.agent, "start", 1);
						dl.nm_msg_set_string(a.agent, "mask", "us");
						dl.nm_msg_set_float(a.agent, "backAmplitude", 1.8f);
						dl.nm_msg_set_float(a.agent, "backPeriod", 0.45f);
						dl.nm_msg_send(a.agent, a.world);
					}
					logger::info("{:08X}: died mid-air ({}): {} until landing", a_actor->GetFormID(),
						a.ragdolled ? "in Skyrim's ragdoll" : "airborne", limpFall ? "limp fall" : "dying fall");
				} else {
					if (!held) {
						dl.nm_msg_begin(a.agent, "stopAllBehaviours");
						dl.nm_msg_send(a.agent, a.world);
					}
					float cp[3]{}, cv[3]{};
					dl.nm_agent_get_com(a.agent, cp, cv);
					logger::info("{:08X}: died while Delirium has her ({}{}): dying in Delirium", a_actor->GetFormID(),
						a.ragdolled ? "in Skyrim's ragdoll" : "on her feet", a.pinned ? ", dead on her feet: pinned until she is down" : held ? ", after dying on her feet" : "");
					if (!a.pinned) {
						StartDying(a, { cv[0], cv[1], 0.0f }, held);  // pinned: once she is down (below)
					}
				}
			}
			HandleDismemberment(a, a_actor);
			if (a.severed != 0) {
				ReleaseActive(a, "dismembered (handed to Skyrim/DF)");
				return;
			}
			const float dt = std::clamp(a_delta, 0.0f, 0.1f);
			++a.calls;
			a.dtSum += a_delta;
			a.age += dt;
			// VR with PLANCK: upright living NPCs near the player must stay driven by PLANCK's active ragdoll
			// so visual mesh, rigid weapons/bows/quivers, hitboxes, and VR hands stay 100% locked together.
			// If PLANCK temporarily strips the ragdoll (e.g. Skyrim called Actor::SetPosition or PLANCK warped them)
			// or stops driving while upright, release cleanly instead of falling back to visual-only Show().
			if (a.vrExpectPlanck && !a.knockQueued && !a.ragdolled && !a.pinned && !a.death && a.flying == 0 && !a_actor->IsInRagdollState()) {
				if (a.vrPlanckLost) {
					ReleaseActive(a, "PLANCK active ragdoll left Havok world");
					return;
				}
				if (!a.vrPlanckDriven && a.age > 0.20f) {
					ReleaseActive(a, "PLANCK active ragdoll did not engage");
					return;
				}
				if (a.vrPlanckDriven && (a.age - a.vrPlanckAge) > 0.20f) {
					ReleaseActive(a, "PLANCK active ragdoll stopped driving");
					return;
				}
			}
			if (a.death) {
				a.deadFor += dt;
			}
			a.sincePush += dt;
			// the bones were already posed from the last step, inside the animation update (AfterPose)
			// every frame advances by exactly its own time, split into equal steps of at most kStep: a fixed step with
			// an accumulator runs 0 steps one frame and 2 the next, and that stutter shakes CBPC/SMP physics
			if (dt > 0.0f && TorqueMode(a)) {
				if (!a.following) {
					if (!a.takeover) {
						CaptureHandoffVelocities(a);
					}
					dl.nm_agent_set_mode(a.agent, NM_MODE_FOLLOW);
					a.following = true;
					MapParts(a);
				}
				SyncFromSkyrim(a);
				a.haveDrv = false;
				if (dl.nm_agent_step(a.agent, a.world, dt) < 0) {
					if (!a.logged) {
						logger::error("step (follow): {}", LastError());
						a.logged = true;
					}
				} else {
					a.haveDrv = dl.nm_agent_get_part_drives(a.agent, a.drv.data(), 21) == 21 &&
					            dl.nm_agent_get_joint_accels(a.agent, a.acc.data(), 21) == 21 &&
					            dl.nm_agent_get_part_ext_torques(a.agent, a.ext.data(), 21) == 21;
				}
			} else if (dt > 0.0f) {
				if (a.following) {
					dl.nm_agent_set_mode(a.agent, NM_MODE_LEAD);
					a.following = false;
				}
				const int   steps = std::clamp(int(std::ceil(dt / kStep - 0.05f)), 1, kMaxSteps);
				const float h = dt / float(steps);
				for (int n = 0; n < steps; ++n) {
					if (dl.nm_agent_step(a.agent, a.world, h) < 0 && !a.logged) {
						logger::error("step: {}", LastError());
						a.logged = true;
					}
				}
			}
			if (collision_) {
				// Skyrim's collision was gathered around one spot: thrown far (Fus Ro Dah) she would fly through walls
				// and out of the map past its edge. In TorqueMode (NM_MODE_FOLLOW), Skyrim's own Havok ragdoll already
				// handles 100% of static world collisions — Delirium's local patch is only used for env raycasts once
				// slow/settled, so skip expensive GatherStatic world-lock stalls while flung by Telekinesis or tumbling fast.
				float cp[3]{}, cv[3]{};
				dl.nm_agent_get_com(a.agent, cp, cv);
				const RE::NiPoint3 at = a.origin + RE::NiPoint3(cp[0], cp[1], cp[2]) / kUnit;
				const float        dx = at.x - a.colCenter.x, dy = at.y - a.colCenter.y;
				const bool         inTorque = TorqueMode(a);
				const float        speedSq = cv[0] * cv[0] + cv[1] * cv[1] + cv[2] * cv[2];
				const float        radFrac = inTorque ? 0.85f : 0.60f;
				const float        vertFrac = inTorque ? 0.75f : 0.50f;
				const bool         needRegather = (!inTorque || speedSq < 6.25f) &&
				                                  (dx * dx + dy * dy > radFrac * radFrac * colRadius_ * colRadius_ ||
				                                   std::abs(at.z - a.colCenter.z) > vertFrac * colHeight_);
				if (std::isfinite(at.x + at.y + at.z) && needRegather) {
					const RE::NiPoint3 fixedOrigin = a.origin;
					auto*              cell = a_actor->GetParentCell();
					al.unlock();
					auto patch = AcquireWorldPatch(cell, at, &fixedOrigin, true);
					al.lock();
					if (act->released) {
						return;
					}
					if (patch) {
						a.worldPatch = std::move(patch);
						a.world = a.worldPatch->world.get();
						a.colCenter = a.worldPatch->colCenter;
						a.flatFloor = !a.worldPatch->hasGround && a.worldPatch->tris == 0;
					}
				}
			}
			if (a.maxSpeed > 150.0f) {
				logger::warn("{:08X}: Delirium's body blew up (bodies steered at {:.0f} m/s): Skyrim's ragdoll takes over", a_actor->GetFormID(), a.maxSpeed);
				ReleaseActive(a, "physics blew up");
				return;
			}
			const bool  fallen = dl.nm_agent_has_fallen(a.agent) != 0;
			const bool  balancing = dl.nm_agent_is_balancing(a.agent) != 0;
			const float ke = dl.nm_agent_get_kinetic_energy(a.agent);
			if (static_cast<int>(a.age) != static_cast<int>(a.age - dt)) {
				float head[3]{}, q[4]{};
				dl.nm_agent_get_part_transform(a.agent, kHead, head, q);
				logger::info("  t {:.0} s: head {:.2} m, KE {:.1}, balancing {}, fallen {}; {} animation updates ({:.0} per s of their time), {} pose copies", a.age, head[2], ke,
					balancing, fallen, a.calls, a.dtSum > 0 ? a.calls / a.dtSum : 0.0f, a.poses);
				// down and gaining energy second after second: nothing pushes her, so the simulation is running away
				a.keRising = (a.knockQueued && ke > kRunawayKE && a.keLast >= 0.0f && ke > a.keLast * 1.1f) ? a.keRising + 1 : 0;
				a.keLast = ke;
				// a body the simulation has lost (seen after a HIGGS drop: head 40 m up, limbs at 500 m/s): let go at once
				// (allow genuine multi-story cliff/bridge drops down to -80 m without false blow-up aborts)
				if (head[2] > 15.0f || head[2] < -80.0f) {
					logger::warn("{:08X}: Delirium's body blew up (head {:.0f} m from her origin): Skyrim's ragdoll takes over", a_actor->GetFormID(), head[2]);
					ReleaseActive(a, "physics blew up");
					return;
				}
				if (a.filled) {
					logger::info("  {} frames without Skyrim's pose copy: ours put on after its update", a.filled);  // trace
				}
				a.filled = 0;
				a.calls = 0;
				a.poses = 0;
				a.dtSum = 0;
				if (a.haveShot) {
					float pp[3]{}, pq[4]{};
					dl.nm_agent_get_part_transform(a.agent, 0, pp, pq);
					const float mx = pp[0] - a.shotPelvis.x, my = pp[1] - a.shotPelvis.y;
					logger::info("  since the arrow: pelvis {:.2f} m along its flight, {:.2f} m across", mx * a.shotDir.x + my * a.shotDir.y,
						-mx * a.shotDir.y + my * a.shotDir.x);
				}
			}
			a.wasBalancing |= balancing;
			if (a.flying > 0) {
				float cp[3]{}, cv[3]{};
				dl.nm_agent_get_com(a.agent, cp, cv);
				// A wall can be followed by a separate floor impact. Retarget once for each.
				auto& fall = a.descent;
				if (!a.airDeath && !fall.bracedFloor && a.age >= a.braceCheckAt) {
					a.braceCheckAt = a.age + 0.06f;
					const auto hit = flight::Predict(cp, cv, [&](const float* from, const float* dir, float len, float* d, float* n) {
						return dl.nm_world_raycast(a.world, from, dir, len, d, n);
					});
					if (hit && (hit->floor || !fall.bracedWall)) {
						if (a.flyMode != 2 && !fall.bracedWall) {
							const char* pose = a.flyMode == 3 ? "bodyFoetal" : a.flyMode == 1 ? "bodyRollUp" : "armsWindmillAdaptive";
							dl.nm_msg_begin(a.agent, pose);
							dl.nm_msg_set_bool(a.agent, "start", 0);
							dl.nm_msg_send(a.agent, a.world);
						}
						dl.nm_msg_begin(a.agent, "braceForImpact");
						dl.nm_msg_set_bool(a.agent, "start", 1);
						dl.nm_msg_set_vec3(a.agent, "pos", hit->position);
						dl.nm_msg_set_vec3(a.agent, "look", hit->position);
						dl.nm_msg_set_float(a.agent, "bodyStiffness", std::clamp(7.0f + 0.5f * hit->approach, 8.0f, 12.0f));
						if (dl.nm_msg_send(a.agent, a.world) < 0) {
							logger::error("  brace: {}", LastError());
						} else {
							(hit->floor ? fall.bracedFloor : fall.bracedWall) = true;
							logger::info("{:08X}: bracing for {} in {:.2f} s, closing {:.1f} m/s", a_actor->GetFormID(),
								hit->floor ? "ground" : "wall", hit->time, hit->approach);
						}
					}
				}
				// coming down: reach to catch it (highFall and airDeath smartFall handle their own descent)
				if (a.flying == 1 && (cv[2] < -1.5f || (a.airDeath && a.age - a.flyAt > 2.5f)) && a.age - a.flyAt > (a.airDeath ? 0.25f : 0.06f)) {
					a.flying = 2;
					if (!a.airDeath && (a.flyMode < 2 || (a.flyMode == 3 && fall.bracedFloor))) {
						dl.nm_msg_begin(a.agent, "pedalLegs");
						dl.nm_msg_set_bool(a.agent, "start", 0);
						dl.nm_msg_send(a.agent, a.world);
						if (a.flyMode == 1) {
							dl.nm_msg_begin(a.agent, "bodyRollUp");
							dl.nm_msg_set_bool(a.agent, "start", 0);
							dl.nm_msg_send(a.agent, a.world);
						}
						dl.nm_msg_begin(a.agent, "catchFall");
						dl.nm_msg_set_bool(a.agent, "start", 1);
						dl.nm_msg_send(a.agent, a.world);
					}
					logger::info("{:08X}: coming down {:.1f} m/s after {:.2f} s in the air: catching the fall", a_actor->GetFormID(), -cv[2], a.age - a.flyAt);
				}
			}
			// down: by what took her down, then still, and Skyrim gets her up. Burning: rolling, thrashing at the flames;
			// shocked: convulsing, the current still in her; frozen: curled up, shivering; else writhing or curled up
			if (a.flying == 0 && a.writheAt >= 0.0f && a.age >= a.writheAt) {
				a.writheAt = -1.0f;
				const float o = a.writheOomph;
				const int   el = a.writheElement;
				if (el == kFire) {
					a.writheFor = std::max(a.writheFor, burnTime_ + 0.5f * o);
				}
				a.writheUntil = a.age + a.writheFor;
				// the reaction table: down.element, down (by default from [Down] fFoetalChance)
				std::string               key = "(fFoetalChance)";
				const std::optional<Rule> found = FindRuleCopy({ std::string("down.") + ElementName(el), "down" }, key);
				const Rule                rule = found ? *found :
				                                         ParseRule(fmt::format("foetal:{}, writhe:{}, roll:{}", foetalChance_, (1.0f - foetalChance_) * 0.6f,
				                                             (1.0f - foetalChance_) * 0.4f));
				const int   mode = Choose(rule, { "writhe", "roll", "foetal", "still" });  // -1: writhe
				const bool  foetal = mode == 2;
				dl.nm_msg_begin(a.agent, "stopAllBehaviours");
				dl.nm_msg_send(a.agent, a.world);
				if (a.chillUntil >= 0.0f) {
					dl.nm_msg_begin(a.agent, "configureBalanceReset");
					dl.nm_msg_send(a.agent, a.world);
				}
				a.burnUntil = a.shockUntil = a.chillUntil = -1.0f;
				if (mode == 3) {
					dl.nm_msg_begin(a.agent, "bodyRelax");
					dl.nm_msg_set_bool(a.agent, "start", 1);
				} else if (foetal) {
					dl.nm_msg_begin(a.agent, "bodyFoetal");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_float(a.agent, "asymmetry", Rand(0.0f, 0.6f));
					dl.nm_msg_set_float(a.agent, "backTwist", Rand(-0.5f, 0.5f));
					dl.nm_msg_set_int(a.agent, "randomSeed", static_cast<int>(Rand(1.0f, 999.0f)));
				} else {
					// amplitude, period: harder, bigger and faster (the row's amp / period fix them: fire 2.2 / 0.4, shock 1.3 / 0.3)
					const float k = rule.Value("amp", 0.8f + 0.6f * o), p = rule.Value("period", 1.1f - 0.4f * o);
					dl.nm_msg_begin(a.agent, "bodyWrithe");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_string(a.agent, "mask", "fb");
					dl.nm_msg_set_float(a.agent, "armAmplitude", k);
					dl.nm_msg_set_float(a.agent, "legAmplitude", k);
					dl.nm_msg_set_float(a.agent, "backAmplitude", k);
					dl.nm_msg_set_float(a.agent, "armPeriod", p * Rand(0.85f, 1.15f));
					dl.nm_msg_set_float(a.agent, "legPeriod", p * Rand(0.85f, 1.15f));
					dl.nm_msg_set_float(a.agent, "backPeriod", p * Rand(0.85f, 1.15f));
					dl.nm_msg_set_bool(a.agent, "rollOverFlag", mode == 1);
				}
				if (dl.nm_msg_send(a.agent, a.world) < 0) {
					logger::error("  down: {}", LastError());
				}
				// the current, or the cold's shiver, on top
				const bool jolt = rule.Has("shock");
				if (jolt || rule.Has("shiver")) {
					dl.nm_msg_begin(a.agent, "electrocute");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_float(a.agent, "stunMag", jolt ? Rand(0.4f, 0.55f) : 0.12f);
					dl.nm_msg_set_float(a.agent, "stunInterval", jolt ? 0.07f : 0.05f);
					dl.nm_msg_set_float(a.agent, "largeMult", jolt ? 3.0f : 1.5f);
					dl.nm_msg_set_float(a.agent, "directionRandomness", 0.5f);
					dl.nm_msg_send(a.agent, a.world);
				}
				static constexpr const char* kHow[]{ "writhing", "rolling", "curled up", "lying still" };
				logger::info("{:08X}: down: [{}: {}] {}{} for {:.1f} s", a_actor->GetFormID(), key, rule.text, kHow[mode < 0 ? 0 : mode],
					jolt ? ", convulsing" : rule.Has("shiver") ? ", shivering" : "", a.writheFor);
			}
			if (a.writheUntil >= 0.0f && a.age >= a.writheUntil) {
				a.writheUntil = -1.0f;
				dl.nm_msg_begin(a.agent, "stopAllBehaviours");
				dl.nm_msg_send(a.agent, a.world);
				dl.nm_msg_begin(a.agent, "bodyRelax");
				dl.nm_msg_set_bool(a.agent, "start", 1);
				dl.nm_msg_send(a.agent, a.world);
				logger::info("{:08X}: down: still now", a_actor->GetFormID());
			}
			if (a.reelUntil >= 0.0f && a.age >= a.reelUntil) {
				// the reel is over: she catches herself (the balance task), the element still running goes on over it
				a.reelUntil = -1.0f;
				dl.nm_msg_begin(a.agent, "staggerFall");
				dl.nm_msg_set_bool(a.agent, "start", 0);
				dl.nm_msg_send(a.agent, a.world);
				if (!a.knockQueued && !fallen) {
					if (dl.nm_agent_task_balance(a.agent, a.world, nullptr, nullptr) < 0) {
						logger::error("  balance task: {}", LastError());
					}
					Overlays(a, a.shotDir);
				}
				logger::info("{:08X}: the reel is over{}", a_actor->GetFormID(), a.knockQueued || fallen ? " (she is down)" : ", catching herself");
			}
			if (a.burnUntil >= 0.0f && a.age >= a.burnUntil) {
				StopBurn(a);
				logger::info("{:08X}: the fire is out", a_actor->GetFormID());
			}
			if (a.shockUntil >= 0.0f && a.age >= a.shockUntil) {
				StopShock(a);
				logger::info("{:08X}: the shock is over", a_actor->GetFormID());
			}
			if (a.chillUntil >= 0.0f && a.age >= a.chillUntil) {
				StopChill(a);
				logger::info("{:08X}: warm again", a_actor->GetFormID());
			}
			if (a.heldDeath && (!a.death || a.pinned) && a.collapseAt >= 0.0f && a.age >= a.collapseAt) {
				a.collapseAt = -1.0f;
				if ((a.pinned || !a.knockQueued) && a.flying == 0) {
					// she stops fighting it: the strength leaves her over a second or two, she goes down (and dies there)
					dl.nm_msg_begin(a.agent, "stayUpright");
					dl.nm_msg_set_bool(a.agent, "start", 0);
					dl.nm_msg_send(a.agent, a.world);
					const float period = a.deathStyle == 3 ? Rand(0.45f, 0.75f) : Rand(1.0f, 2.0f);
					dl.nm_msg_begin(a.agent, "shotRelax");
					dl.nm_msg_set_float(a.agent, "relaxPeriod", period);
					dl.nm_msg_send(a.agent, a.world);
					logger::info("{:08X}: dying on her feet: collapsing over {:.1f} s", a_actor->GetFormID(), period);
				}
			}
			if (a.heldDeath && (!a.death || a.pinned) && a.deathStyle == 2 && a.kneelAt >= 0.0f && a.age >= a.kneelAt) {
				a.kneelAt = -1.0f;
				if ((a.pinned || !a.knockQueued) && a.flying == 0) {
					const float hold = Rand(1.2f, 2.1f);
					const float sit = Rand(0.20f, 0.55f);
					const float slump = Rand(0.45f, 0.75f);
					const float side = Rand(0.0f, 1.0f);
					float       pp[3]{}, pq[4]{};
					dl.nm_agent_get_part_transform(a.agent, 0, pp, pq);
					const Q     pelvisQ{ pq[0], pq[1], pq[2], pq[3] };
					const V3    left = Rot(pelvisQ, { -1.0f, 0.0f, 0.0f });
					const float fd[3]{ side < 0.5f ? 0.0f : (side < 0.75f ? left.x : -left.x),
						               side < 0.5f ? 0.0f : (side < 0.75f ? left.y : -left.y), 0.0f };
					dl.nm_msg_begin(a.agent, "stopAllBehaviours");
					dl.nm_msg_send(a.agent, a.world);
					dl.nm_msg_begin(a.agent, "kneel");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_float(a.agent, "holdTime", hold);
					dl.nm_msg_set_float(a.agent, "sit", sit);
					dl.nm_msg_set_float(a.agent, "slump", slump);
					dl.nm_msg_set_vec3(a.agent, "fallDirection", fd);
					if (dl.nm_msg_send(a.agent, a.world) < 0) {
						logger::error("  kneel: {}", LastError());
					}
					if (auto by = a.killer.get(); by && by.get() != a_actor) {
						float look[3]{};
						LookAt(a, by.get(), look);
						dl.nm_msg_begin(a.agent, "headLook");
						dl.nm_msg_set_bool(a.agent, "start", 1);
						dl.nm_msg_set_vec3(a.agent, "pos", look);
						dl.nm_msg_set_float(a.agent, "stiffness", 6.0f);
						dl.nm_msg_set_float(a.agent, "damping", 1.0f);
						dl.nm_msg_set_bool(a.agent, "alwaysLook", 1);
						dl.nm_msg_send(a.agent, a.world);
					}
					if (a.pinned) {
						a.pinUntil = std::max(a.pinUntil, a.age + hold + 1.6f);
					}
					logger::info("{:08X}: dying on her feet: dropping to knees for {:.1f} s (sit {:.2f}, slump {:.2f})", a_actor->GetFormID(), hold, sit, slump);
				}
			}
			if (a.death && a.ragdolled && !a.relaxed && !a.pinned && !a.airDeath) {
				if (a.writhe && !a.writhing && ((fallen && a.age - a.dyingAt >= dyingReact_) || a.age >= a.relaxAt)) {
					a.writhing = true;
					dl.nm_msg_begin(a.agent, "stopAllBehaviours");
					dl.nm_msg_send(a.agent, a.world);
					const float stiff = Rand(9.0f, 12.0f), period = a.diePeriod > 0.0f ? a.diePeriod : Rand(2.0f, 4.0f),
								amp = a.dieAmp >= 0.0f ? a.dieAmp : Rand(0.7f, 1.3f);
					dl.nm_msg_begin(a.agent, "bodyWrithe");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					for (const char* n : { "armStiffness", "legStiffness", "backStiffness" }) {
						dl.nm_msg_set_float(a.agent, n, stiff);
					}
					for (const char* n : { "armPeriod", "legPeriod", "backPeriod" }) {
						dl.nm_msg_set_float(a.agent, n, period * Rand(0.8f, 1.2f));
					}
					for (const char* n : { "armAmplitude", "legAmplitude", "backAmplitude", "kneeAmplitude", "elbowAmplitude" }) {
						dl.nm_msg_set_float(a.agent, n, amp * Rand(0.8f, 1.2f));
					}
					for (const char* n : { "armDamping", "legDamping", "backDamping" }) {
						dl.nm_msg_set_float(a.agent, n, 1.0f);
					}
					dl.nm_msg_send(a.agent, a.world);
					a.relaxAt = a.age + Rand(1.0f, 2.0f);
					logger::info("{:08X}: dying: writhe (stiffness {:.1f}, period {:.1f} s) for {:.1f} s", a_actor->GetFormID(), stiff, period, a.relaxAt - a.age);
				} else if ((!a.writhe || a.writhing) && a.slumpStage == 0 && a.age >= a.relaxAt) {
					// RDR2 progressive 3-stage slump: legs go limp first -> upper body/arms -> full body
					a.slumpStage = 1;
					a.slumpNextAt = a.age + 0.35f;
					dl.nm_msg_begin(a.agent, "stopAllBehaviours");
					dl.nm_msg_send(a.agent, a.world);
					const float relax = Rand(75.0f, 95.0f);
					dl.nm_msg_begin(a.agent, "bodyRelax");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_string(a.agent, "mask", "lb");
					dl.nm_msg_set_float(a.agent, "relaxation", relax);
					dl.nm_msg_set_float(a.agent, "damping", 1.0f);
					dl.nm_msg_send(a.agent, a.world);
					logger::info("{:08X}: dying: progressive slump stage 1/3 (legs, relaxation {:.0f})", a_actor->GetFormID(), relax);
				} else if (a.slumpStage == 1 && a.age >= a.slumpNextAt) {
					a.slumpStage = 2;
					a.slumpNextAt = a.age + 0.35f;
					const float relax = Rand(75.0f, 95.0f);
					dl.nm_msg_begin(a.agent, "bodyRelax");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_string(a.agent, "mask", "ub");
					dl.nm_msg_set_float(a.agent, "relaxation", relax);
					dl.nm_msg_set_float(a.agent, "damping", 1.0f);
					dl.nm_msg_send(a.agent, a.world);
				} else if (a.slumpStage == 2 && a.age >= a.slumpNextAt) {
					a.slumpStage = 3;
					a.relaxed = true;
					a.relaxedAt = a.age;
					const float relax = Rand(80.0f, 100.0f);
					dl.nm_msg_begin(a.agent, "bodyRelax");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_string(a.agent, "mask", "fb");
					dl.nm_msg_set_float(a.agent, "relaxation", relax);
					dl.nm_msg_set_float(a.agent, "damping", 1.0f);
					dl.nm_msg_send(a.agent, a.world);
					logger::info("{:08X}: dying: progressive slump complete (full limp, relaxation {:.0f})", a_actor->GetFormID(), relax);
				}
			}
			// thrown: no balancer runs in the air, so Delirium never calls it a fall; down is her head near real ground
			bool landed = false;
			if (a.flying > 0) {
				float hp[3]{}, hq[4]{};
				dl.nm_agent_get_part_transform(a.agent, kHead, hp, hq);
				float floorZ = 0.0f;
				bool  hitGround = false;
				{
					const float from[3]{ hp[0], hp[1], hp[2] + 0.1f }, down[3]{ 0.0f, 0.0f, -1.0f };
					float       dist = 0.0f, n[3]{};
					if (dl.nm_world_raycast(a.world, from, down, 1.0f, &dist, n) > 0) {
						floorZ = from[2] - dist;
						hitGround = true;
					}
				}
				if (a.airDeath) {
					landed = a.ledgeFall ? LedgeLanded(a) :
						(a.flying == 2 && a.age - a.flyAt > 0.5f && hitGround && hp[2] - floorZ < 0.6f) || a.age - a.flyAt > 8.0f;
				} else {
					float centre[3]{}, velocity[3]{};
					dl.nm_agent_get_com(a.agent, centre, velocity);
					const float down[]{ 0.0f, 0.0f, -1.0f };
					float distance{}, normal[3]{};
					const bool low = (hitGround && hp[2] - floorZ < 0.6f) ||
						(dl.nm_world_raycast(a.world, centre, down, 0.65f, &distance, normal) > 0 && normal[2] > 0.4f);
					landed = a.descent.Landed(a.age - a.flyAt, dt, velocity[2], low);
					if (landed && a.writheFor > 0.0f) {
						a.writheOomph = std::max(a.writheOomph, a.descent.Severity());
						a.writheFor = std::max(a.writheFor, writheTime_ + writheAdd_ * a.writheOomph);
					}
				}
				if (landed) {
					logger::info("{:08X}: landed after {:.2f} s (head {:.2f} m above ground)", a_actor->GetFormID(), a.age - a.flyAt,
						hitGround ? hp[2] - floorZ : hp[2]);
					if (a.airDeath) {
						a.airDeath = false;
						a.flying = 0;
						a.vrExpectPlanck = false;
						a.vrPlanckDriven = false;
						a.knockQueued = true;
						FreeCombat(a);
						StopEnv(a, true);
						float cp2[3]{}, cv2[3]{};
						dl.nm_agent_get_com(a.agent, cp2, cv2);
						StartDying(a, { cv2[0], cv2[1], 0.0f }, true);
					} else if (a.knockQueued) {
						// Skyrim's own throw (or VR Blast ragdoll): already in Skyrim's ragdoll, only ground reaction left
						a.flying = 0;
						if (a.writheFor > 0.0f && !a.death) {
							a.writheAt = a.age + 0.3f;
						}
					}
				}
			}
			// thrown: only the landing counts (her balance stopped in the air on purpose)
			a.offBalance = a.wasBalancing && !balancing ? a.offBalance + dt : 0.0f;
			// on her feet still (the flag can come on the moment a hard hit lands): only once her head is going down
			// relative to local ground (GroundZ), so NPCs pushed uphill/up stairs still fall cleanly into ragdoll.
			// Also detect stepping/collapsing past a cliff or ledge edge into Delirium LEAD highFall (not mid-air KnockExplosion).
			float hd[3]{}, hdq[4]{}, pp[3]{}, fl[3]{}, fr[3]{}, cp[3]{}, cv[3]{};
			dl.nm_agent_get_part_transform(a.agent, kHead, hd, hdq);
			dl.nm_agent_get_part_transform(a.agent, 0, pp, hdq);
			dl.nm_agent_get_part_transform(a.agent, 3, fl, hdq);
			dl.nm_agent_get_part_transform(a.agent, 6, fr, hdq);
			dl.nm_agent_get_com(a.agent, cp, cv);
			const float headAbove = hd[2] - GroundZ(a, hd);
			const bool  headLow = (headAbove < 1.0f) || (fallen && a.offBalance > 1.0f);
			bool        overLedge = false;
			if ((!a.knockQueued || a.pinned) && a.flying == 0 && collision_) {
				const auto* cc = a_actor->GetCharController();
				const bool  skyInAir = cc && cc->context.currentState == RE::hkpCharacterStateType::kInAir;
				const bool  movedOffSpawn = (pp[0] * pp[0] + pp[1] * pp[1]) >= 0.0625f;  // >= 0.25 m lateral travel from origin
				if (skyInAir || movedOffSpawn) {
					const float down[3]{ 0.0f, 0.0f, -1.0f };
					const float footZ = std::min(fl[2], fr[2]);
					const float fProbe[3]{ pp[0], pp[1], footZ + 0.20f };
					float       fd = 0.0f, fn[3]{};
					const bool  hasFloorUnder = dl.nm_world_raycast(a.world, fProbe, down, 1.6f, &fd, fn) > 0;
					const float dropUnder = hasFloorUnder ? (fd - 0.20f) : 2.5f;
					// Truly past a cliff/ledge edge (giving teeter room to catch on the lip, and never firing on 0.3 m stairs)
					overLedge = (dropUnder > 0.85f) && (cv[2] < -0.9f || (fallen && dropUnder > 1.0f));
				}
			}
			if (a.pinned) {
				// dead on her feet: fell off a ledge -> mid-air dying fall; else down or time up -> ground dying
				const bool kneeling = a.deathStyle == 2 && a.kneelAt < 0.0f;
				const bool down = kneeling ? (headAbove < 0.45f) : ((fallen || a.offBalance > 0.25f) && headLow);
				if (overLedge) {
					Unpin(a, "fell off a ledge");
					a.airDeath = true;
					a.relaxAt = a.age + 99.0f;
					a.flying = 1;
					a.flyMode = 2;
					a.ledgeFall = true;
					a.flyAt = a.age;
					StopEnv(a, true);
					dl.nm_msg_begin(a.agent, "stopAllBehaviours");
					dl.nm_msg_send(a.agent, a.world);
					const bool limpFall = Rand(0.0f, 1.0f) < 0.45f;
					dl.nm_msg_begin(a.agent, "smartFall");
					dl.nm_msg_set_bool(a.agent, "start", 1);
					dl.nm_msg_set_bool(a.agent, "alanRickman", limpFall);
					dl.nm_msg_set_bool(a.agent, "balance", 0);
					dl.nm_msg_set_bool(a.agent, "orientateBodyToFallDirection", 1);
					dl.nm_msg_set_float(a.agent, "bodyStiffness", limpFall ? 2.5f : 5.5f);
					dl.nm_msg_send(a.agent, a.world);
				} else if (down || a.age >= a.pinUntil) {
					Unpin(a, down ? "she is down" : "her time is up");
					if (a.death) {
						StartDying(a, { cv[0], cv[1], 0.0f }, true);
					}
				}
			}
			if (!a.knockQueued && !a.death && a.flying == 0 && overLedge) {
				// Stepped/stumbled past a cliff or ledge edge: transition into Delirium LEAD highFall
				// (keeping a.knockQueued = false until LedgeLanded at the bottom, matching original VR & SE v3.1).
				logger::info("{:08X}: stumbled past a ledge after {:.2f} s (vz {:.1f} m/s): entering highFall", a_actor->GetFormID(), a.age, cv[2]);
				a.vrExpectPlanck = false;
				a.vrPlanckDriven = false;
				a.vrPlanckLost = false;
				StopEnv(a, true);
				dl.nm_msg_begin(a.agent, "stopAllBehaviours");
				dl.nm_msg_send(a.agent, a.world);
				dl.nm_msg_begin(a.agent, "highFall");
				dl.nm_msg_set_bool(a.agent, "start", 1);
				dl.nm_msg_send(a.agent, a.world);
				a.flying = 1;
				a.flyMode = 2;
				a.ledgeFall = true;
				a.flyAt = a.age;
				a.descent = {};
				a.braceCheckAt = a.age;
				a.writheFor = std::max(a.writheFor, writheTime_ + 0.5f * writheAdd_);
				Reacting(a);
			}
			if (!a.knockQueued && !a.airDeath && (a.flying > 0 ? landed : ((fallen || a.offBalance > 0.25f) && headLow))) {
				const bool wasFlying = a.flying > 0;
				logger::info("{:08X}: down after {:.2f} s: {}", a_actor->GetFormID(), a.age,
					wasFlying ? "landed" : fallen ? "Delirium says she fell" : "balance lost for 0.25 s");
				// balance lost (or landed from a fall): hand the actor to Skyrim's own ragdoll state now, while our pose is
				// still close to the animation Skyrim builds its ragdoll from (no push of its own); DriveRagdoll keeps
				// feeding PLANCK until IsInRagdollState() turns on, then DriveToTargets + handoff carry into TorqueMode.
				a.knockQueued = true;
				a.flying = 0;
				a.vrExpectPlanck = false;
				if (wasFlying || a.ragdolled || a_actor->IsInRagdollState()) {
					a.vrPlanckDriven = false;
				}
				FreeCombat(a);  // her flag off before Skyrim's knock reads it
				StopEnv(a, true);
				if (a.writheFor > 0.0f && !a.death) {
					a.writheAt = a.age + (wasFlying ? 0.3f : 0.7f);
				}
				// the way she is falling (Delirium's head over its pelvis, flat): the knock's source goes behind her
				const RE::NiPoint3 lean(hd[0] - pp[0], hd[1] - pp[1], 0.0f);
				g_tasks->AddTask([h = a.actor, lean]() {
					// this runs a frame later: her 3D can be unloaded by then (Skyrim's knock reads it without a check),
					// and we may have let her go already
					if (auto act = h.get(); act && act->Get3D(false) && !act->IsDisabled() && Engine::Get().KeepsDown(act.get())) {
						if (auto* proc = act->GetActorRuntimeData().currentProcess) {
							// skeletons' race says "no knockdowns": Skyrim staggers them instead, never ragdolls them, and
							// there is no get-up to hand back to (she snapped up). Off for our knock only, back at once.
							auto*      race = act->GetRace();
							const bool lift = race && race->data.flags.any(RE::RACE_DATA::Flag::kNoKnockdowns) && Engine::Get().Creature(act.get());
							if (lift) {
								race->data.flags.reset(RE::RACE_DATA::Flag::kNoKnockdowns);
							}
							proc->KnockExplosion(act.get(), KnockSource(act.get(), lean), 0.0f);
							if (lift) {
								race->data.flags.set(RE::RACE_DATA::Flag::kNoKnockdowns);
							}
							logger::info("{:08X}: into Skyrim's ragdoll state{}", act->GetFormID(), lift ? " (her race's no-knockdowns lifted for it)" : "");
						}
					}
				});
			} else if (!a.knockQueued) {
				FollowActor(a, a_actor);
				if (a.hybridHoldCombat || !balancing || fallen) {
					HoldCombat(a, a_actor, dt);
				}
			}
			if (a.knockQueued && static_cast<int>(a.age) != static_cast<int>(a.age - dt)) {
				logger::info("  ragdoll: knock state {}, in state {}, {} bodies, {} drives, fastest steer {:.1f} m/s, top node lag up to {:.2f} rad",
					static_cast<int>(a_actor->AsActorState()->GetKnockState()), a_actor->IsInRagdollState(), a.sky.bodies.size(), a.drives, a.maxSpeed,
					a.maxRootLag);
				if (a.following) {
					logger::info("  muscles: joints asked for up to {:.2f} rad/s per step ({} at age {:.2f}; {} capped), bodies turned up to {:.2f} rad/s per step, {} spins capped (gain {:.2f}); limbs moving {:.0f} deg/s, behaviours' torques turned up to {:.2f} rad/s per step",
						a.maxWant, rig_[static_cast<std::size_t>(a.wantPart)].name, a.wantAge, a.clamped, a.maxDw, a.spinCapped, gain_,
						a.actN ? a.actSum / a.actN : 0.0f, a.extMax);
					{
						float sw = 0.0f, top = 0.0f;
						for (float s : a.actSwing) {
							sw += s;
							top = std::max(top, s);
						}
						logger::info("  limbs swung on average {:.0f} deg this second (most {:.0f}); Havok counted a body still up to {} frames",
							a.actSwing.empty() ? 0.0f : sw / a.actSwing.size(), top, a.sleepMax);
						a.sleepMax = 0;
						a.actRef.clear();
						a.actSwing.clear();
					}
					a.actSum = 0;
					a.actN = 0;
					a.extMax = 0;
					a.maxWant = 0;
					a.clamped = 0;
					a.spinCapped = 0;
					a.maxDw = 0;
				}
				a.drives = 0;
				a.maxSpeed = 0;
				a.maxRootLag = 0;
			}
			// Environment-aware reactions (walls, low railings/stalls/boxes, ledges, stairs, water, perched clutter)
			StepEnv(a, a_actor, dt);
			// Reuse the two feet and centre of mass already sampled for the fall checks.
			if (balancing && !fallen && !a.knockQueued && !a.death && a.flying == 0) {
				const auto target = stance::Estimate(fl, fr, cp, cv, a.scale);
				a.support.risk = stance::Approach(a.support.risk, target.risk, dt, 0.065f);
				a.support.right = stance::Approach(a.support.right, target.right, dt, 0.09f);
			} else {
				a.support = {};
			}
			// Damage- and stamina-scaled per-limb fatigue + gradual pre-fall balance yielding + clutter softening
			UpdateFatigue(a, a_actor, balancing, fallen, ke, dt);
			// Animation-driven hybrid blending (per-joint activePose weights on bumps/light-medium hits + physical pre-recovery)
			UpdateHybridBlend(a, a_actor, balancing, fallen, ke, dt);
			// back to Skyrim's animation once it has caught itself and stood still (fallback when pre-recovery is off or arm severed)
			a.calm = (balancing && !fallen && ke < 2.0f && a.sincePush > 1.0f && !a.knockQueued && a.burnUntil < 0.0f && a.shockUntil < 0.0f && a.chillUntil < 0.0f && a.reelUntil < 0.0f) ? a.calm + dt : 0.0f;
			// lying still in Skyrim's ragdoll: let go, Skyrim gets up from this pose on its own.
			// Hold living falls for at least minGroundHold_ (and while draped on steep/elevated clutter) so
			// Delirium doesn't drop them 0.5 s after falling onto a box before they slide off and settle naturally.
			const bool minHeld = a.death || (a.age - a.ragdollAge >= minGroundHold_);
			const bool settleReady = a.ragdolled && minHeld && a.flying == 0 && !a.env.perched && !a.env.dangling && !a.env.stairs &&
			                         ke < (a.death ? 0.35f : 0.85f) && (!a.death || a.relaxed) &&
			                         a.writheAt < 0.0f && a.writheUntil < 0.0f;
			a.settled = settleReady ? a.settled + dt : 0.0f;
			// not while Skyrim's own stagger still runs underneath (the flag itself is ours while held, body/hold.cpp): its clip would show in the fade (Delirium plays the stagger,
			// Skyrim keeps only its gameplay: the interrupted attack and the staggered state)
			if (autoRelease_ && a.calm > 1.5f && !a.preRecovering && !a.blendingOut && !a.skyStagger) {
				a.blendingOut = true;  // fade back into Skyrim's animation over kBlendOut, physics still running
			}
			if (a.blendingOut) {
				a.blend -= dt / kBlendOut;
				if (a.blend <= 0.0f) {
					ReleaseActive(a, "recovered");
					return;
				}
			}
			// one body, Skyrim's ragdoll: once it lies still Skyrim takes over (corpse, or its own get-up)
			const bool corpseDone = a.death && a.ragdolled && a.relaxed && a.flying == 0 && a.relaxedAt >= 0.0f && (a.age - a.relaxedAt) >= 2.5f && ke < 1.5f;
			if (autoRelease_ && (a.settled > (a.death ? 0.85f : 0.20f) || corpseDone)) {
				ReleaseActive(a, a.death ? "settled: the corpse is Skyrim's ragdoll already" : "settled: Skyrim's ragdoll gets up by itself");
				return;
			}
			// a corpse that never lies still (wedged, or under the ground) would be driven for good: Skyrim's ragdoll
			// is already running underneath, so hand it over as it is
			if (autoRelease_ && a.death && a.deadFor > kCorpseHold) {
				ReleaseActive(a, "corpse held for 30 s: Skyrim's ragdoll takes it");
				return;
			}
			if (autoRelease_ && a.keRising >= kRunawaySeconds) {
				ReleaseActive(a, "energy kept growing while down: Skyrim's ragdoll takes over");
				return;
			}
			// the frame Skyrim switches to its ragdoll has no pose copy at all (and we only learn that a frame later):
			// while knocked, put our pose on the bones here too, so a frame without a copy still draws ours. Held still
			// too: with only Skyrim's one copy a frame, its own pose (0.1-0.2 m off ours) showed through as a twitch
			if (a.knockQueued && !TorqueMode(a) && !(a.vrPlanckDriven && !a.ragdolled && !a_actor->IsInRagdollState()) && !vrmods::HiggsHolds(a_actor)) {
				if (a.copies == 0) {
					logger::info("  age {:.3f}: the last frame had no pose copy", a.age);
				}
				AfterPose(a_actor, false);
			} else if (!a.knockQueued && !a.vrPlanckDriven && !a.vrExpectPlanck && !vrmods::HiggsHolds(a_actor) && a.copies == 0) {
				// upright, Skyrim skipped its pose copy this frame (its animation update ran without one): the bones
				// would hold last frame's pose and the body stutters, so ours go on here
				++a.filled;
				a.filling = true;
				AfterPose(a_actor, false);
				a.filling = false;
			}
			a.copies = 0;
			// knocked down in Delirium but Skyrim's ragdoll never came, or is over (a save loaded, a get-up we missed): let go
			a.noRagdoll = a.knockQueued && !a_actor->IsInRagdollState() ? a.noRagdoll + dt : 0.0f;
			if (a.noRagdoll > 3.0f) {
				ReleaseActive(a, "not in Skyrim's ragdoll state for 3 s");
				return;
			}
			if (a.ragdolled && a.age >= a.reknockGrace) {
				const auto ks = a_actor->AsActorState()->GetKnockState();
				if (ks == RE::KNOCK_STATE_ENUM::kQueued || ks == RE::KNOCK_STATE_ENUM::kGetUp) {
					ReleaseActive(a, "Skyrim started its get-up");
				}
			}
			return;
		}
	}

	void Engine::AfterPose(RE::Actor* a_actor, bool a_postPhysics)
	{
		auto act = FindActive(a_actor);
		if (!act) {
			return;
		}
		std::scoped_lock al(act->mtx);
		if (act->released) {
			return;
		}
		auto& a = *act;
		++a.copies;
		AfterPoseImpl(a, a_actor, a_postPhysics);
		// the skeleton's top node as it gets drawn: SmoothRoot turns it from here on the next pose copy
		if (auto* top = a_actor->Get3D(false); top && Same3D(a, a_actor)) {
			if (!a.haveDrawnRoot || (!a.knockQueued && !a.ragdolled)) {
				// upright the top node is Skyrim's; ragdolled SmoothRoot keeps this up to date
				a.drawnRootQ = FromMat(top->world.rotate);
				a.drawnRootT = top->world.translate;
				a.drawnAge = a.age;
				a.haveDrawnRoot = true;
			}
			// COM as this pose copy left it (ours or Skyrim's ragdoll pose): AfterRootMove holds it there
			a.comWorld = a.com->world;
			a.haveCom = (a.knockQueued || a.ragdolled) && !TorqueMode(a);
			if (trace_ && a.haveCom && a.ragdolled && a.traceN < 100) {
				logger::info("    copy {:.3f} {}: COM {:.1f} {:.1f} {:.1f}, top {:.1f} {:.1f} {:.1f}", a.age, a_postPhysics ? "post" : "pre ", a.comWorld.translate.x,
					a.comWorld.translate.y, a.comWorld.translate.z, top->world.translate.x, top->world.translate.y, top->world.translate.z);
			}
		}
	}

	// Skyrim's fresh bone locals into world transforms, for the bones Delirium reads only (and the chains above them, from
	// NPC COM's parent down). Walking the whole skeleton also rewrote the attached models (sword, shield, hair) outside
	// Skyrim's update, and their textures flickered.
	void Engine::RefreshBones(Active& a)
	{
		auto* top = a.com->parent;
		auto& order = a.nodeStack;
		order.clear();
		auto add = [&](RE::NiAVObject* n) {
			std::array<RE::NiAVObject*, 24> chain{};
			std::size_t                     cn = 0;
			for (; n && n != top && cn < chain.size(); n = n->parent) {
				chain[cn++] = n;
			}
			if (n != top) {
				return;  // not below NPC COM's parent
			}
			for (std::size_t k = cn; k-- > 0;) {
				if (std::find(order.begin(), order.end(), chain[k]) == order.end()) {
					order.push_back(chain[k]);  // parents always come before their children
				}
			}
		};
		add(a.com);
		for (std::size_t i = 0; i < a.ref.size(); ++i) {
			add(a.ref[i]);
			add(a.ja[i]);
			add(a.jb[i]);
		}
		for (const auto& b : a.sky.bodies) {
			add(b.node);
		}
		if (top->parent) {
			top->world = top->parent->world * top->local;
		}
		for (auto* n : order) {
			n->world = n->parent->world * n->local;
		}
	}

	void Engine::AfterPoseImpl(Active& a, RE::Actor* a_actor, bool a_postPhysics)
	{
		if (!a_actor->Get3D(false) || !Same3D(a, a_actor)) {
			return;
		}
		const bool higgsHeld = vrmods::HiggsHolds(a_actor);
		{
			++a.poses;
			if (higgsHeld || a.grasp.active) {
				Unshow(a);
				return;
			}
			// Never run WriteBones or ShownPose on a Dismembering Framework severed skeleton.
			// Use the latched bitmask / atomic Blood Spray flag only (never walk 3D children on worker threads).
			if (a.severed != 0 || a.dfDismembered.load(std::memory_order_acquire)) {
				Unshow(a);
				return;
			}
			if (TorqueMode(a)) {
				// Skyrim's ragdoll is the body: Skyrim poses the bones from it. Never call RefreshBones(a) here:
				// ShownPose is off, so writing live node->world on a worker thread (especially against SmoothRoot's
				// lagged top node) corrupts live bone matrices mid-render (detaching hair/boots and stretching robes).
				Unshow(a);
				return;
			}
			// Upright NPC driven through PLANCK's active ragdoll (including the 1-frame knockQueued gap until
			// IsInRagdollState() turns on): PLANCK's postPhysics pose copy writes the simulated Havok ragdoll pose
			// straight into the skeleton. Keep ShownPose off so visual mesh, hitboxes, weapons, and hair stay locked.
			if ((a.vrPlanckDriven || a.vrExpectPlanck) && !a.ragdolled && !a.pinned && !a.death && a.flying == 0 && !a_actor->IsInRagdollState()) {
				Unshow(a);
				return;
			}
			struct WritingGuard
			{
				std::atomic<bool>& flag;
				bool               active{ true };
				explicit WritingGuard(std::atomic<bool>& f) : flag(f) { flag.store(true, std::memory_order_release); }
				void Done()
				{
					if (active) {
						flag.store(false, std::memory_order_release);
						active = false;
					}
				}
				~WritingGuard() { Done(); }
			} writingGuard(a.shown.writing);
			// Skyrim's animated pose in world space (the bone locals are fresh from the graph), then Delirium's bones over it
			RefreshBones(a);
			if (a_postPhysics && !a.ragdolled && a.sky.driver && a_actor->IsInRagdollState()) {
				// the bones were just posed from Skyrim's ragdoll bodies: where each body sits on its bone
				Calibrate(a, a_actor);
				if (a.sky.linked) {
					a.ragdolled = true;
					a.ragdollAge = a.age;
				}
				if (a.takeover) {
					InheritVelocity(a);
				}
			}
			if (bodies_ && !a.ragdolled && !a.sky.linked && !a_actor->IsInRagdollState() && !vrmods::Planck() && a.sky.InWorld()) {
				// non-PLANCK fallback: on her feet with her bodies in Skyrim's world ([Bodies]): they follow Delirium's pose
				LinkBodies(a, a_actor);
				logger::info("{:08X}: on her feet with {} bodies in Skyrim's world: they follow Delirium's pose", a_actor->GetFormID(), a.sky.bodies.size());
			}
			if (TorqueMode(a)) {
				// Takeover just calibrated into TorqueMode on this pose copy
				writingGuard.Done();
				Unshow(a);
				return;
			}
			std::array<V3, 21> pos;
			std::array<Q, 21>  rot;
			// the live animation only from a real pre-physics pose copy: on a filler or post-physics frame the bones
			// hold our own/ragdoll pose, not the raw animation
			const bool follow = followAnimation_ && !a.knockQueued && !a.ragdolled && !a.filling && (!a_postPhysics || !vrmods::Planck());
			if (follow) {
				PartsFromBones(a, pos, rot, nullptr);
			}
			if (a.knockQueued || a.ragdolled) {
				// SmoothRoot refreshes the top node's world even when it leaves it where Skyrim put it: the skeleton below
				// has to follow before WriteBones reads it (a stale NPC Root left the pelvis ~5 cm off)
				SmoothRoot(a, a_actor, true, nullptr);
				auto*                          root3d = a_actor->Get3D(false);
				std::array<RE::NiAVObject*, 8> chain{};
				std::size_t                    n = 0;
				for (auto* c = a.com->parent; c && c != root3d && n < chain.size(); c = c->parent) {
					chain[n++] = c;
				}
				while (n > 0) {
					auto* c = chain[--n];
					if (c->parent) {
						c->world = c->parent->world * c->local;
					}
				}
				// WriteBones puts COM where the pelvis lands on ours: an offset left below COM would move COM instead
				if (ClearJointFixOffset(a.ref[0], a.com)) {
					UpdateTransforms(a.com);
				}
			}
			// trace, through F7's lead-in: Skyrim's pose (from its bodies) vs ours, relative to the pelvis = the jump the
			// switch to Skyrim's bodies will show
			std::array<RE::NiTransform, 21> sky{}, skyC{};
			const bool                      gap = trace_ && a_postPhysics && a.ragdolled && a.traceN < 100;
			const bool                      dump = gap && a.age - a.ragdollAge > 0.12f && !a.dumped;
			if (dump) {
				for (std::size_t i = 0; i < 21; ++i) {
					if (a.ref[i]) {
						skyC[i] = a.com->world.Invert() * a.ref[i]->world;
					}
				}
			}
			if (gap) {
				for (std::size_t i = 0; i < 21; ++i) {
					if (a.ref[i]) {
						sky[i] = a.ref[0]->world.Invert() * a.ref[i]->world;
					}
				}
			}
			a.haveSkyCom = a.ragdolled && a_postPhysics;
			if (a.haveSkyCom) {
				a.skyComLocal = a.com->local;
			}
			a.limbBlend = a.ragdolled ? LeadShare(a) : 1.0f;
			WriteBones(a);
			a.limbBlend = 1.0f;
			KeepPrevious(a_actor->Get3D(false), a.drawnWorld, a.drawnNext, a.nodeStack);
			writingGuard.Done();
			if (show_) {
				Show(a, a_actor->Get3D(false));  // her meshes draw this finished pose (body/show.cpp)
			} else {
				Unshow(a);
			}
			for (std::size_t i = 0; i < 21; ++i) {
				if (a.ref[i]) {
					a.written[i] = a.ref[i]->world;
				}
			}
			a.haveWritten = true;
			if (dump) {
				// every bone relative to NPC COM (a body in Skyrim's ragdoll): Skyrim's pose of it vs ours
				a.dumped = true;
				std::string s;
				for (std::size_t i = 0; i < 21; ++i) {
					if (!a.ref[i]) {
						continue;
					}
					const auto  ours = a.com->world.Invert() * a.ref[i]->world;
					const float d = (ours.translate - skyC[i].translate).Length() * a.com->world.scale * kUnit;
					const auto  m = skyC[i].rotate.Transpose() * ours.rotate;
					const float r = std::acos(std::clamp((m.entry[0][0] + m.entry[1][1] + m.entry[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f)) * 57.2958f;
					s += fmt::format(" {}={:.3f}m/{:.0f}", rig_[i].name, d, r);
				}
				logger::info("    gap dump {:.3f} (from NPC COM, Skyrim's vs ours):{}", a.age, s);
			}
			if (gap) {
				float       wp = 0, wr = 0;
				std::size_t ip = 0, ir = 0;
				std::string cl;
				for (std::size_t i = 1; i < 21; ++i) {
					if (!a.ref[i]) {
						continue;
					}
					const auto  ours = a.ref[0]->world.Invert() * a.ref[i]->world;
					const float d = (ours.translate - sky[i].translate).Length() * a.ref[0]->world.scale * kUnit;
					const auto  m = sky[i].rotate.Transpose() * ours.rotate;
					const float r = std::acos(std::clamp((m.entry[0][0] + m.entry[1][1] + m.entry[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f)) * 57.2958f;
					if (d > wp) {
						wp = d, ip = i;
					}
					if (r > wr) {
						wr = r, ir = i;
					}
					if (i == 13 || i == 17 || i == 14 || i == 18) {
						cl += fmt::format(" {} {:.0f}", rig_[i].name, r);
					}
				}
				logger::info("    gap {:.3f}: Skyrim's pose vs ours (from the pelvis): {:.3f} m ({}), {:.0f} deg ({});{}", a.age, wp, rig_[ip].name, wr, rig_[ir].name, cl);
			}
			// the bones as we just posed them: the bodies' targets until DriveRagdoll's next step sets its own
			for (auto& b : a.sky.bodies) {
				if (a_postPhysics || !b.hasTarget) {
					b.target = Scl({ b.node->world.translate.x, b.node->world.translate.y, b.node->world.translate.z }, kUnit);
					b.targetRot = FromMat(b.node->world.rotate);
					b.hasTarget = true;
				}
			}
			if (follow) {
				// the posture to hold follows the live animation: a guard stays up, a talking NPC keeps gesturing
				// (not once ragdolled: then the "animation" is Skyrim's ragdoll, which is us)
				RecordPose(a, a_actor, pos, rot);
				SetIncomingPose(a, pos, rot);
				StandingLegs(a, pos, rot);
				SetZeroPose(a, pos, rot);
			}
			return;
		}
	}

	void Engine::UpdateHybridBlend(Active& a, RE::Actor* a_actor, bool a_balancing, bool a_fallen, float a_ke, float a_dt)
	{
		if (!dl.nm_agent_set_joint_pose_weights) {
			return;
		}
		auto clearBlend = [&]() {
			if (a.hybridActive) {
				dl.nm_agent_set_joint_pose_weights(a.agent, nullptr, 0, 0.0f);
				a.hybridActive = false;
				a.poseWeights.fill(0.0f);
			}
			a.preRecovering = false;
			a.preRecover = 0.0f;
		};
		const bool eligible = followAnimation_ && !a.knockQueued && !a.ragdolled && !a.pinned && !a.death && !a.heldDeath &&
		                      a.flying == 0 && a.severed == 0 && a.burnUntil < 0.0f && a.shockUntil < 0.0f &&
		                      a.chillUntil < 0.0f && a.reelUntil < 0.0f && a_balancing && !a_fallen;
		if (!eligible) {
			clearBlend();
			return;
		}
		// Ease from the actual recoil weights. Starting at zero here can
		// briefly drop a raised guard just as the actor regains balance.
		auto recoverPose = [&](float legs) {
			const float alpha = stance::Approach(0.0f, 1.0f, a_dt, a.hybridLight ? 0.10f : 0.17f);
			for (std::size_t j = 0; j < a.poseWeights.size(); ++j) {
				const float target = j < 6 ? legs : 0.90f;
				a.poseWeights[j] += (target - a.poseWeights[j]) * alpha;
			}
			dl.nm_agent_set_joint_pose_weights(a.agent, a.poseWeights.data(), 20, std::max(hybridStiff_, 12.5f));
			a.hybridActive = true;
		};
		if (a.blendingOut) {
			if (preRecovery_) {
				recoverPose(a_ke < 1.5f ? 0.30f : 0.0f);
			}
			return;
		}
		// Let a catch step finish before pulling the body back to animation.
		// Hysteresis avoids toggling at the boundary. The calm-out fallback
		// still releases stationary actors on odd terrain.
		const float preDelay = (a.hybridLight ? 0.25f : 0.45f) + 0.25f * (1.0f - a.fatigueStrength);
		const bool  supported = a.support.risk < (a.preRecovering ? 0.55f : 0.25f);
		const bool  canPreRecover = preRecovery_ && autoRelease_ && supported && !a.skyStagger &&
		                            a.sincePush > preDelay && a_ke < (a.hybridLight ? 4.0f : 3.0f);
		if (canPreRecover) {
			if (!a.preRecovering) {
				a.preRecovering = true;
				a.preRecover = 0.0f;
				logger::info("{:08X}: pre-recovery: activePose upper body into Skyrim stance (KE {:.2f}{})", a_actor->GetFormID(), a_ke, a.hybridLight ? ", light hybrid" : "");
			}
			a.preRecover += a_dt;
			recoverPose(a_ke < 1.8f || a.hybridLight ? 0.35f * (1.0f - a.support.risk) : 0.0f);
			const float poseErr = dl.nm_agent_pose_error ? dl.nm_agent_pose_error(a.agent, "ub") : 1.0f;
			const float minTime = a.hybridLight ? 0.18f : 0.28f;
			const float maxTime = a.hybridLight ? 0.50f : 0.80f;
			if (a_ke < (a.hybridLight ? 2.5f : 1.8f) && a.preRecover >= minTime && (poseErr < 0.24f || a.preRecover >= maxTime)) {
				a.preRecovering = false;
				a.preRecover = 0.0f;
				a.blendingOut = true;
				logger::info("{:08X}: standing recovery: aligned (KE {:.2f}, poseErr {:.2f} rad), blending out smoothly", a_actor->GetFormID(), a_ke, poseErr);
			}
			return;
		}
		a.preRecovering = false;
		a.preRecover = 0.0f;

		// Phase 2: Impulse-scaled & hit-zone-localized hybrid animation-physics blending during bumps / light / medium hits
		if (!hybridBlend_ || (a.hybridImpulse <= 0.0f && !a.hybridLight)) {
			clearBlend();
			return;
		}
		float baseW = 0.0f;
		if (a.hybridLight || a.hybridImpulse <= flinchBelow_) {
			const float ramp = std::clamp(a.sincePush / 0.35f, 0.0f, 1.0f);
			baseW = hybridLightWeight_ + (0.88f - hybridLightWeight_) * ramp;
		} else if (a.hybridImpulse < hybridFullPhysPush_) {
			const float span = std::max(hybridFullPhysPush_ - flinchBelow_, 1.0f);
			const float frac = std::clamp(1.0f - (a.hybridImpulse - flinchBelow_) / span, 0.0f, 1.0f);
			const float ramp = std::clamp((a.sincePush - 0.12f) / 0.45f, 0.0f, 1.0f);
			baseW = std::clamp(hybridMedWeight_ * frac + 0.50f * ramp, 0.0f, 0.82f);
		} else if (a.sincePush > 0.35f) {
			// Heavy hit: pure physics on impact, gently starts regaining posture after 0.35 s
			const float ramp = std::clamp((a.sincePush - 0.35f) / 0.60f, 0.0f, 1.0f);
			baseW = 0.45f * ramp;
		}
		// Fatigue coupling: exhausted/bloodied NPCs hold their animated stance looser and yield more physically
		if (fatigueEnable_) {
			baseW *= (0.45f + 0.55f * std::clamp(a.fatigueStrength, 0.0f, 1.0f));
		}
		if (baseW <= 0.01f) {
			clearBlend();
			return;
		}
		// Upper body (6..19) blends toward live animation; legs stay 0.0 for full balance except gentle tracking on light non-interrupting hits
		std::array<float, 20> w{};
		if (a.hybridLight && a_ke < 4.5f) {
			const float legW = std::clamp(baseW * 0.45f, 0.0f, 0.38f) * (1.0f - a.support.risk);
			for (std::size_t j = 0; j < 6; ++j) {
				w[j] = legW;
			}
		}
		for (std::size_t j = 6; j < 20; ++j) {
			w[j] = baseW;
		}
		// Hit-zone localization: the struck limb/zone relaxes into pure physics recoil while unhit limbs hold posture
		const float zoneDecay = 1.0f - std::clamp(a.sincePush / 0.45f, 0.0f, 1.0f);
		const float hitScale = std::clamp(1.0f - hybridHitDrop_ * zoneDecay, 0.08f, 1.0f);
		const int   hp = a.hybridHitPart;
		if (hp >= 13 && hp <= 16) {
			for (std::size_t j = 12; j <= 15; ++j) {
				w[j] *= hitScale;
			}
		} else if (hp >= 17 && hp <= 20) {
			for (std::size_t j = 16; j <= 19; ++j) {
				w[j] *= hitScale;
			}
		} else if (hp == 11 || hp == 12) {
			w[10] *= hitScale * 0.5f;
			w[11] *= hitScale * 0.5f;
			w[8] *= 0.45f + 0.55f * hitScale;
			w[9] *= 0.45f + 0.55f * hitScale;
		} else if (hp >= 7 && hp <= 10) {
			for (std::size_t j = 6; j <= 9; ++j) {
				w[j] *= hitScale;
			}
		} else if (hp >= 1 && hp <= 3) {
			for (std::size_t j = 0; j <= 2; ++j) {
				w[j] *= hitScale;
			}
		} else if (hp >= 4 && hp <= 6) {
			for (std::size_t j = 3; j <= 5; ++j) {
				w[j] *= hitScale;
			}
		}
		a.poseWeights = w;
		dl.nm_agent_set_joint_pose_weights(a.agent, w.data(), 20, hybridStiff_);
		a.hybridActive = true;
	}

	void Engine::AddLimbTrauma(RE::Actor* a_actor, int a_part, float a_damage, float a_push)
	{
		if (!fatigueEnable_ || fatigueTraumaScale_ <= 0.0f || !a_actor || a_part <= 0 || a_part >= 21) {
			return;
		}
		int z = -1;
		if (a_part >= 1 && a_part <= 3) {
			z = 0;  // Left leg
		} else if (a_part >= 4 && a_part <= 6) {
			z = 1;  // Right leg
		} else if (a_part >= 13 && a_part <= 16) {
			z = 2;  // Left arm
		} else if (a_part >= 17 && a_part <= 20) {
			z = 3;  // Right arm
		} else if (a_part >= 7 && a_part <= 12) {
			z = 4;  // Torso / neck / head
		}
		if (z < 0) {
			return;
		}
		auto*       av = a_actor->AsActorValueOwner();
		const float maxHp = av ? std::max(av->GetPermanentActorValue(RE::ActorValue::kHealth), 40.0f) : 100.0f;
		const float dmgShare = a_damage > 0.0f ? (a_damage / maxHp) : (a_push > 40.0f ? 0.05f : 0.02f);
		const float add = std::clamp(dmgShare * fatigueTraumaScale_, 0.0f, 0.55f);
		if (add <= 0.001f) {
			return;
		}
		const auto now = std::chrono::steady_clock::now();
		float      prev = 0.0f;
		float      cur = 0.0f;
		{
			std::scoped_lock tl(traumaLock_);
			if (trauma_.size() > 128) {
				std::erase_if(trauma_, [&](const auto& kv) { return now - kv.second.lastUpdate > std::chrono::seconds(90); });
			}
			auto& tr = trauma_[a_actor->GetFormID()];
			prev = tr.zone[static_cast<std::size_t>(z)];
			cur = std::clamp(prev + add, 0.0f, fatigueMaxWeakness_);
			tr.zone[static_cast<std::size_t>(z)] = cur;
			tr.lastUpdate = now;
		}
		static constexpr const char* kZoneNames[5]{ "left leg", "right leg", "left arm", "right arm", "torso/neck" };
		if (prev < 0.35f && cur >= 0.35f) {
			logger::info("{:08X}: limb trauma: {} weakened to {:.0f}% strength", a_actor->GetFormID(), kZoneNames[z],
				(1.0f - cur) * 100.0f);
		}
	}

	void Engine::UpdateFatigue(Active& a, RE::Actor* a_actor, bool a_balancing, bool a_fallen, float a_ke, float a_dt)
	{
		if (!dl.nm_agent_set_strength || !dl.nm_agent_set_joint_strengths) {
			return;
		}
		if (!fatigueEnable_ && !a.env.perched && !a.env.dangling && balanceYield_ <= 0.0f) {
			if (std::abs(a.fatigueStrength - 1.0f) > 1e-3f) {
				a.fatigueStrength = 1.0f;
				dl.nm_agent_set_strength(a.agent, 1.0f);
				dl.nm_agent_set_joint_strengths(a.agent, nullptr, 0);
			}
			return;
		}
		auto*       av = a_actor->AsActorValueOwner();
		const float maxHp = av ? std::max(av->GetPermanentActorValue(RE::ActorValue::kHealth), 1.0f) : 100.0f;
		const float hpPct = av ? std::clamp(av->GetActorValue(RE::ActorValue::kHealth) / maxHp, 0.0f, 1.0f) : 1.0f;
		const float maxSt = av ? std::max(av->GetPermanentActorValue(RE::ActorValue::kStamina), 1.0f) : 100.0f;
		const float stPct = av ? std::clamp(av->GetActorValue(RE::ActorValue::kStamina) / maxSt, 0.0f, 1.0f) : 1.0f;

		float bodyStr = 1.0f;
		if (fatigueEnable_) {
			if (a.death || a.heldDeath) {
				if (!a.dyingDecayInit) {
					a.dyingDecayInit = true;
					a.dyingStartStrength = std::clamp(a.fatigueStrength, 0.25f, 1.0f);
					a.dyingElapsed = 0.0f;
				}
				a.dyingElapsed += a_dt;
				const float u = std::clamp(a.dyingElapsed / std::max(fatigueDyingTime_, 0.1f), 0.0f, 1.0f);
				const float rem = 1.0f - u;
				bodyStr = 0.08f + (a.dyingStartStrength - 0.08f) * rem * rem;
			} else {
				a.dyingDecayInit = false;
				a.dyingElapsed = 0.0f;
				const float hpFactor = fatigueMinHealth_ + (1.0f - fatigueMinHealth_) * std::pow(hpPct, 0.85f);
				const float stFactor = 1.0f - fatigueStaminaWeight_ * (1.0f - stPct);
				bodyStr = std::clamp(hpFactor * stFactor, 0.20f, 1.0f);
			}
		}
		a.fatigueStrength = bodyStr;
		// When draped over steep/elevated clutter (box, stall counter, railing), temporarily soften muscles so limbs slide off cleanly;
		// when dangling / foot-hooked, keep upper-body strength active so the NPC visibly reaches and struggles with their arms.
		const float appliedBodyStr = a.env.dangling ? std::max(bodyStr, 0.85f) :
		                             a.env.perched  ? std::clamp(bodyStr * perchedSoftness_, 0.12f, 1.0f) :
		                                              bodyStr;
		dl.nm_agent_set_strength(a.agent, appliedBodyStr);

		std::array<float, 20> js;
		js.fill(1.0f);
		if (fatigueEnable_ && fatigueTraumaScale_ > 0.0f) {
			std::array<float, 5> zones{};
			bool                 haveTrauma = false;
			{
				std::scoped_lock tl(traumaLock_);
				if (auto it = trauma_.find(a_actor->GetFormID()); it != trauma_.end()) {
					auto& tr = it->second;
					tr.lastUpdate = std::chrono::steady_clock::now();
					if (!a.death && !a.heldDeath && fatigueDecayRate_ > 0.0f) {
						const float decay = fatigueDecayRate_ * a_dt * (hpPct > 0.98f ? 4.0f : 1.0f);
						for (float& z : tr.zone) {
							z = std::max(0.0f, z - decay);
						}
					}
					zones = tr.zone;
					haveTrauma = true;
				}
			}
			if (haveTrauma) {
				auto applyZone = [&](std::size_t lo, std::size_t hi, float t) {
					const float s = std::clamp(1.0f - t, 0.15f, 1.0f);
					for (std::size_t j = lo; j <= hi; ++j) {
						js[j] = s;
					}
				};
				applyZone(0, 2, zones[0]);    // Left leg
				applyZone(3, 5, zones[1]);    // Right leg
				applyZone(12, 15, zones[2]);  // Left arm
				applyZone(16, 19, zones[3]);  // Right arm
				applyZone(6, 11, zones[4]);   // Torso / neck
			}
		}
		if (a.env.dangling) {
			for (std::size_t j = 6; j < 20; ++j) {
				js[j] = std::max(js[j], 0.85f);
			}
		}
		// Gradual pre-fall balance loss: as an upright NPC tilts past ~18 deg or stumbles hard, smoothly soften
		// hips/knees/ankles so their legs buckle organically into deeper catch-steps before collapsing instead
		// of staying rigid until the instant has_fallen flips true.
		if (balanceYield_ > 0.0f && a_balancing && !a_fallen && !a.knockQueued && !a.death) {
			float pp[3]{}, hp[3]{}, q[4]{}, cp[3]{}, cv[3]{};
			dl.nm_agent_get_part_transform(a.agent, 0, pp, q);
			dl.nm_agent_get_part_transform(a.agent, kHead, hp, q);
			dl.nm_agent_get_com(a.agent, cp, cv);
			const float dx = hp[0] - pp[0], dy = hp[1] - pp[1], dz = hp[2] - pp[2];
			const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
			const float upDot = len > 0.1f ? std::clamp(dz / len, -1.0f, 1.0f) : 1.0f;
			// cos(18 deg) ~= 0.951, cos(45 deg) ~= 0.707
			const float tiltFrac = std::clamp((0.95f - upDot) / 0.25f, 0.0f, 1.0f);
			const float hSpeed = std::sqrt(cv[0] * cv[0] + cv[1] * cv[1]);
			const float velFrac = std::clamp((hSpeed - 1.3f) / 1.8f, 0.0f, 1.0f);
			const float keFrac = std::clamp((a_ke - 7.0f) / 16.0f, 0.0f, 1.0f);
			const float fatigueAmp = 1.0f + 0.45f * (1.0f - bodyStr);
			const float motion = std::max(tiltFrac, 0.65f * velFrac + 0.35f * keFrac);
			const float instability = std::clamp(std::max(motion, 0.50f * a.support.risk) * fatigueAmp, 0.0f, 1.0f);
			if (instability > 0.02f) {
				const float left = stance::LegStrength(balanceYield_, instability, 1.0f - a.support.right);
				const float right = stance::LegStrength(balanceYield_, instability, a.support.right);
				for (std::size_t j = 0; j < 3; ++j) {
					js[j] *= left;
					js[j + 3] *= right;
				}
			}
		}
		dl.nm_agent_set_joint_strengths(a.agent, js.data(), 20);
	}

}
