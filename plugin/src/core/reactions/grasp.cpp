// Grip reactions never initiate a knockdown. HIGGS controls the held body and PLANCK
// retains its normal grab/tug rules. Delirium follows the measured pose in both states.
#include "shared.h"

namespace delirium
{
	namespace
	{
		RE::bhkWorldObject* CollisionBody(RE::NiAVObject* node)
		{
			auto* obj = node && node->collisionObject ? node->collisionObject->AsBhkNiCollisionObject() : nullptr;
			return obj ? obj->body.get() : nullptr;
		}

		bool GripEligible(RE::Actor* actor)
		{
			const auto* state = actor->AsActorState();
			return !actor->IsDead() && !actor->IsChild() && !actor->IsGhost() && !actor->IsInKillMove() &&
			       !state->IsSwimming() && !state->IsFlying() && !state->IsBleedingOut() &&
			       state->GetSitSleepState() == RE::SIT_SLEEP_STATE::kNormal && !actor->IsOnMount() &&
			       actor->AsActorValueOwner()->GetActorValue(RE::ActorValue::kParalysis) <= 0.0f;
		}
	}

	int Engine::GripPart(RE::Actor* actor, RE::NiObject* body, RE::NiObject* hand) const
	{
		auto* root = actor->Get3D(false);
		if (!root || !body || !ready_ || actor->IsPlayerRef()) {
			return -1;
		}
		int part = -1;
		for (int i = 0; i < 21; ++i) {
			auto* bone = root->GetObjectByName(RE::BSFixedString(rig_[i].ref.c_str()));
			if (CollisionBody(bone) == body) {
				part = i;
				break;
			}
		}
		if (part < 0 && CollisionBody(root->GetObjectByName("NPC COM [COM ]")) == body) {
			part = 0;
		}
		// Some humanoid rigs have no separate neck collider. Disambiguate an upper
		// spine grip using the HIGGS palm in Havok metres, once at contact.
		if (part >= 8 && part <= 10 && hand) {
			auto* bhk = hand->AsBhkRigidBody();
			auto* palm = bhk ? bhk->GetRigidBody() : nullptr;
			auto* neck = root->GetObjectByName(RE::BSFixedString(rig_[11].ref.c_str()));
			if (palm && neck) {
				const auto* pos = reinterpret_cast<const float*>(&palm->motion.motionState.transform.translation);
				const auto delta = RE::NiPoint3(pos[0], pos[1], pos[2]) - neck->world.translate * kUnit;
				if (delta.Length() < 0.19f * neck->world.scale) {
					return 11;
				}
			}
		}
		return part;
	}

	void Engine::TryGrip(RE::Actor* actor)
	{
		const auto id = actor->GetFormID();
		if (!vrmods::Planck() || FindActive(actor) || !vrmods::Contacts(id).revision || !vrmods::HiggsHolds(actor) ||
		    !Eligible(actor, "grip", true) || !GripEligible(actor) || actor->GetCurrentScene()) {
			return;
		}
		auto* race = actor->GetRace();
		if (!race || !race->HasKeywordString("ActorTypeNPC") || race->data.raceSize >= RE::RACE_SIZE::kLarge) {
			return;
		}
		std::unique_lock l(lock_);
		if (FindActive(actor) || AtActiveCap()) {
			return;
		}
		std::unique_lock<std::recursive_mutex> al;
		if (auto act = Activate(actor, al, l, false, false, false, true); act && act->grasp.active) {
			UnmarkSkipped(id);
			logger::info("{:08X}: following HIGGS grip, leaving knockdown to PLANCK", id);
		}
	}

