// Skyrim VR's physics mods: HIGGS (grabbing) and PLANCK (physical melee, active ragdolls). The host fetches their mod
// APIs (SKSE messages) at kPostPostLoad and hands the pointers to the core; both are null outside VR or without the mod.
// Only the calls Delirium needs are declared; the slot order follows each mod's public interface header
// (adamhynek/higgs include/higgsinterface001.h, adamhynek/activeragdoll include/planckinterface001.h).
#pragma once

#include "reactions/grip.h"
#include "reactions/grasp.h"

namespace delirium::vrmods
{
	void ResetHands();
	void Set(void* a_higgs, void* a_planck);  // any thread, once per core load
	[[nodiscard]] bool Higgs();
	[[nodiscard]] bool Planck();

	// Only contacts confirmed for this actor are eligible for held reactions.
	[[nodiscard]] bool Tracked(RE::FormID a_id);
	[[nodiscard]] grasp::Contacts Contacts(RE::FormID a_id);
	[[nodiscard]] bool HiggsHolds(const RE::Actor* a_actor);
	// instant event notifications from HIGGS AddGrabbedCallback / AddDroppedCallback (forwarded by host)
	void OnHiggsGrab(bool a_isLeft, RE::TESObjectREFR* a_refr);
	void OnHiggsDrop(bool a_isLeft, RE::TESObjectREFR* a_refr);
	// she was in a HIGGS hand less than a_seconds ago: HIGGS/PLANCK are still putting her bodies back (taking her then
	// blew Delirium's body up: limbs at 500 m/s, the head 40 m up)
	[[nodiscard]] bool HiggsHeldRecently(const RE::Actor* a_actor, float a_seconds, bool a_allowThrow = false);
	// Only living ragdoll takeover may shorten the delay, after two stable samples following a final drop.
	[[nodiscard]] bool SampleThrow(const RE::Actor* a_actor, const grip::Motion& a_motion, float a_minimum);
	void LogHiggs();  // what each HIGGS hand holds (debug command "higgs")
}
