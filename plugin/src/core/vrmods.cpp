#include "shared.h"

#include "vrmods.h"

namespace delirium::vrmods
{
	namespace
	{
		// IHiggsInterface001, through GetGrabbedRigidBody (virtual order must match HIGGS's header exactly)
		struct IHiggs001
		{
			virtual unsigned int         GetBuildNumber() = 0;
			virtual void                 AddPulledCallback(void*) = 0;
			virtual void                 AddGrabbedCallback(void*) = 0;
			virtual void                 AddDroppedCallback(void*) = 0;
			virtual void                 AddStashedCallback(void*) = 0;
			virtual void                 AddConsumedCallback(void*) = 0;
			virtual void                 AddCollisionCallback(void*) = 0;
			virtual void                 GrabObject(RE::TESObjectREFR*, bool) = 0;
			virtual RE::TESObjectREFR*   GetGrabbedObject(bool a_isLeft) = 0;
			virtual bool IsHandInGrabbableState(bool) = 0;
			virtual void DisableHand(bool) = 0;
			virtual void EnableHand(bool) = 0;
			virtual bool IsDisabled(bool) = 0;
			virtual void DisableWeaponCollision(bool) = 0;
			virtual void EnableWeaponCollision(bool) = 0;
			virtual bool IsWeaponCollisionDisabled(bool) = 0;
			virtual bool IsTwoHanding() = 0;
			virtual void AddStartTwoHandingCallback(void*) = 0;
			virtual void AddStopTwoHandingCallback(void*) = 0;
			virtual bool CanGrabObject(bool) = 0;
			virtual void AddCollisionFilterComparisonCallback(void*) = 0;
			virtual void AddPrePhysicsStepCallback(void*) = 0;
			virtual std::uint64_t GetHiggsLayerBitfield() = 0;
			virtual void SetHiggsLayerBitfield(std::uint64_t) = 0;
			virtual RE::NiObject* GetHandRigidBody(bool) = 0;
			virtual RE::NiObject* GetWeaponRigidBody(bool) = 0;
			virtual RE::NiObject* GetGrabbedRigidBody(bool) = 0;
		};
		// IPlanckInterface001, up to GetBuildNumber (only used to log that PLANCK is there)
		struct IPlanck001
		{
			virtual unsigned int GetBuildNumber() = 0;
		};

		using Clock = std::chrono::steady_clock;
		struct Held
		{
			Clock::time_point at;
			grip::Hold hold;
			grasp::Contacts contacts;
			std::uint64_t stamp[2]{};
		};
		std::mutex g_heldLock;
		std::unordered_map<RE::FormID, Held> g_heldAt;
		std::uint64_t g_ticket{};
		std::atomic<RE::FormID> g_heldHand[2]{};
		std::atomic<IHiggs001*> g_higgs{ nullptr };
		std::atomic<IPlanck001*> g_planck{ nullptr };

		// Caller holds g_heldLock. No raw actor pointers survive a callback.
		Held& Touch(RE::FormID id)
		{
			const auto now = Clock::now();
			if (g_heldAt.size() > 64) {
				std::erase_if(g_heldAt, [&](const auto& p) { return !p.second.hold.hands && now - p.second.at > std::chrono::seconds(10); });
			}
			auto& entry = g_heldAt[id];
			entry.at = now;
			return entry;
		}

		bool LiveGrip(const RE::Actor* actor)
		{
			auto* h = g_higgs.load();
			return h && (h->GetGrabbedObject(true) == actor || h->GetGrabbedObject(false) == actor);
		}
	}

	void ResetHands()
	{
		std::scoped_lock l(g_heldLock);
		g_heldHand[0] = 0;
		g_heldHand[1] = 0;
		g_heldAt.clear();
	}

	void Set(void* a_higgs, void* a_planck)
	{
		auto* h = static_cast<IHiggs001*>(a_higgs);
		auto* p = static_cast<IPlanck001*>(a_planck);
		g_higgs = h;
		g_planck = p;
		// Do NOT call h->GetGrabbedObject() here: vrmods::Set runs at kPostPostLoad, before HIGGS
		// allocates g_leftHand/g_rightHand at kDataLoaded (calling it here dereferences nullptr and
		// crashes before the main menu).
		ResetHands();
		logger::info("VR mods: HIGGS {}, PLANCK {}", h ? std::format("build {}", h->GetBuildNumber()) : "not found",
			p ? std::format("build {}", p->GetBuildNumber()) : "not found");
	}

	bool Higgs() { return g_higgs.load(std::memory_order_relaxed) != nullptr; }
	bool Planck() { return g_planck.load(std::memory_order_relaxed) != nullptr; }

	bool Tracked(RE::FormID a_id)
	{
		return g_heldHand[0].load() == a_id || g_heldHand[1].load() == a_id;
	}

	grasp::Contacts Contacts(RE::FormID a_id)
	{
		std::scoped_lock l(g_heldLock);
		auto it = g_heldAt.find(a_id);
		if (it == g_heldAt.end() || !it->second.hold.hands) {
			return {};
		}
		const auto& entry = it->second;
		for (int i = 0; i < 2; ++i) {
			if ((entry.hold.hands & (1u << i)) && entry.contacts.parts[i] < 0) {
				return {};  // second grab pending: do not drive a newly constrained limb
			}
		}
		return entry.contacts;
	}

