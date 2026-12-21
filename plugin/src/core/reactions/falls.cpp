// Off a ledge on her own: an NPC that drops more than [Falls] fHighFallDrop m (Skyrim's character controller in the
// air) is taken into Delirium mid-air, moving as she fell (no-snap entry, body/takeover.cpp), and falls with its
// highFall (arms out, legs ready, its own catch). On the ground the landing hands her to Skyrim's ragdoll and its
// get-up, as a throw does (body/update.cpp). Skyrim still deals its own fall damage.
#include "shared.h"

namespace delirium
{
	void Engine::WatchFall(RE::Actor* a_actor)
	{
		if (a_actor->IsPlayerRef() || a_actor->IsInRagdollState() || a_actor->IsDead()) {
			return;
		}
		auto* cc = a_actor->GetCharController();
		if (!cc || cc->context.currentState != RE::hkpCharacterStateType::kInAir) {
			return;
		}
		const float drop = (cc->fallStartHeight - a_actor->GetPosition().z) * kUnit;
		// a drop she can have fallen in her time in the air. Seen: getting up from a ragdoll the controller is in the
		// air for a frame with fallStartHeight 0, which below z 0 (Whiterun) read as a 49 m fall after 0.02 s; she was
		// taken down again on every get-up
		constexpr float kMostG = 40.0f;  // m/s2, well over Skyrim's
		const float     fallen = 1.0f + 0.5f * kMostG * cc->fallTime * cc->fallTime;
		// and she is coming down: also seen, a controller left in the air for seconds on an NPC standing still
		RE::NiPoint3 vel;
		a_actor->GetLinearVelocity(vel);
		const float vz = vel.z * kUnit;
		const bool  fastDrop = cc->fallTime >= 0.22f && drop >= std::min(highFallDrop_, 0.70f) && vz < -2.4f;
		const bool  deepDrop = drop >= highFallDrop_ && vz < -1.8f;
		if ((!fastDrop && !deepDrop) || drop > fallen || !Eligible(a_actor, "high fall", true)) {
			return;
		}
		const auto id = a_actor->GetFormID();
		if (FindActive(a_actor) || IsSkipped(id)) {
			return;
		}
		std::scoped_lock l(lock_);
		if (FindActive(a_actor) || IsSkipped(id)) {
			return;
		}
		if (std::ranges::find(noFallBody_, id) != noFallBody_.end()) {
			return;
		}
		logger::info("{:08X} '{}': falling {:.1f} m so far ({:.2f} s in the air, vz {:.1f} m/s): cliff tumble", id, a_actor->GetName(), drop, cc->fallTime, vz);
		// Pass a_forDeath=true so cliff falls work at any distance and don't lock into upright PLANCK/FollowActor mode.
		std::unique_lock<std::recursive_mutex> al;
		auto                                   act = Activate(a_actor, al, false, false, true);
		if (!act) {
			noFallBody_.push_back(id);  // no Delirium body for this skeleton: not tried again
			return;
		}
		auto& a = *act;
		// Ensure all parts carry the actor's real walking/falling momentum (works forward & backward off a cliff)
		const float vx = vel.x * kUnit, vy = vel.y * kUnit;
		const float vh = std::sqrt(vx * vx + vy * vy);
		for (int i = 0; i < 21; ++i) {
			float pp[3]{}, pq[4]{};
			dl.nm_agent_get_part_transform(a.agent, i, pp, pq);
			const float lv[3]{ vx, vy, vz };
			const float av[3]{ 0.0f, 0.0f, 0.0f };
			dl.nm_agent_set_part_state(a.agent, i, pp, pq, lv, av);
		}
		dl.nm_msg_begin(a.agent, "stopAllBehaviours");
		dl.nm_msg_send(a.agent, a.world);
		dl.nm_msg_begin(a.agent, "highFall");
		dl.nm_msg_set_bool(a.agent, "start", 1);
		if (dl.nm_msg_send(a.agent, a.world) < 0) {
			logger::error("  high fall: {}", LastError());
		}
		// Add a natural tumble impulse at the head along their horizontal cliff walk-off direction (forward or backward)
		{
			float hp[3]{}, hq[4]{};
			dl.nm_agent_get_part_transform(a.agent, kHead, hp, hq);
			float tx = 0.0f, ty = 0.0f;
			if (vh > 0.25f) {
				tx = vx / vh;
				ty = vy / vh;
			} else {
				const float h = a_actor->GetAngleZ();
				tx = std::sin(h);
				ty = std::cos(h);
			}
			const float mag = std::clamp(10.0f + 4.0f * vh, 10.0f, 22.0f);
			const float imp[3]{ tx * mag, ty * mag, 0.0f };
			dl.nm_agent_apply_push(a.agent, hp, imp);
		}
		a.flying = 1;
		a.flyMode = 2;
		a.ledgeFall = true;
		a.flyAt = a.age;
		a.braced = false;
		a.braceCheckAt = a.age + 0.1f;
		a.writheFor = writheTime_ + writheAdd_ * std::clamp(drop / 6.0f, 0.2f, 1.0f);
		a.writheOomph = std::clamp(drop / 6.0f, 0.2f, 1.0f);
		a.writheElement = -1;
		a.knockQueued = true;
		a.vrPlanckDriven = false;
		Reacting(a);
		// Hand immediately into Skyrim's Havok ragdoll so real gravity + cliff terrain carry the tumble (no mid-air root freeze)
		const RE::NiPoint3 lean(vx, vy, 0.0f);
		g_tasks->AddTask([h = a.actor, lean]() {
			if (auto act = h.get(); act && act->Get3D(false) && !act->IsDisabled() && !act->IsInRagdollState() && Engine::Get().KeepsDown(act.get())) {
				if (auto* proc = act->GetActorRuntimeData().currentProcess) {
					auto*      race = act->GetRace();
					const bool lift = race && race->data.flags.any(RE::RACE_DATA::Flag::kNoKnockdowns) && Engine::Get().Creature(act.get());
					if (lift) {
						race->data.flags.reset(RE::RACE_DATA::Flag::kNoKnockdowns);
					}
					proc->KnockExplosion(act.get(), KnockSource(act.get(), lean), 0.0f);
					if (lift) {
						race->data.flags.set(RE::RACE_DATA::Flag::kNoKnockdowns);
					}
					logger::info("{:08X}: cliff fall -> into Skyrim's ragdoll state", act->GetFormID());
				}
			}
		});
	}

	bool Engine::LedgeLanded(const Active& a) const
	{
		// her own drop: the head close over the ground under it, or the fall stopped (on a slope, a ledge, a body)
		float hp[3]{}, hq[4]{}, cp[3]{}, cv[3]{};
		dl.nm_agent_get_part_transform(a.agent, kHead, hp, hq);
		dl.nm_agent_get_com(a.agent, cp, cv);
		const float t = a.age - a.flyAt;
		const float down[3]{ 0.0f, 0.0f, -1.0f };
		float       dist = 0.0f, n[3]{};
		const bool  close = dl.nm_world_raycast(a.world, hp, down, 0.6f, &dist, n) > 0;
		return (a.flying == 2 && t > 0.35f && (close || cv[2] > -0.8f)) || t > 8.0f;
	}
}
