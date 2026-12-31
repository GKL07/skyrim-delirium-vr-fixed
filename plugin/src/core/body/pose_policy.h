#pragma once

namespace delirium::pose
{
	// PLANCK can briefly leave the world between a standing pose and a knockdown.
	// Ownership cannot depend on the last successful injection or on that gap.
	template <class State>
	bool Native(const State& a, bool vr, bool planck, bool inRagdoll)
	{
		return vr && (planck || a.vrExpectPlanck || a.vrPlanckDriven || a.vrPlanckLost ||
			a.knockQueued || a.ragdolled || a.pinned || a.death || a.flying || inRagdoll);
	}

	// LinkBodies records the subset with matching nodes in driver order. Check
	// addresses against the current list before dereferencing any cached body.
	template <class Links, class Bodies>
	bool StillLinked(const Links& links, const Bodies& bodies)
	{
		if (links.empty()) {
			return false;
		}
		auto next = links.begin();
		for (auto* body : bodies) {
			if (body && next->body == body) {
				if (!body->world || body->world != links.front().body->world) {
					return false;
				}
				if (++next == links.end()) {
					return true;
				}
			}
		}
		return false;
	}
}
