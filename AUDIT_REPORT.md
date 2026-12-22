# RTT Engine — Code Audit Report

**Date:** 2026-12-14  
**Scope:** first-party engine code in `animationSystem/`, `boneSystem/`, `cameraSystem/`, `components/`, `demo/`, `ecs/`, `editor/`, `geospatial/`, `lighting/`, `memory/`, `meshSystem/`, `modelSystem/`, `motionMatching/`, `physicsSystem/`, `playerSystem/`, `renderer/`, `rhi/`, `shaderSystem/`, `world/`, `utils/`, `src/`, `tests/`  
**Out of scope:** `external/`, `FidelityFX-SDK-FSR3/`, `tflite_venv/`, generated build files, third-party libraries

**Status:** NOT GREEN. The build succeeds, but the full test suite has 9 failures and AddressSanitizer found 2 memory-safety defects (both in test code). No source files were changed by this audit.

---

## 1. Executive summary

| Item | Result |
|------|--------|
| Debug build | Passes, no build errors |
| ASan build | Passes, 8 first-party compiler warnings |
| ImGui stack audit | Passes (`0` issues) |
| Full test suite | **878 tests / 140 suites, 869 passed, 9 failed** |
| ASan test runs | **2 memory defects found** |
| ASan headless engine run (300 frames) | Clean |
| Known unresolved engine crash | Motion-matching KD-tree SIGSEGV is still documented as open |

### Highest-priority findings

1. **Configuration data loss (High).** `engine_config.json` ships with an empty `world_objects` array and only 2 NPCs. Three tests fail because of this. The editor can save the empty state back to disk.
2. **Stack-buffer-overflow in `AnimationFSMTest` (High).** An ODR collision between two different `CharacterInput` structs makes the test write past a 20-byte stack object. Confirmed by ASan.
3. **Heap-use-after-free in `FootIKTest` (High).** A reference to a vector element is held across `emplace_back()`, which reallocates the vector. Confirmed by ASan.
4. **OpenGL shadow shaders use GLSL 4.2 syntax with `#version 330` (Medium).** `layout(std140, binding=...)` is rejected by Mesa. The RHI parity test fails and GL shadows cannot compile.
5. **Documented motion-matching crash is still open (Medium/High).** `MotionKDTree::BuildWithSAHRecursive` has unchecked index access and the existing investigation report says the ~60 s crash persists.

---

## 2. Method and commands

Builds and tests were run from the repository root:

```bash
make -j4
./bin/test_runner --gtest_print_time=0
make clean
make MODE=asan -j4
ASAN_OPTIONS='detect_leaks=0:abort_on_error=1:halt_on_error=1' ./bin/test_runner --gtest_filter=...
ASAN_OPTIONS='detect_leaks=0:abort_on_error=1:halt_on_error=1' ./bin/engine --skip-tests --headless --frames 300
python3 tools/imgui_stack_audit.py
```

Static checks used `grep` over first-party sources. `cppcheck`, `clang-tidy` and `scan-build` are not installed on this machine, so those checks were not run.

---

## 3. Build results

### Debug build

```bash
make -j4
# EXIT=0
```

The build completes and links `bin/test_runner` and `bin/engine`. No build errors.

### ASan build

```bash
make clean
make MODE=asan -j4
# EXIT=0
```

The ASan build also completes. The build log contains 24 warnings; 8 are in first-party code and the rest are inside `FidelityFX-SDK-FSR3/.../vk_mem_alloc.h`.

First-party warnings:

| File | Warning |
|------|---------|
| `animationSystem/Animator.cpp:437` | `dominantLayerIdx` set but not used |
| `animationSystem/Animator.cpp:2097` | `prevFootLocalPos` set but not used |
| `animationSystem/Animator.cpp:2101` | `modelValid` unused |
| `animationSystem/Animator.cpp:26` | `decomposeMatrix` defined but not used |
| `animationSystem/Animator.cpp:35` | `composeMatrix` defined but not used |
| `animationSystem/Animator.cpp:46` | `BlendTRS` defined but not used |
| `animationSystem/HybridAnimGraph.cpp:529` | `targetSlot` set but not used |
| `shaderSystem/terrain_splat.cpp:18` | `g_sparseTerrain` defined but not used |