	bool Engine::StepGrip(Active& a, RE::Actor* actor, float delta, bool holding)
	{
		auto& g = a.grasp;
		g.ready = false;
		g.weight.fill(0);
		if (!gripReactions_ || !takeOver_ || !vrTakeOver_ || !GripEligible(actor) || a.death || a.severed ||
		    !a.worldPatch || !a.agent || !a.world || actor->GetCurrentScene()) {
			return false;
		}
		if (holding) {
			const auto contacts = vrmods::Contacts(a.formId);
			if (!contacts.revision) {
				return true;  // waiting for the main-thread contact snapshot
			}
			g.contacts = contacts;
		} else {
			const auto knock = actor->AsActorState()->GetKnockState();
			if (knock == RE::KNOCK_STATE_ENUM::kQueued || knock == RE::KNOCK_STATE_ENUM::kGetUp) {
				return false;
			}
		}
		const float dt = std::clamp(delta, 0.0f, 0.05f);
		if (!(dt > 0)) {
			return true;
		}
		a.age += dt;
		grasp::Bones p{}, centre{}, velocity{}, spin{};
		std::array<Q, 21> rot{};
		PartsFromBones(a, centre, rot, nullptr);
		PartSpeeds(a, centre, rot, velocity, spin);
		for (int i = 0; i < 21; ++i) {
			const auto j = (a.ref[i]->world.translate - a.origin) * kUnit;
			p[i] = { j.x, j.y, j.z };
			const float x[]{ centre[i].x, centre[i].y, centre[i].z }, q[]{ rot[i].x, rot[i].y, rot[i].z, rot[i].w };
			const float v[]{ velocity[i].x, velocity[i].y, velocity[i].z }, w[]{ spin[i].x, spin[i].y, spin[i].z };
			if (!std::isfinite(j.x + j.y + j.z + x[0] + x[1] + x[2] + q[0] + q[1] + q[2] + q[3]) ||
			    dl.nm_agent_set_part_state(a.agent, i, x, q, v, w) < 0) {
				return false;
			}
		}
		const grasp::Frame frame(p);
		const float scale = a.scale;
		const bool upright = frame.up.z > 0.67f && p[11].z - p[0].z > 0.28f * scale;
		float cp[3]{}, cv[3]{};
		if (dl.nm_agent_get_com(a.agent, cp, cv) < 0 || !std::isfinite(cp[0] + cp[1] + cp[2] + cv[0] + cv[1] + cv[2])) {
			return false;
		}
		const V3 comVelocity{ cv[0], cv[1], cv[2] };
		const V3 lead = grasp::Limit({ cp[0] - p[0].x + cv[0] * 0.16f, cp[1] - p[0].y + cv[1] * 0.16f, 0 }, 0.17f * scale);
		const V3 left = grasp::Unit({ frame.left.x, frame.left.y, 0 }, { -1, 0, 0 });
		const V3 front{ left.y, -left.x, 0 };
		bool reachable[2]{}, supported = false;
		V3 ankle[2]{};
		for (int side = 0; side < 2; ++side) {
			const int hip = 1 + side * 3;
			if (!g.contacts.Free(hip) || !upright || !a.worldPatch->hasGround) {
				continue;
			}
			// Probe under the intended foot and the existing foot separately. A target
			// across a gap can invite a step, but only a loaded foot permits a set-down.
			auto floor = [&](V3 at, float& height) {
				const float from[]{ at.x, at.y, p[0].z + 0.10f * scale }, down[]{ 0.0f, 0.0f, -1.0f };
				float d{}, normal[3]{};
				if (dl.nm_world_raycast(a.world, from, down, 1.55f * scale, &d, normal) <= 0 || normal[2] < 0.60f) {
					return false;
				}
				height = from[2] - d;
				return true;
			};
			const V3 foot = p[hip + 2];
			const float length = grasp::Length(Sub(p[hip], p[hip + 1])) + grasp::Length(Sub(p[hip + 1], foot));
			ankle[side] = Add(Add(p[0], lead), Scl(left, (side == 0 ? 0.155f : -0.155f) * scale));
			float ground{};
			if (floor(ankle[side], ground)) {
				ankle[side].z = ground + 0.095f * scale;
				reachable[side] = p[hip].z > ground + 0.42f * scale &&
					grasp::Length(Sub(ankle[side], p[hip])) < length + 0.24f * scale;
			}
			if (floor(foot, ground) && p[hip].z > ground + 0.56f * scale &&
			    std::abs(foot.z - ground - 0.095f * scale) < 0.105f * scale &&
			    std::hypot(cp[0] - foot.x, cp[1] - foot.y) < 0.38f * scale) {
				supported = true;
			}
		}
		const bool wasRecovering = g.recovering;
		if (!g.Update(dt, holding, upright, supported || reachable[0] || reachable[1], supported, comVelocity)) {
			return false;
		}
		if (g.recovering && !wasRecovering) {
			logger::info("{:08X}: supported set-down, easing out of grip", a.formId);
		}
		g.pose = rot;
		g.Reach(p, rot, frame, scale);
		const float settle = g.recovering ? std::clamp((0.70f - g.recoveryAge) / 0.24f, 0.0f, 1.0f) : 1.0f;
		const float legs = g.support * settle;
		for (int side = 0; side < 2; ++side) {
			if (reachable[side]) {
				const int hip = 1 + side * 3;
				g.Limb(p, rot, hip, ankle[side], front, legs * (supported ? 0.55f : 0.85f));
			}
		}
		// Keep chest muscles active when a limb is being pulled. Never turn a gripped torso.
		for (int i : { 7, 8, 10 }) {
			if (g.contacts.Free(i) && upright) {
				g.pose[i] = Mul(grasp::Swing(frame.up, { 0, 0, 1 }), rot[i]);
				g.weight[i] = legs * 0.36f;
			}
		}
		std::array<float, 20> weights{};
		for (int i = 1; i < 21; ++i) {
			weights[i - 1] = g.weight[i] * (i >= 13 ? 1.0f : 0.55f);
		}
		SetIncomingPose(a, centre, g.pose);
		dl.nm_agent_set_joint_pose_weights(a.agent, weights.data(), 20, 12.5f);
		if (dl.nm_agent_step(a.agent, a.world, dt) < 0 || dl.nm_agent_get_joint_accels(a.agent, a.acc.data(), 21) != 21) {
			return false;
		}
		// PLANCK consumes a pose. Integrate a short prediction of Delirium's balance correction
		// for the free legs, limiting each correction independently of the headset frame rate.
		for (int i = 1; i <= 6; ++i) {
			if (g.weight[i] <= 0) {
				continue;
			}
			const auto* acc = a.acc.data() + i * 3;
			if (!std::isfinite(acc[0] + acc[1] + acc[2])) {
				return false;
			}
			const V3 v = grasp::Limit(Scl({ acc[0], acc[1], acc[2] }, 0.0012f), 0.09f);
			const float s = std::sqrt(1.0f - grasp::Dot(v, v));
			g.pose[i] = Mul({ v.x, v.y, v.z, s }, g.pose[i]);
		}
		g.ready = true;
		return true;
	}

