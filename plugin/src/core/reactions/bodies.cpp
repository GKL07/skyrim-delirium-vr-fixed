// Body meets body ([Bodies]): NPCs' ragdoll bodies are in Skyrim's Havok world while they stand (body/world.cpp), so a
// thrown or falling body stops against them, and a body that comes at a standing NPC hard enough is a blow on her:
// she reacts in Delirium like to any other blow. The body that does it is one Skyrim has ragdolled, or one Delirium
// has on its feet (its Havok bodies follow Delirium's pose, body/drive.cpp). The one on its feet is stopped by the
// others' bodies inside Delirium's own physics: they go into her step as capsules (Others), each frame, from where
// Skyrim's world has them. Two NPCs Delirium has on their feet each meet the other's bodies that way.
#include "shared.h"

#include "body/world.h"

namespace delirium
{
	namespace
	{
		constexpr float kTouch = 0.32f;  // m between two bodies' centres: touching (a thrown body's stopped at 0.27-0.29)
		constexpr float kNear = 250.0f;  // game units between the two actors: worth looking at their bodies
		// a standing NPC's bodies are in Skyrim's world only while someone Delirium has is this near (a body thrown at
		// 15 m/s is still two looks away), and until this long after: everyone else is exactly as Skyrim has them
		constexpr float kReach = 1000.0f;  // game units
		constexpr auto  kCalm = std::chrono::seconds(3);
		constexpr float kMostOverlap = 0.05f;  // m another's capsule may be inside one of her parts: deeper, it is thinned
		                                       // (seen: a capsule 0.3 m inside her threw her arm out at 9 m/s)

		V3 Pt(const float* p) { return { p[0], p[1], p[2] }; }
		float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

		// between segments p1-q1 and p2-q2
		float SegDist(const V3& p1, const V3& q1, const V3& p2, const V3& q2)
		{
			const V3    d1 = Sub(q1, p1), d2 = Sub(q2, p2), r = Sub(p1, p2);
			const float a = Dot(d1, d1), e = Dot(d2, d2), f = Dot(d2, r);
			float       s = 0.0f, t = 0.0f;
			if (a > 1e-9f && e > 1e-9f) {
				const float b = Dot(d1, d2), c = Dot(d1, r), den = a * e - b * b;
				s = den > 1e-9f ? std::clamp((b * f - c * e) / den, 0.0f, 1.0f) : 0.0f;
				t = (b * s + f) / e;
				if (t < 0.0f) {
					t = 0.0f;
					s = std::clamp(-c / a, 0.0f, 1.0f);
				} else if (t > 1.0f) {
					t = 1.0f;
					s = std::clamp((b - c) / a, 0.0f, 1.0f);
				}
			} else if (a > 1e-9f) {
				s = std::clamp(-Dot(d1, r) / a, 0.0f, 1.0f);
			} else if (e > 1e-9f) {
				t = std::clamp(f / e, 0.0f, 1.0f);
			}
			const V3 d = Sub(Add(p1, Scl(d1, s)), Add(p2, Scl(d2, t)));
			return std::sqrt(Dot(d, d));
		}

		// on her feet in Skyrim's eyes: her bodies belong in the world, and a body can strike her
		bool Stands(RE::Actor* a)
		{
			return !a->IsPlayerRef() && !a->IsDead() && !a->IsDisabled() && a->Get3D(false) && !a->IsInRagdollState() &&
			       a->AsActorState()->GetKnockState() == RE::KNOCK_STATE_ENUM::kNormal;
		}

		// standing OR getting up: eligible to be knocked back by an incoming body strike
		bool CanBeStruck(RE::Actor* a)
		{
			if (a->IsPlayerRef() || a->IsDead() || a->IsDisabled() || !a->Get3D(false)) {
				return false;
			}
			using K = RE::KNOCK_STATE_ENUM;
			const auto ks = a->AsActorState()->GetKnockState();
			if (ks == K::kNormal) {
				return !a->IsInRagdollState();
			}
			return ks == K::kGetUp || ks == K::kQueued;
		}

