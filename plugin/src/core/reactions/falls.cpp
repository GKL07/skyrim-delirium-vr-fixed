// Mid-air takeovers and the shared handoff to Skyrim's physical ragdoll.
#include "shared.h"

namespace delirium
{
	// Run Skyrim's transition on the main thread. Never add a second impulse:
	// the first physics drive supplies the existing per-part momentum once.
	void Engine::QueueKnock(Active& a, RE::Actor* a_actor, RE::NiPoint3 a_direction)
	{
		if (a.knockQueued || a.death || !g_tasks) {
			return;
		}
		a.knockQueued = true;
		a.vrExpectPlanck = false;
		if (a.flying || a.ragdolled || a_actor->IsInRagdollState()) {
			a.vrPlanckDriven = false;
		}
		FreeCombat(a);
		StopEnv(a, true);
		// A handle alone could refer to a later reaction after a grab, release or reload.
		std::weak_ptr<Active> queued = FindActive(a_actor);
		g_tasks->AddTask([h = a.actor, queued, a_direction]() {
			auto self = h.get();
			auto pending = queued.lock();
			auto& engine = Engine::Get();
			if (!self || !pending || pending->released || engine.FindActive(self.get()) != pending ||
				self->IsDisabled() || self->IsDead() || self->Get3D(false) != pending->root.get() ||
				self->IsInRagdollState() || self->AsActorState()->GetKnockState() != RE::KNOCK_STATE_ENUM::kNormal ||
				vrmods::HiggsHolds(self.get()) || vrmods::HiggsHeldRecently(self.get(), kAfterHiggs)) {
				return;
			}
			if (auto* proc = self->GetActorRuntimeData().currentProcess) {
				// Preserve the existing exception for enabled creature races.
				auto* race = self->GetRace();
				const bool lift = race && race->data.flags.any(RE::RACE_DATA::Flag::kNoKnockdowns) && engine.Creature(self.get());
				if (lift) {
					race->data.flags.reset(RE::RACE_DATA::Flag::kNoKnockdowns);
				}
				proc->KnockExplosion(self.get(), KnockSource(self.get(), a_direction), 0.0f);
				if (lift) {
					race->data.flags.set(RE::RACE_DATA::Flag::kNoKnockdowns);
				}
				logger::info("{:08X}: requested Skyrim ragdoll (zero force)", self->GetFormID());
			}
		});
	}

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
		if (drop < highFallDrop_ || drop > fallen || vz > -2.5f || !Eligible(a_actor, "high fall", true)) {
			return;
		}
		const auto id = a_actor->GetFormID();
		if (FindActive(a_actor) || IsSkipped(id) || vrmods::HiggsHolds(a_actor) || vrmods::HiggsHeldRecently(a_actor, kAfterHiggs)) {
			return;
		}
		std::unique_lock l(lock_);
		if (FindActive(a_actor) || IsSkipped(id)) {
			return;
		}
		if (std::ranges::find(noFallBody_, id) != noFallBody_.end() || AtActiveCap()) {
			return;
		}
		logger::info("{:08X} '{}': falling {:.1f} m so far ({:.2f} s in the air, vz {:.1f} m/s): high fall", id, a_actor->GetName(), drop, cc->fallTime, vz);
		// A falling controller can be outside PLANCK's upright activation radius.
		std::unique_lock<std::recursive_mutex> al;
		auto                                   act = Activate(a_actor, al, l, false, false, true);
		if (!act) {
			if (!vrmods::HiggsHolds(a_actor) && !vrmods::HiggsHeldRecently(a_actor, kAfterHiggs)) {
				noFallBody_.push_back(id);  // unsupported skeleton
			}
			return;
		}
		auto& a = *act;
		dl.nm_msg_begin(a.agent, "stopAllBehaviours");
		dl.nm_msg_send(a.agent, a.world);
		dl.nm_msg_begin(a.agent, "highFall");
		dl.nm_msg_set_bool(a.agent, "start", 1);
		if (dl.nm_msg_send(a.agent, a.world) < 0) {
			logger::error("  high fall: {}", LastError());
		}
		a.flying = 1;
		a.flyMode = 2;
		a.ledgeFall = true;
		a.flyAt = a.age;
		a.descent = {};
		a.descent.peak = -vz;
		a.braceCheckAt = a.age;
		a.writheFor = writheTime_ + writheAdd_ * std::clamp(drop / 10.0f, 0.0f, 1.0f);
		a.writheOomph = std::clamp(drop / 10.0f, 0.0f, 1.0f);
		a.writheElement = -1;
		Reacting(a);
		if (REL::Module::IsVR()) {
			QueueKnock(a, a_actor, { vel.x, vel.y, 0.0f });
		}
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
		return (a.flying == 2 && t > 0.3f && (close || cv[2] > -1.0f)) || t > 8.0f;
	}
}