	void Engine::DriveGrip(Active& a, RE::Actor* actor, RE::hkbRagdollDriver* driver, float delta, void* output)
	{
		const auto& g = a.grasp;
		if (!g.ready || !driver || !driver->ragdoll || !Same3D(a, actor) || a.dfDismembered.load() || a.severed || actor->IsDead()) {
			return;
		}
		// Stop even between two physics substeps if a hand has joined, moved or let go.
		if (g.recovering ? vrmods::HiggsHolds(actor) : vrmods::Contacts(a.formId).revision != g.contacts.revision) {
			return;
		}
		if (!actor->IsInRagdollState()) {
			InjectPlanckPose(a, actor, driver, static_cast<RE::hkbGeneratorOutput*>(output));
			return;
		}
		const float dt = std::clamp(delta, 0.0f, 0.033f);
		// A real tug put this actor in Havok. Apply bounded angular corrections to free
		// dynamic bodies only. Do not calibrate, reweight, keyframe or translate any body.
		for (int i = 1; i < 21; ++i) {
			if (g.weight[i] <= 0 || !g.contacts.Free(i) || !rig_[i].write) {
				continue;
			}
			auto* obj = CollisionBody(a.ref[i]);
			if (!obj || !obj->referencedObject) {
				continue;
			}
			for (auto* body : driver->ragdoll->rigidBodies) {
				if (!body || body != obj->referencedObject.get() || !body->world) {
					continue;
				}
				auto& motion = body->motion;
				const auto* inv = reinterpret_cast<const float*>(&motion.inertiaAndMassInv);
				auto* w = reinterpret_cast<float*>(&motion.angularVelocity);
				const auto* acc = a.acc.data() + i * 3;
				if (!(inv[3] > 0) || !std::isfinite(acc[0] + acc[1] + acc[2] + w[0] + w[1] + w[2])) {
					continue;
				}
				const Q wanted = Mul(g.pose[i], rig_[i].offset);
				const Q error = Mul(wanted, Conj(FromMat(a.ref[i]->world.rotate)));
				const V3 turn = Scl({ error.x, error.y, error.z }, error.w < 0 ? -1.0f : 1.0f);
				const V3 muscle = grasp::Limit({ acc[0], acc[1], acc[2] }, 120.0f);
				const V3 current{ w[0], w[1], w[2] };
				const V3 target = grasp::Limit(Add(Scl(turn, 19.0f), Scl(muscle, 0.027f)), i >= 13 ? 7.5f : 4.5f);
				const V3 change = Scl(grasp::Limit(Sub(target, current), 6.0f), g.weight[i] * (1.0f - std::exp(-17.0f * dt)));
				if (std::isfinite(change.x + change.y + change.z)) {
					w[0] += change.x;
					w[1] += change.y;
					w[2] += change.z;
				}
				break;
			}
		}
	}
}