		// Live body position in game units: for a ragdolled or HIGGS-carried actor, GetPosition() often lags meters
		// behind the Havok bodies until Skyrim syncs the actor ref, so prefer the live pelvis bone when available.
		RE::NiPoint3 BodyPos(RE::Actor* a_actor)
		{
			if (a_actor->IsInRagdollState()) {
				if (auto* root = a_actor->Get3D(false)) {
					if (auto* pelvis = root->GetObjectByName("NPC Pelvis [Pelv]")) {
						const auto& p = pelvis->world.translate;
						if (std::isfinite(p.x + p.y + p.z)) {
							return p;
						}
					}
				}
			}
			return a_actor->GetPosition();
		}
	}

	bool Engine::Upright(RE::Actor* a_actor)
	{
		auto act = FindActive(a_actor);
		if (!act) {
			return false;
		}
		std::scoped_lock al(act->mtx);
		return !act->released && !act->knockQueued && (!act->ragdolled || act->pinned);
	}

	bool Engine::Busy(const RE::NiPoint3& a_at, float a_within)
	{
		if (g_count.load(std::memory_order_relaxed) == 0) {
			return false;
		}
		std::shared_lock rl(activeMapLock_);
		for (const auto& [id, a] : activeById_) {
			const auto p = a->actor.get();
			if (p && p->GetPosition().GetDistance(a_at) <= a_within) {
				return true;
			}
		}
		return false;
	}

	void Engine::Others(RE::Actor* a_actor, bool a_upright)
	{
		auto act = FindActive(a_actor);
		if (!act) {
			return;
		}
		// 11 floats each (nm_agent_set_others): the ends, radius, velocity, and 1: gives way like a body (the overlap is
		// shared; anyone on their feet), 0: solid (Skyrim's ragdoll carries it, a corpse). Skyrim's world first, outside
		// act->mtx (their graphs' locks)
		std::vector<float> caps;
		if (a_upright && bodies_) {
			const auto put = [&](const world::Capsule& c, float a_body) {
				caps.insert(caps.end(), { c.a.x, c.a.y, c.a.z, c.b.x, c.b.y, c.b.z, c.radius, c.vel.x, c.vel.y, c.vel.z, a_body });
			};
			const auto myPos = BodyPos(a_actor);
			for (const auto& h : world::Added()) {
				const auto t = h.get();
				if (!t || t.get() == a_actor || !t->Get3D(false) || t->IsDisabled() || BodyPos(t.get()).GetDistance(myPos) > kNear) {
					continue;
				}
				const float body = (t->IsDead() || t->IsInRagdollState()) && !DeadOnFeet(t.get()) ? 0.0f : 1.0f;
				for (const auto& c : world::Proxy(t.get())) {
					put(c, body);
				}
			}
			// the player: Skyrim moves them and nothing of hers can, so solid (1 standing pillar, or bone proxy if down/seated)
			if (auto* pc = RE::PlayerCharacter::GetSingleton();
				pc && pc->Get3D(false) && !pc->IsOnMount() && pc->GetPosition().GetDistance(myPos) <= kNear) {
				for (const auto& c : world::Proxy(pc)) {
					put(c, 0.0f);
				}
			}
		}
		std::scoped_lock al(act->mtx);
		if (act->released) {
			return;
		}
		auto& a = *act;
		if (a.knockQueued || (a.ragdolled && !a.pinned)) {
			caps.clear();  // she went down since
		}
		// into her physics frame (metres from her origin), and none deeper than kMostOverlap inside her as she is now
		std::array<float, 21 * 11> mine{};
		const int                  parts = caps.empty() ? 0 : std::min(dl.nm_agent_get_capsules(a.agent, mine.data(), 21), 21);
		for (std::size_t k = 0; k + 10 < caps.size(); k += 11) {
			float* o = caps.data() + k;
			for (int i = 0; i < 2; ++i) {
				o[i * 3] -= a.origin.x * kUnit;
				o[i * 3 + 1] -= a.origin.y * kUnit;
				o[i * 3 + 2] -= a.origin.z * kUnit;
			}
			float deep = 0.0f;
			for (int i = 0; i < parts; ++i) {
				const float* m = mine.data() + i * 11;
				deep = std::max(deep, m[6] + o[6] - SegDist(Pt(m), Pt(m + 3), Pt(o), Pt(o + 3)));
			}
			if (deep > kMostOverlap) {
				o[6] = std::max(0.02f, o[6] - (deep - kMostOverlap));
			}
		}
		const int n = static_cast<int>(caps.size() / 11);
		if (n != a.others) {
			logger::info("{:08X}: {} bodies of others near her in her physics (were {})", a_actor->GetFormID(), n, a.others);
		}
		if (n > 0 || a.others > 0) {
			dl.nm_agent_set_others(a.agent, caps.data(), n);
		}
		a.others = n;
	}