These are not functional bugs, but they hide dead code and reduce warning value.

### ImGui stack audit

```bash
python3 tools/imgui_stack_audit.py
# ImGui stack audit: 0 issue(s)
```

No unbalanced `PushID` / `Begin` / `PushStyleColor` pairs were found.

---

## 4. Test suite results

The full suite reports **878 tests from 140 test suites**: 869 passed, 9 failed, 4 disabled.

> `README.md` says “712 tests / 99 suites”. That count is stale.

| # | Failing test | Likely cause | Severity |
|---|--------------|--------------|----------|
| 1 | `CharacterPhysics.StaticSurfaceHeight_TopOfBoulder_ReturnsBoulderTop` | `PhysicsWorld::getStaticSurfaceHeightAt` returns the flat-floor height (`0`) when no static body covers the point; the test expects `-inf`. Behavior changed, test not updated. | Low (test/contract mismatch) |
| 2 | `EditorApplication.WorldUpdateUsesOriginWhenCharacterNotLoaded` | `worldUpdateCameraPos()` ignores `playLoaded` and always returns `playCam.position`; the test expects `(0,0,0)` when no character is loaded. | Low (behavior/test mismatch) |
| 3 | `EditorApplication.FollowCameraStaysBehindDuringTurnaround` | Camera ends up in front of the bot (`cam.position.z - bot.position.z` is negative). | Medium (camera behavior or test assumption) |
| 4 | `EditorApplication.FollowCameraTracksCorneringPath` | Same camera-side issue on corners. | Medium |
| 5 | `ConfigTest.ShipFileNpcSectionIntact` | Shipped `engine_config.json` has 2 NPCs; test expects 3 (`Guard`, `Scientist`, `Girl`). `assets/Girl.fbx` exists. | High (config regression) |
| 6 | `RHI.GLAndVulkanRenderIdenticalPomScene` | GL POM center pixel differs from Vulkan; GL log also shows shadow shader compile errors. | Medium |
| 7 | `HingeConstraint.PivotCoincidenceUnderGravity` | 5-DOF hinge solver does not keep the pivot coincident within `1e-4`; angular velocity also drifts. | Medium (physics solver) |
| 8 | `WorldImporterTerrainTest.EngineConfigFiresForAllSections` | Shipped `engine_config.json` has `"world_objects": []`; test expects at least 2 entries. | High (config regression) |
| 9 | `WorldObjectPhysics.WorldManager_InitializesWorldWithPhysicsBodies` | Same empty `world_objects`: no static bodies are registered, so the character is not blocked. | High (config regression) |

Because `make run` runs the full suite as a self-check, it will refuse to boot while these 9 tests fail. Use `--skip-tests` only to bypass the gate temporarily.

---

## 5. Confirmed memory-safety defects (AddressSanitizer)

### 5.1 Stack-buffer-overflow — `AnimationFSMTest` (High)

**Where:** `tests/test_animation_fsm.cpp:68` and `animationSystem/AnimationStateMachine.h:67`

**ASan report:**

```text
ERROR: AddressSanitizer: stack-buffer-overflow
WRITE of size 4
#0 CharacterInput::CharacterInput()
#1 AnimationFSMTest::SetUp() tests/test_animation_fsm.cpp:133
```

**Cause:** two different classes named `::CharacterInput` exist:

- the test-local struct with 7 members (20 bytes),
- the engine struct with an extra `int motionContext` member (24 bytes).

Both implicit constructors have the same mangled name. The linker keeps one definition, so the engine constructor writes `motionContext` 4 bytes past the end of the test’s 20-byte stack object. This is an ODR violation between the test translation unit and the engine headers.

**Suggested fix:** rename the test struct to `TestCharacterInput`, or put it in an anonymous namespace. Also check for other common test type names (`AnimationState`, `MockAnimation`) that could collide.

### 5.2 Heap-use-after-free — `FootIKTest` (High)

**Where:** `tests/test_foot_ik.cpp:87-99`

**ASan report:**

