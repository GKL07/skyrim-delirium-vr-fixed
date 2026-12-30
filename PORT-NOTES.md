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
- HIGGS (`GetGrabbedObject`): Delirium leaves held bodies to the VR grab. After a drop it waits 0.6 s unless Beta 2 detects a stable throw.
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
- `NiSkinInstance::lock` doesn't exist on VR: poses are published without it (possible one-frame tear, none seen).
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

With HIGGS and PLANCK loaded, `[Ragdoll] bGrabToLift=1` and `bTakeOver=1` let the first confirmed grip request a zero-force knockdown on an eligible standing adult NPC. A second hand shares that grip. HIGGS still sets the constraint, weight, reach and release velocity. Set `bGrabToLift=0` to keep your existing tug mod in charge of pickup while retaining the new airborne reactions. This build leaves other mods' configuration files alone.

- On the last release, Delirium restores cached inertia. It can react after 120 ms and two consistent samples of a moving body. Keyframed bodies, isolated limb motion and unstable velocities retain the usual delay. Catching the NPC cancels the handoff.
- Throws inherited from Havok use speed in all three axes. The `fly.knock` and `fly.knock.far` rules control their opening poses. A short arc predicts a wall or floor impact and directs bracing toward it. A wall brace can be followed by a floor brace. The inherited velocity is applied only once.
- A living NPC needs to slow down near a surface or settle after a descent before the ground reaction begins. An eight-second fallback covers missing geometry. Faster descents can extend the reaction within the existing `[Down]` settings. Skyrim still handles fall damage.

Run `tools/check-response.sh` for the standalone checks. In a VR test save, try one-handed pickup without pulling, both hands on the same limb, swapping hands, release and immediate catch, a gentle set-down, a wall throw, and a vertical drop. Check that a grabbed NPC stays with the hand and gets up normally after release. Repeat with pickup disabled and the usual tug mod enabled.

### Bookmarked experiment — NPC reaching for the player's wrist

For a neck or upper-chest grip, identify the held node through a compatible HIGGS API and aim the nearest free hand toward the tracked wrist. Start with a reach limited by arm length and joint range. Blend out on release, loss of tracking, incapacitation or a second grip. Verify that HIGGS and PLANCK can accept this pose without opposing forces before considering a physical clasp. Beta 2 does not drive the NPC's hands during a hold.