	void Engine::Meet(RE::Actor* a_actor)
	{
		const bool upright = !a_actor->IsPlayerRef() && Upright(a_actor);
		if (vrMeetOthers_ && g_count.load(std::memory_order_relaxed) != 0) {
			Others(a_actor, upright);
		}
		if (!bodies_) {
			// switched off: everything back as Skyrim had it, once
			if (world::Changed() && !leaving_.exchange(true)) {
				g_tasks->AddTask([]() {
					world::Leave();
					Engine::Get().leaving_ = false;
				});
			}
			return;
		}
		if (!ready_ || a_actor->IsPlayerRef()) {
			return;
		}
		const bool down = a_actor->IsInRagdollState() && !upright;  // dead on her feet: Skyrim's ragdoll, but Delirium has her up
		if ((down || upright) && vrMeetStrikes_) {
			// Run Strikes() for upright active NPCs, Delirium-active ragdolls, and HIGGS-held NPCs; for any other
			// ragdoll (living or dead), do a lock-free pelvis displacement check so resting bodies lying on the ground
			// cost zero animation-graph locks while thrown/Telekinesis/sliding bodies still strike every frame.
			bool checkStrikes = upright || (FindActive(a_actor) != nullptr) || vrmods::HiggsHolds(a_actor);
			if (!checkStrikes && down) {
				if (auto* root = a_actor->Get3D(false)) {
					if (auto* pelvis = root->GetObjectByName("NPC Pelvis [Pelv]")) {
						const auto dp = (pelvis->world.translate - pelvis->previousWorld.translate) * kUnit;
						checkStrikes = std::isfinite(dp.x + dp.y + dp.z) && dp.SqrLength() > 0.000225f;
					}
				}
			}
			if (checkStrikes) {
				Strikes(a_actor, down);
			}
		}
		if (!vrMeetWorld_) {
			return;
		}
		// On VR with PLANCK, PLANCK already owns adding/removing nearby NPC ragdolls in Skyrim's Havok world.
		// Calling AddRagdollToWorld/RemoveRagdollFromWorld here races with PLANCK's active ragdoll table and crashes.
		// Instead, enable biped/deadbip collision filter bits once and passively track any actor whose ragdoll bodies
		// are already in the world (standing OR ragdolled) so Others() and Strikes() have full NPC-on-NPC awareness.
		if (vrmods::Planck()) {
			static std::atomic<bool> s_collideQueued{ false };
			if (!world::FilterApplied() && !s_collideQueued.exchange(true)) {
				g_tasks->AddTask([]() {
					if (Engine::Get().bodies_) {
						world::Collide();
					}
					s_collideQueued.store(false, std::memory_order_release);
				});
			}
			{
				const auto       now = std::chrono::steady_clock::now();
				std::scoped_lock l(meetLock_);
				auto&            last = lookedAt_[a_actor->GetFormID()];
				if (now - last < std::chrono::milliseconds(500)) {
					return;
				}
				last = now;
				if (lookedAt_.size() > 256) {
					std::erase_if(lookedAt_, [&](const auto& p) { return now - p.second > std::chrono::seconds(10); });
				}
			}
			if (a_actor->IsDisabled() || !a_actor->Get3D(false)) {
				world::Untrack(a_actor);
				return;
			}
			if (world::HasBodiesInWorld(a_actor)) {
				world::Track(a_actor);
			} else {
				world::Untrack(a_actor);
			}
			return;
		}
		if (down || !Stands(a_actor)) {
			return;
		}
		// her bodies are looked at twice a second, each NPC on her own clock
		{
			const auto       now = std::chrono::steady_clock::now();
			std::scoped_lock l(meetLock_);
			auto&            last = lookedAt_[a_actor->GetFormID()];
			if (now - last < std::chrono::milliseconds(500)) {
				return;
			}
			last = now;
			if (lookedAt_.size() > 256) {
				std::erase_if(lookedAt_, [&](const auto& p) { return now - p.second > std::chrono::seconds(10); });
			}
		}
		const bool in = !world::Bodies(a_actor).at.empty();
		const bool busy = Busy(a_actor->GetPosition(), kReach);  // herself too, when Delirium has her
		bool       calm = false;
		{
			const auto       now = std::chrono::steady_clock::now();
			std::scoped_lock l(meetLock_);
			if (busy) {
				busyAt_[a_actor->GetFormID()] = now;
			} else if (const auto it = busyAt_.find(a_actor->GetFormID()); it == busyAt_.end() || now - it->second > kCalm) {
				calm = true;
				busyAt_.erase(a_actor->GetFormID());
			}
		}
		if (in) {
			// nobody of Delirium's near her any more: the bodies we put in go out again, and she is Skyrim's alone
			if (calm && world::IsAdded(a_actor->CreateRefHandle())) {
				g_tasks->AddTask([h = a_actor->CreateRefHandle()]() {
					if (const auto a = h.get(); a && Stands(a.get()) && !Engine::Get().Upright(a.get())) {
						world::Remove(a.get());
					}
				});
			}
			return;
		}
		auto* race = a_actor->GetRace();
		if (!busy || !race || !(race->HasKeywordString("ActorTypeNPC") || Creature(a_actor)) || a_actor->IsOnMount()) {
			return;
		}
		// she stands near a Delirium body with her own bodies out of the world: in they go
		g_tasks->AddTask([h = a_actor->CreateRefHandle()]() {
			if (const auto a = h.get(); a && Engine::Get().bodies_ && Stands(a.get())) {
				world::Collide();
				world::Add(a.get());
			}
		});
	}

