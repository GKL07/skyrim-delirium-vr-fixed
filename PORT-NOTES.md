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
- HIGGS controls the gripped body. Beta 3 can drive free limbs while held. Normal ragdoll takeover waits 0.6 s after a drop unless a stable throw is detected.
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

Beta 2 introduced automatic knockdown on the first grip. Beta 3 removes that experiment and keeps the release and flight changes.

- On the last release, Delirium restores cached inertia. It can react after 120 ms and two consistent samples of a moving body. Keyframed bodies, isolated limb motion and unstable velocities retain the usual delay. Catching the NPC cancels the handoff.
- Throws inherited from Havok use speed in all three axes. The `fly.knock` and `fly.knock.far` rules control their opening poses. A short arc predicts a wall or floor impact and directs bracing toward it. A wall brace can be followed by a floor brace. The inherited velocity is applied only once.
- A living NPC needs to slow down near a surface or settle after a descent before the ground reaction begins. An eight-second fallback covers missing geometry. Faster descents can extend the reaction within the existing `[Down]` settings. Skyrim still handles fall damage.

## A-EH Beta 3 — held reactions and supported release

Keep both `[Ragdoll] bTakeOver=1` and `bGripReactions=1` enabled. Install HIGGS and PLANCK. The held reaction requires the HIGGS rigid-body interface (build 1060000 or later) and a mapped adult humanoid skeleton. A missing grip target, another player grip still being identified, or an unsupported character leaves the physical hold to the VR mods. Set `bGripReactions=0` to disable these reactions while retaining the throw and fall changes.

- The first grab never requests a knockdown. A main-thread task records the held part, then Delirium follows the live pose in FOLLOW mode. It leaves the root, the grabbed limb and the player's hand constraint alone. Upright actors send selected pose rotations through PLANCK. After another mod ragdolls the actor, Delirium applies limited angular corrections to free bodies.
- Free hands reach toward the held area. A neck, head or high chest contact near the neck gives each hand a separate target on its side of the collar. HIGGS retains full control of either arm you are holding. These are reaching poses without finger locks or a second physical constraint.
- Each leg checks the floor at its current foot and at a potential step under the moving center of mass. The character can extend a leg within roughly 24 cm of normal reach. A projected step over a ledge cannot establish support by itself.
- A gentle release requires a slow, upright character with a foot near walkable ground for at least 45 ms. The arms lower and support fades over 0.7 s for a standing NPC. An already ragdolled NPC gets up to 3 s of support, yielding when Skyrim starts its get-up. Losing support, moving fast or tipping over ends the attempt. Skyrim and PLANCK still decide the outcome of a true knockdown.

### What to try in VR

On a test save, grip a standing adult NPC without tugging, then tug using your usual mod. Compare a shoulder grip with a neck grip. Hold one arm as well and check that only the free hand reaches. Lower the feet onto solid ground and pause briefly before releasing. Repeat over a ledge and with a fast throw. Check for normal get-up, no hand snapping and no displacement of the controller. In `SkyrimDeliriumCore.log`, look for `rig part`, `following HIGGS grip` and `supported set-down`.

Run `tools/check-response.sh` for offline checks of both hands on the bundled character, two-hand exclusions, foot reach, set-down timing, release speeds and the SDK's FOLLOW muscle outputs at 45, 60, 90 and 120 Hz. These tests cannot verify HIGGS contact mapping or the in-game Havok solver.

### Bookmarked experiments

- **Automatic pickup without a tug.** Beta 2 knocked down NPCs on any grip. The option and its knockdown code are removed. An old `bGrabToLift=1` override has no effect. A future version could distinguish deliberate lifting from ordinary contact.
- **Physical wrist clasp.** The NPC now reaches to the held area. A physical link to the player's wrist remains deferred until release, tracking loss and simultaneous grabs can be tested in VR.