	void OnHiggsGrab(bool a_isLeft, RE::TESObjectREFR* a_refr)
	{
		const auto idx = a_isLeft ? 0 : 1;
		auto* actor = a_refr ? a_refr->As<RE::Actor>() : nullptr;
		const auto id = actor ? actor->GetFormID() : 0;
		std::uint64_t ticket{};
		{
			std::scoped_lock l(g_heldLock);
			const auto old = g_heldHand[idx].exchange(id);
			if (old && old != id) {
				// A replacement without a drop callback does not qualify for an early handoff.
				auto& oldEntry = Touch(old);
				oldEntry.contacts.parts[idx] = -1;
				oldEntry.contacts.revision = ++g_ticket;
				auto& hold = oldEntry.hold;
				hold.Drop(1u << idx);
				hold.dropped = false;
			}
			if (!actor) {
				return;
			}
			auto& entry = Touch(id);
			ticket = ++g_ticket;
			if (entry.hold.Grab(1u << idx, ticket)) {
				entry.contacts = {};
			}
			entry.stamp[idx] = ticket;
			entry.contacts.parts[idx] = -1;
			entry.contacts.revision = ticket;
		}
		// HIGGS enters HeldBody *after* its callback. Read the selected collidable on the main
		// thread then keep only a rig index. No knockdown, physics edit or grab constraint here.
		auto* api = g_higgs.load();
		if (api && api->GetBuildNumber() >= 1060000 && g_tasks && Planck()) {
			g_tasks->AddTask([handle = actor->GetHandle(), ticket, idx]() {
				auto held = handle.get();
				auto* h = g_higgs.load();
				const bool left = idx == 0;
				if (!held || !h || h->GetGrabbedObject(left) != held.get()) {
					return;
				}
				const int part = Engine::Get().GripPart(held.get(), h->GetGrabbedRigidBody(left), h->GetHandRigidBody(left));
				std::scoped_lock l(g_heldLock);
				const auto it = g_heldAt.find(held->GetFormID());
				if (it != g_heldAt.end() && it->second.stamp[idx] == ticket && (it->second.hold.hands & (1u << idx))) {
					it->second.contacts.parts[idx] = part;
					it->second.contacts.revision = ++g_ticket;
					logger::info("higgs: {} hand holds {:08X}, rig part {}", left ? "left" : "right", held->GetFormID(), part);
				}
			});
		}
	}

	void OnHiggsDrop(bool a_isLeft, RE::TESObjectREFR* a_refr)
	{
		const auto idx = a_isLeft ? 0 : 1;
		// The dropping hand is still in HeldBody during this callback. Query only its partner.
		auto* h = g_higgs.load();
		const auto* other = h ? h->GetGrabbedObject(!a_isLeft) : nullptr;
		std::scoped_lock l(g_heldLock);
		const auto id = g_heldHand[idx].load();
		if (!id || (a_refr && a_refr->GetFormID() != id)) {
			return;
		}
		g_heldHand[idx] = 0;
		const bool otherReleased = g_heldHand[1 - idx].load() == id && h && (!other || other->GetFormID() != id);
		if (otherReleased) {
			g_heldHand[1 - idx] = 0;
		}
		auto& entry = Touch(id);
		const bool last = entry.hold.Drop(1u << idx, otherReleased);
		entry.contacts.parts[idx] = -1;
		entry.contacts.revision = ++g_ticket;
		logger::info("higgs: {} hand dropped {:08X}, final release {}", a_isLeft ? "left" : "right", id, last);
	}

	void LogHiggs()
	{
		auto* h = g_higgs.load(std::memory_order_relaxed);
		if (!h) {
			logger::info("higgs: no HIGGS API");
			return;
		}
		for (const bool left : { true, false }) {
			auto* r = h->GetGrabbedObject(left);
			logger::info("higgs: {} hand holds {}", left ? "left" : "right",
				r ? std::format("{:08X} '{}' (form type {})", r->GetFormID(), r->GetName(), static_cast<int>(r->GetFormType())) : std::string("nothing"));
		}
	}

	bool HiggsHolds(const RE::Actor* a_actor)
	{
		if (!a_actor) {
			return false;
		}
		const auto id = a_actor->GetFormID();
		const bool tracked = g_heldHand[0].load() == id || g_heldHand[1].load() == id;
		if (tracked) {
			if (LiveGrip(a_actor)) {
				return true;
			}
			// A grab callback comes before HIGGS enters HeldBody. Allow that transition,
			// then recover missing drop events conservatively without authorizing a fast throw.
			std::scoped_lock l(g_heldLock);
			auto it = g_heldAt.find(id);
			if (it != g_heldAt.end() && it->second.hold.hands) {
				if (Clock::now() - it->second.at < std::chrono::milliseconds(100)) {
					return true;
				}
				for (auto& hand : g_heldHand) {
					if (hand.load() == id) {
						hand = 0;
					}
				}
				it->second = {};
				it->second.at = Clock::now();
			}
			return false;
		}
		if (LiveGrip(a_actor)) {
			std::scoped_lock l(g_heldLock);
			auto& hold = Touch(id).hold;
			hold.ready = false;
			hold.previous = {};
			return true;
		}
		return false;
	}

	bool HiggsHeldRecently(const RE::Actor* a_actor, float a_seconds, bool a_allowThrow)
	{
		std::scoped_lock l(g_heldLock);
		const auto it = g_heldAt.find(a_actor->GetFormID());
		if (it == g_heldAt.end()) {
			return false;
		}
		const auto& entry = it->second;
		return entry.hold.hands || (!(a_allowThrow && entry.hold.ready) && Clock::now() - entry.at < std::chrono::duration<float>(a_seconds));
	}

	bool SampleThrow(const RE::Actor* a_actor, const grip::Motion& a_motion, float a_minimum)
	{
		std::scoped_lock l(g_heldLock);
		const auto it = g_heldAt.find(a_actor->GetFormID());
		if (it == g_heldAt.end()) {
			return false;
		}
		auto& entry = it->second;
		return entry.hold.Sample(std::chrono::duration<float>(Clock::now() - entry.at).count(), a_motion, a_minimum);
	}
}
