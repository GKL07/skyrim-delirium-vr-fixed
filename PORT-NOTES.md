# Skyrim VR port notes

Based on upstream commit 95304ca (= Nexus 2.1.1). Built against alandtse CommonLibSSE-NG v11.0.0 as a **VR-only**
DLL, so CommonLib compiles VR's class layouts and vtable order.

Build: `plugin/build-vr.cmd vr` (VS 2022 Build Tools, vcpkg). `DELIRIUM_RUNTIMES` in CMake = `flat` | `vr` | `all`.
Output: `plugin/build/vr-Release`. `delirium_physics.dll` and the data files are unchanged from the 2.1.1 release.

## VR 1.4.15 addresses (RVAs)

| SE id / what | VR | how found |
|---|---|---|
| 40436 animation job, +0x74 -> UpdateAnimationInternal | 0x7087B0 (+0x74 -> 0x2B5840) | Character vtable 0x7D -> callers |
| 62933 bone copy | 0xB3C260 | post-physics caller's +0x287 call |
| 62627 graph update +0x7BF | no inlined copy on VR: sites 0xB26D00+0xAD, 0xB2A9E0+0x110, 0xB27670+0x2F | callers of the bone copy |
| 62622 post-physics +0x287 | 0xB26750+0x287 | same function as PLANCK's postPhysics site |
| 62621 +0x25B -> hkbRagdollDriver::driveToPose | 0xB26450+0x25B (-> 0xA25B60) | PLANCK driveToPoseHookLoc |
| 35565 frame sync | 0x5BAB10 +0x611 | FSMP (hdtSMP64) VR offset |
| 38859 / 36681 get-up check | 0x686D80+0x3E4 -> 0x600DF0 | PLANCK Actor_IsRagdollMovingSlowEnoughToGetUp |
| 36415 Actor::GetBumped | 0x5E4B70 | PLANCK |
| 37633 hit, 36700 stagger | VR Address Library CSV | |
| Character KillImpl / UpdateActor3DPosition | slots 0x110 / 0x121 (SE 0x10E / 0x11F) | disassembly, PLANCK |
| Projectile AddImpact | slot 0xBE (SE 0xBD) | CommonLibVR |

All checked against a decrypted copy of the 1.4.15 exe with capstone, and every patched vtable checked by RTTI.

## VR-specific changes

- Hooks chain after other mods' hooks at the same call (PLANCK patches driveToPose and the get-up check first).
- HIGGS controls the gripped body. Beta 4 pauses all held reactions. Normal ragdoll takeover waits 0.6 s after a drop unless a stable throw is detected.
- HIGGS saves a body's inertia on grab and writes it back on drop. If Delirium had scaled it, HIGGS wrote the scaled
  value back and every grab compounded it until the physics exploded. Delirium now keeps each body's original
  inertia and mass from first sight and restores them after a HIGGS drop.
- Safety net: if Delirium's simulated body blows up (head >15 m from origin, or bodies steered >150 m/s), it lets go
  and Skyrim's ragdoll takes over.
- PLANCK's hand shove starts a stagger straight on the animation graph (`staggerStart`), not through the stagger
  function: VR hooks Character's `NotifyAnimationGraph` (holder vtable slot 1) and plays it as a Delirium stagger.