```text
ERROR: AddressSanitizer: heap-use-after-free
READ of size 8
#0 std::vector<AssimpNodeData>::emplace_back()
#1 FootIKTest::BuildSkeleton() tests/test_foot_ik.cpp:99
freed by: std::vector<AssimpNodeData>::_M_realloc_insert()
#6 FootIKTest::BuildSkeleton() tests/test_foot_ik.cpp:93
```

**Cause:**

```cpp
auto& lf = skeleton->rootNode.children.emplace_back(); // line 87
auto& rf = skeleton->rootNode.children.emplace_back(); // line 93 may reallocate
auto& lt = lf.children.emplace_back();                 // line 99: lf is dangling
```

`lf` is a reference into `children`. The second `emplace_back()` can reallocate the vector and invalidate `lf`. The later `lf.children.emplace_back()` then writes through freed memory.

**Suggested fix:** reserve capacity first, then take references:

```cpp
skeleton->rootNode.children.reserve(2);
```

or store indices and re-access `children[index]` after each insertion.

---

## 6. Configuration data loss (High)

### Observed state

`engine_config.json` currently contains:

- `"npcs"`: 2 entries (`Guard`, `Scientist`) — test expects 3 (`Guard`, `Scientist`, `Girl`)
- `"world_objects": []` — tests expect at least 2 entries
- `config/world_objects.json` still contains 4 valid prop entries

This single file state causes 3 of the 9 test failures.

### Why it is risky

1. `loadWorldObjects()` in `editor/config.cpp:198` calls `woc.entries.clear()` whenever `"world_objects"` is an array, including an empty array. An empty array therefore wipes the in-memory list.
2. `saveConfig()` in `editor/config.cpp:310` rebuilds the JSON from known members. If `entries` is empty at save time, it writes `"world_objects": []` back to disk. The same applies to NPCs.
3. `saveConfig()` also drops any JSON keys it does not explicitly serialize. A future config section can be silently lost on the next editor save.
4. The save is a direct overwrite of the live config file. There is no temporary file, backup, or write-then-rename step.

### Suggested fixes

- Restore `world_objects` from `config/world_objects.json` and re-add the `Girl` NPC entry.
- Do not clear a list on an empty array unless an explicit “reset” path is used.
- Save to a temporary file and rename over the original.
- Keep a `.bak` copy or a schema version field.
- Add a test that saves a full config, reloads it, and compares every section.

---

## 7. OpenGL shader version mismatch (Medium)

**Where:** `rhi/RHIGL.cpp`

- `pbrFsShadowSrc` starts with `#version 330 core` and uses
  `layout(std140, binding=0) uniform CameraUBO ...` (line 1761).
- `glShadowVsSrc` starts with `#version 330 core` and uses
  `layout(std140, binding=2) uniform ShadowUBO ...` (line 1856).

The `binding` layout qualifier for uniform blocks requires GLSL 4.20 or later. Mesa rejects it at `#version 330`, which produces:

```text
[RHI-GL] scene FS failed: 0:8(16): error: unrecognized layout identifier `binding'
[RHI-GL] scene VS failed: 0:4(16): error: unrecognized layout identifier `binding'
```

Consequences:

- The GL shadow-PBR and shadow-depth programs fail to compile.
- `RHI.GLAndVulkanRenderIdenticalPomScene` fails.
- Shadow rendering on the OpenGL backend is unavailable on this Mesa driver.

**Suggested fix:** change those two shaders to `#version 430 core`, or remove the `binding` qualifiers and bind the uniform blocks with `glUniformBlockBinding()` (the code already does this for `ShadowUBO` on the PBR program). If the version is raised, re-check the affected GL tests.

---

## 8. Known unresolved crash — motion-matching KD-tree (Medium/High)

`ANIMATION_CRASH_INVESTIGATION.txt` documents a persisting SIGSEGV after about 60 seconds in:

- `MotionKDTree::BuildWithSAHRecursive()`
- `MotionKDTree::FindBestSplit()`

The report states that the four earlier audit bugs (BJ, BK, BL, BM) are fixed, but the crash remains. The current source still has risky access patterns:

- `motionMatching/MotionKDTree.cpp:350` indexes `poseData[idx]` without checking that `idx` is in range.
- `motionMatching/MotionKDTree.cpp:331` converts a float bin position to `int` without a NaN check.
- `BuildWithSAHRecursive()` relies on depth and empty-child guards, but the input indices are not validated.