	void Engine::Strikes(RE::Actor* a_body, bool a_down)
	{
		const auto    bodyPos = BodyPos(a_body);
		const float   least = a_down ? bodySpeed_ : stumbleSpeed_;
		world::Sample mine;
		bool          sampled = false;
		for (const auto& h : world::Added()) {
			const auto t = h.get();
			if (!t || t.get() == a_body || !CanBeStruck(t.get()) || t->GetPosition().GetDistance(bodyPos) > kNear) {
				continue;
			}
			if (!a_down && Upright(t.get())) {
				continue;  // both on their feet in Delirium: their bodies meet in its physics (Others), no blow on top
			}
			if (!sampled) {
				mine = world::Bodies(a_body);
				sampled = true;
			}
			if (mine.at.empty()) {
				return;
			}
			// Sample standing target t lock-free via Standing(t) instead of world::Bodies(t), which would acquire
			// another actor's BSAnimationGraphManager::updateLock BSSpinLock on an animation worker thread (AB-BA deadlock).
			// Use exact closest point on the standing capsule axis [st.a, st.b] so adult torsos have no vertical blind spots.
			const auto         st = world::Standing(t.get());
			const RE::NiPoint3 ab = st.b - st.a;
			const float        ab2 = ab.SqrLength();
			const float        touch = kTouch + st.radius;
			float              best = 0.0f;
			RE::NiPoint3       at, vel;
			for (std::size_t i = 0; i < mine.at.size(); ++i) {
				const float        u = ab2 > 1e-6f ? std::clamp((mine.at[i] - st.a).Dot(ab) / ab2, 0.0f, 1.0f) : 0.0f;
				const RE::NiPoint3 tp = st.a + ab * u;
				auto               gap = tp - mine.at[i];
				const float        d = gap.Length();
				if (d > touch || d < 1e-4f) {
					continue;
				}
				gap /= d;
				// the body has to come at her: her own walk into one that lies still is not a strike
				if (mine.vel[i].Dot(gap) < 0.5f * least) {
					continue;
				}
				const auto rel = mine.vel[i] - st.vel;
				if (const float s = rel.Length(); rel.Dot(gap) > 0.0f && s > best) {
					best = s;
					at = (mine.at[i] + tp) * 0.5f;
					vel = rel;
				}
			}
			if (best < least) {
				continue;
			}
			{
				const auto       now = std::chrono::steady_clock::now();
				std::scoped_lock l(meetLock_);
				auto&            last = struckAt_[t->GetFormID()];
				if (now - last < std::chrono::duration<float>(bodyRepeat_)) {
					continue;
				}
				last = now;
				if (struckAt_.size() > 256) {
					std::erase_if(struckAt_, [&](const auto& p) { return now - p.second > std::chrono::seconds(10); });
				}
			}
			logger::info("{:08X}'s body ({}) strikes {:08X} at {:.1f} m/s", a_body->GetFormID(), a_down ? "ragdolled" : "on her feet", t->GetFormID(), best);
			g_tasks->AddTask([th = h, bh = a_body->CreateRefHandle(), at, vel]() {
				const auto target = th.get();
				const auto by = bh.get();
				if (!target) {
					return;
				}
				Engine::Get().BodyHit(target.get(), by.get(), at / kUnit, vel);
			});
		}
	}