- No Delirium death on essential / protected NPCs (Skyrim doesn't let them die; e.g. training dummies).
- Collision-filter restore only clears Delirium's own bits (keeps HIGGS/PLANCK changes).
- Present hook skipped on VR (the swap chain is the desktop mirror; it crashed with Community Shaders' Streamline proxy).
- VR leaves skin transforms bound to Skyrim's live skeleton. The separate skin pose is limited to the flat runtime.
- The flat floor is kept when the collision patch is re-gathered with 0 triangles (bodies fell through; also upstream).

## Open issues

- `Meet()` world part (`[VRDebug] iCoreMeetWorld`, standing NPCs' ragdoll bodies joining Delirium's world) crashes
  Skyrim VR ~1 s after save load with PLANCK active. Off by default on VR; cause not found.
- AI aims at the actor's logical position while Delirium drives the body (upstream design).
- No SKSE Menu Framework on VR: settings are ini only.

## Debugging

`[VRDebug]` ini section: each hook can be switched off with key=0 (host: iLoadCore, iAnimationHook, iPoseHook,
iRagdollHook, iGetUpHook, iHitHook, iStaggerHook, iBumpHook, iKillHook, iFrameSyncHook, iGraphStaggerHook; core:
iCoreAfterAnimation, iCoreProjectiles, iCoreNoKillMoves, iCoreMeet, iCoreMeetOthers, iCoreMeetStrikes, iCoreMeetWorld,
iCoreTakeOver, iCoreFall).

Live commands: write lines to `Documents\My Games\Skyrim VR\SKSE\SkyrimDelirium.cmd` (`near`, `push <id> [N s]`,
`fus <id> [force]`, `higgs`, `status`, `release`, `reload`). Logs: `SkyrimDelirium.log`, `SkyrimDeliriumCore.log`.

## A-EH physics beta

Install the complete MO2 archive in its own mod slot and disable the previous Delirium package. Keep the host, core and physics DLLs together. This build uses the physics SDK's capsule query and indexed impulses. Existing INI keys still work.

- A standing hit divides one impulse between local recoil, optional head and pelvis motion, and whole-body movement. A strike to a hand has less leverage than before. Hits to the legs no longer trigger a separate head impulse.
- Bumps use relative approach speed with limited sideways drag. Compare a straight sprint into an NPC with running past a shoulder.
- An estimate of where the moving center of mass will land relative to the feet changes how much each leg yields. Animation recovery starts from the current pose weights. Compare light hits during an attack with a heavy hit from the side, then repeat at low stamina.

For the offline comparison, build the Linux SDK with `cargo build --release --locked -p delirium-sdk` in GKL07/delirium-physics (skyrim branch, tested at 8c20a68). From this repository run `DELIRIUM_DIR=/path/to/delirium-physics tools/check-response.sh`. The check needs a C++23 compiler and the SDK shared library. It exercises impulse and stance calculations and compares peak hit-part speeds over the first 100 ms of matched, upright balance trials. It does not run Skyrim's animation graph or Havok. In VR, also check PLANCK melee, HIGGS grab/release, stairs and get-up interruptions on a test save.

## A-EH Beta 2 — pickups, throws and falls

Beta 2 introduced automatic knockdown on the first grip. Beta 3 removes that experiment and keeps the release and flight changes.

- On the last release, Delirium restores cached inertia. It can react after 120 ms and two consistent samples of a moving body. Keyframed bodies, isolated limb motion and unstable velocities retain the usual delay. Catching the NPC cancels the handoff.
- Throws inherited from Havok use speed in all three axes. The `fly.knock` and `fly.knock.far` rules control their opening poses. A short arc predicts a wall or floor impact and directs bracing toward it. A wall brace can be followed by a floor brace. The inherited velocity is applied only once.
- A living NPC needs to slow down near a surface or settle after a descent before the ground reaction begins. An eight-second fallback covers missing geometry. Faster descents can extend the reaction within the existing `[Down]` settings. Skyrim still handles fall damage.

## A-EH Beta 4 — horse impacts and VR ragdoll handoff

- Capture horizontal velocities and contact direction during Skyrim's big bump event. Resolve a rider to the mount. A horse or other mount moving at least 6 m/s must travel toward the NPC at 2.5 m/s or more, with at least 3.5 m/s of relative closing speed. Approaching a stationary mount or running alongside one cannot trigger a charge.
- A solid hit gives a low forward velocity change, capped at 6.2 m/s horizontally and 1.15 m/s upward. An off-center chest impulse turns the torso toward the direction of impact. The existing flight and landing systems handle bracing and recovery. No extra damage is applied. `[Bump] fPush` scales the response around 50. `[Reactions] fly.horse` sets the opening behavior.
- The former VR ledge transition stopped feeding PLANCK, then drew a separate skin pose until landing. Rigid equipment could stay on the original skeleton. In Beta 4 the VR renderer never redirects skin transforms. PLANCK supplies upright poses at any distance where the active ragdoll is available. Otherwise an upright reaction may be skipped.
- Both falling from a ledge and stumbling over one request Skyrim's ragdoll at the start of the fall. A launch hands off its per-part velocities once. An inherited throw uses the velocities Skyrim already has. The native pose remains visible through calibration, pinned deaths and recovery. If the driver or linked bodies change, Delirium stops driving them. A missing handoff times out after 0.75 s.

### What to try in VR

1. Ride a normal horse or Arvak into a standing NPC at a walk, at a gallop head-on and then past each shoulder. Compare a normal sprint on foot. Check for one reaction per contact. A hard mounted hit logs `horse charge` with the mount and closing speeds. No big bump event means the feature cannot trigger.
2. Strike an armed guard near a drop, then try a throw and a death on the feet. Watch the sword, shield, bow and quiver through the descent, landing and get-up. Equipment still attached to the actor should follow the same skeleton. Look for `requested Skyrim ragdoll (zero force)` before landing and no `shown: ... poses drawn` entries from VR.
3. Grab and release an NPC, then repeat with a tug. Check that your grab mods decide when they go down. Compare a slow release with throwing them. Catch a falling NPC again to check that queued movement yields to HIGGS.

Run `tools/check-response.sh` with the SDK described above. The check exercises the rig at 45, 60, 90 and 120 Hz, the VR pose selection logic, changed or removed bodies, two-hand release timing and standing impacts. Skyrim's hooks, Havok and headset rendering still need in-game testing.

### Bookmarked experiments

- [Beta 3 held reactions and assisted set-downs](https://github.com/GKL07/skyrim-delirium-vr-fixed/tree/v2.1.1-vr1.3-beta3-a-eh/plugin/src/core/reactions) could make feet feel stuck. The code and tests remain in that tag. Revisit reaching with both hands, footing and a physical wrist clasp only after testing free movement during a hold.
- Beta 2's automatic pickup could cause immediate ragdoll on ordinary grips. Neither `bGrabToLift` nor `bGripReactions` is read in Beta 4.