Recommended next step: add assertions or runtime checks for `idx >= 0 && idx < poseData.size()` at every `poseData[...]` access, reject NaN/infinite feature values, and reproduce under ASan with the clip that triggers the crash.

---

## 9. Static risk review

### 9.1 Bounds checks that disappear in release builds

Several core containers use `assert()` for index checks. `NDEBUG` removes these in release builds, allowing out-of-bounds access or unsigned underflow.

Example: `ecs/Archetype.h:255`

```cpp
assert(index < m_size && "Index out of bounds");
size_t lastIndex = m_size - 1;
```

If `m_size == 0`, release builds compute `SIZE_MAX` and then index out of bounds. Use a runtime guard and return early, or use `std::vector::at()` where the cost is acceptable.

Search for similar `assert(...index...)` / `.size() - 1` patterns before shipping a release build.

### 9.2 Manual memory management

The first-party tree contains many raw `new` / `delete` and `malloc` / `free` sites. This is not automatically a bug, but it increases the risk of leaks, double frees and use-after-free. The ASan test runs were clean for the selected ECS, memory, geo, UI and render groups, but the full suite did not complete under ASan because of long-running motion-matching tests.

### 9.3 Geo HTTP server

`geospatial/GeoHTTPServer.h` binds to `127.0.0.1`, which limits exposure. Still:

- `Content-Length` is parsed with `std::strtol` and not validated against a maximum, so a client can request a very large body.
- `SendResponse()` ignores partial `send()` results.
- Header parsing is case-sensitive (`Content-Length:`).

These are low-risk for a localhost tool, but add a body-size cap and handle partial sends before exposing the server more widely.

### 9.4 Configuration save drops unknown keys

As noted in section 6, `saveConfig()` reconstructs the JSON from known members. Any key added by a future feature, or by hand, is lost on the next save. Add a schema version and preserve unknown members, or serialize only the changed section.

### 9.5 Documentation drift

`README.md` claims “712 tests / 99 suites”. The current suite has 878 tests from 140 suites. `make run` will not boot while the 9 failures remain. Keep the badge and the quick-start text in sync with the actual suite.

---

## 10. Prioritized recommendations

### P0 — fix before calling the suite green

1. Repair the two ASan defects:
   - rename or namespace the test `CharacterInput` in `tests/test_animation_fsm.cpp`;
   - reserve `children` or avoid dangling references in `tests/test_foot_ik.cpp`.
2. Restore `engine_config.json`:
   - re-add the `Girl` NPC;
   - restore `world_objects` from `config/world_objects.json`;
   - add a round-trip test for `saveConfig()`.

### P1 — fix before shipping OpenGL shadows / parity

3. Raise `pbrFsShadowSrc` and `glShadowVsSrc` to `#version 430 core`, or remove `binding` and bind blocks explicitly.
4. Re-run `make test-rhi` and inspect the POM parity failure after the shader fix.

### P2 — investigate correctness

5. Reproduce and fix the KD-tree crash with ASan and input validation.
6. Revisit the hinge solver test (`HingeConstraint.PivotCoincidenceUnderGravity`); decide whether the test tolerance or the solver is wrong.
7. Decide the intended contract for `getStaticSurfaceHeightAt()` and `worldUpdateCameraPos()`, then update either the code or the tests.

### P3 — hardening

8. Replace assert-only bounds checks with release-safe guards in core containers.
9. Make config saves atomic and backward-compatible.
10. Add a body-size limit to the geo HTTP server.
11. Update `README.md` test counts and the “make run” description.

---

## 11. Limitations of this audit

- The full test suite was run in a debug build. A separate ASan build was run on selected groups (physics, memory, character, camera, ECS, geo, UI, renderer, animation) and on the headless engine. The full ASan suite did not finish because the motion-matching tests are very slow and two tests abort the process.
- `cppcheck`, `clang-tidy`, `scan-build` and Valgrind were not run; only GCC warnings and AddressSanitizer were available.
- The Vulkan backend was exercised through the RHI tests but not on a separate physical GPU.
- The report lists what was observed. It does not claim that unobserved paths are bug-free.