	void Engine::BodyHit(RE::Actor* a_target, RE::Actor* a_by, const RE::NiPoint3& a_at, const RE::NiPoint3& a_vel)
	{
		if (!ready_ || !Eligible(a_target, "body", true) || !CanBeStruck(a_target)) {
			return;
		}
		const float speed = a_vel.Length();
		if (speed < 0.1f) {
			return;
		}
		// Flatten excessive downward velocity (common when dropping/throwing bodies from above via Telekinesis or HIGGS):
		// a pure -Z push just drives the target's feet into the floor instead of knocking their center of mass off balance.
		V3 dir{ a_vel.x / speed, a_vel.y / speed, a_vel.z / speed };
		if (dir.z < -0.25f) {
			float hx = dir.x, hy = dir.y;
			float hlen = std::sqrt(hx * hx + hy * hy);
			if (hlen < 0.25f && a_by && a_by != a_target) {
				const auto sep = a_target->GetPosition() - BodyPos(a_by);
				const float sl = std::sqrt(sep.x * sep.x + sep.y * sep.y);
				if (sl > 1e-2f) {
					hx = sep.x / sl;
					hy = sep.y / sl;
					hlen = 1.0f;
				}
			}
			dir.z = -0.10f;
			if (hlen > 1e-3f) {
				dir.x = hx;
				dir.y = hy;
			}
			const float dl = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
			if (dl > 1e-3f) {
				dir = { dir.x / dl, dir.y / dl, dir.z / dl };
			}
		}
		Blow b;
		b.what = "body";
		b.by = a_by && a_by != a_target ? RE::ActorPtr(a_by) : RE::ActorPtr{};
		b.at = a_at;
		b.exact = true;
		b.dir = dir;
		if (speed >= 9.5f) {
			// High-speed thrown body (Telekinesis / HIGGS throw / shout): bowl the target clean off their feet.
			const float fl = std::sqrt(dir.x * dir.x + dir.y * dir.y);
			const float flyV = std::clamp(speed * 0.30f, 2.8f, 6.0f);
			if (fl > 1e-3f) {
				b.fly = { dir.x / fl * flyV, dir.y / fl * flyV, 0.25f * flyV };
			}
			b.type = kBlowStagger;
			b.stagger = true;
			b.knocks = true;
			b.interrupt = true;
			b.push = std::min(bodyPush_ * 1.6f * speed, std::max(bodyMaxPush_, 240.0f));
			b.oomph = std::clamp((speed - 6.0f) / 10.0f, 0.5f, 1.0f);
		} else if (speed >= 5.5f) {
			// Hard body slam: heavy stagger/shot reaction that reels them back and frequently topples them.
			b.type = kBlowStagger;
			b.stagger = true;
			b.interrupt = true;
			b.push = std::min(bodyPush_ * 1.4f * speed, std::max(bodyMaxPush_, 220.0f));
			b.oomph = std::clamp((speed - 4.5f) / 6.0f, 0.25f, 0.85f);
		} else {
			// Light/medium bump or telekinesis nudge: natural stumble without instant 0.25s hybridLight snap-back.
			b.type = kBlowBump;
			b.push = std::min(bodyPush_ * speed, bodyMaxPush_);
			b.interrupt = speed >= 3.0f || b.push >= hybridInterruptPush_;
		}
		b.note = fmt::format("{:08X}'s body at {:.1f} m/s", a_by ? a_by->GetFormID() : 0, speed);
		React(a_target, b);
	}
}
