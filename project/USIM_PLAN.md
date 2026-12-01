# usim: a universal GPU particle–grid solver for TDA362 and the ETH portfolio

This file holds the context and plan for continuing this project in a new chat. Written 1 Dec 2026.

---

## 1. Who and why

- **Student:** Shaunak Jotawar, first-year MSc High-Performance Computer Systems (MPHPC) at Chalmers.
  - Background: 2 years of ML/data engineering (Microshare), a hobby portfolio in Vulkan, OpenGL, D3D11 and CUDA, and a first-author ACT 2025 paper.
  - Current courses: Computer Graphics (TDA362), High-Performance Parallel Programming (DAT400), Computer Architecture (DAT105), Sustainable Computing (DAT278, energy and DVFS).
- **The course task:** implement the TDA362 particle-system project. The skeleton is in this folder.
- **The bigger goal:** reuse the same simulation core as a research-style portfolio project for:
  - the **ETH Zurich Student Summer Research Fellowship (SSRF)**, deadline **16 Dec 2026**;
  - **CERN openlab 2027**, deadline 21 Jan 2027.
- **Research alignment:** the user wants a solver that matches ETH's *recent* research rather than SPH, which is older ETH work. It should not be limited to smoke or fluids: it should be a "universal" solver usable here and in a separate Vulkan application.

## 2. Environment

- **OS and compiler:** Windows 11, MSVC through the course's CMake setup.
- **GPU:** NVIDIA GeForce RTX 3060 Laptop GPU, compute capability **8.6**, driver 595.97.
- **CUDA:** 13.0 (nvcc V13.0.88).
- **Course build:**
  - The top-level `tda362-code/CMakeLists.txt` sets `CMAKE_CXX_STANDARD 11` and uses bundled Windows libraries (GLEW, GLM, SDL, ImGui through `labhelper`).
  - It builds the labs, the path tracer and `project`.
- **`project/CMakeLists.txt` today:**
  ```cmake
  add_executable(${PROJECT_NAME} main.cpp fbo.cpp fbo.h heightfield.cpp heightfield.h
                 ParticleSystem.cpp ParticleSystem.h ${SHADERS})
  target_link_libraries(${PROJECT_NAME} labhelper)
  config_build_output()
  ```

## 3. Existing skeleton (`project/`)

- **`ParticleSystem.h`:**
  - `struct Particle { vec3 pos; vec3 velocity; float lifetime; float life_length; }`
  - `class ParticleSystem` with:
    - `ParticleSystem(int capacity)`, `~ParticleSystem()`;
    - `init_gpu_data()`, `release_gpu_data()`;
    - `spawn(Particle)`, `process_particles(float dt)`;
    - `submit_to_gpu(const mat4& viewMat)`;
    - private `kill(int id)`, which swaps with the last particle and pops.
  - Members: `std::vector<Particle> particles`, `int max_size`, `GLuint gl_vao`, `GLuint gl_buffer`, `std::vector<vec4> gl_data_temp_buffer`.
- **`ParticleSystem.cpp`:** all bodies are empty stubs. The constructor resizes `gl_data_temp_buffer`.
- **`main.cpp`:**
  - Loads the fighter `../scenes/space-ship.obj` with `fighterModelMatrix = translate(15 * worldUp)`.
  - `initialize()` is around line 121 and `display()` around line 234.
  - Shaders: simple, background, shading.
- **Other files:** `particle.vert` and `particle.frag`, heightfield files, SSAO files, `fbo`.

### Course tutorial requirements

Source: https://www.cse.chalmers.se/edu/course/TDA362/tutorials/particles.html

- **CPU simulation:** an update loop, then a kill loop. `kill` swaps with the last particle and calls `pop_back`.
- **Upload:** fill a `vec4` buffer with view-space xyz and normalised life (`lifetime / life_length`). Sort by z with `std::sort` (back to front), upload with `glBufferSubData`, and draw with `glDrawArrays(GL_POINTS)`.
- **Rendering:** `GL_PROGRAM_POINT_SIZE`, alpha blending, the `explosion.png` texture, and `screen_x`/`screen_y` uniforms.
- **Milestones:** sample spawn directions on a sphere, then spawn 64 particles per frame, then a fountain, then ship exhaust, then controls.
- **Grading:** demo the result to a teaching assistant and explain it. Contact: Erik Sintorn.

## 4. Why a hybrid particle–grid / MPM solver (the ETH link)

| ETH group | Recent work | How usim connects |
|---|---|---|
| Computer Graphics Lab (Gross / Solenthaler) | *The Impulse Particle-In-Cell Method*, Sancho et al., Eurographics 2024 (best-paper honourable mention); physics-based face rigs (NeuRiPhy, SCA 2025) | Impulse PIC is a PIC-family method. usim uses the same particle↔grid transfers, so it can reproduce the PIC vs FLIP vs APIC comparison of energy and vorticity loss. |
| Computational Robotics Lab (Coros) | Deformables and differentiable simulation: *Momentum-Conserving GNNs for Deformable Objects* (3DV 2026), *Neural Modes* (CVPR 2024), *ViSkin* (3DV 2025) | MLS-MPM simulates elastic, plastic, granular and snow-like materials with automatic contact, a natural basis for deformables. |
| Interactive Geometry Lab | GravoTet multigrid (SMI 2026) | A multigrid V-cycle as the pressure solver upgrade. |
| CVG / VLG (Pollefeys / Tang) | Gaussian splatting, 4D dynamic scenes | Stretch goal: MPM on Gaussian-splat particles. PhysGaussian (CVPR 2024, not ETH) shows the idea. |

**Decisions:**
- **SPH is set aside** as older ETH work.
- **XPBD unified particles** was the alternative: simpler and real-time, but further from ETH's research.
- **Smoke is one "material"**, not the whole project.

### Key references

- Fedkiw, Stam & Jensen 2001: smoke, buoyancy and vorticity confinement.
- Zhu & Bridson 2005: FLIP for fluids.
- Jiang et al. 2015: APIC.
- Stomakhin et al. 2013: MPM snow.
- Hu et al. 2018: MLS-MPM.
- Klár et al. 2016: Drucker–Prager sand.
- Sancho et al. 2024: Impulse PIC.

## 5. Architecture

```
           usim (CUDA library: no graphics code, owns device buffers)
   emit → age/compact → sort by cell → P2G → grid update → [pressure solve] → G2P → extract
                         |                                              |
       OpenGL interop (cudaGraphicsGLRegisterBuffer)     Vulkan interop (cudaImportExternalMemory)
                         |                                              |
            TDA362 project (fighter exhaust smoke)       ETH demo app (research experiments)
```

- **Particle data:** structure of arrays (SoA). Fields:
  - `pos`, `vel`;
  - `C` (APIC affine matrix), `F` (deformation gradient), `Jp` (plastic volume ratio);
  - `material`, `temperature`, `smoke` density;
  - `age` and `life`.
- **Grid:** start with a dense grid of about 128³ around the scene. Make it sparse or tiled later.
- **Front-ends:** the core library is graphics-agnostic. Each front-end supplies an "interop sink" (GL buffer or Vulkan external memory).

### Kernels (each independent and reusable)

1. **`emit`:** creates particles from emitter descriptors using an atomic counter. Replaces `spawn`.
2. **`age` + `compact`:** advances lifetimes, then removes dead particles with stream compaction (`cub::DeviceSelect`). Replaces `kill` and avoids the index problem of swap-with-last.
3. **`sort_by_cell`:** a Morton-order radix sort (cub) for memory locality.
4. **`p2g`:** transfers mass and momentum (APIC with the affine term) and scalars (temperature, smoke) to the grid. Uses shared-memory atomics per tile.
5. **`grid_update`:** gravity, buoyancy, vorticity confinement, boundary conditions, and MPM stresses for solid materials.
6. **`pressure_project`:** incompressibility for fluid and smoke only. Start with Jacobi or red-black Gauss–Seidel; upgrade later to a multigrid V-cycle.
7. **`g2p`:** a PIC/FLIP/APIC blend switch. For MPM materials, also updates `F` and applies plasticity.
8. **`extract`:** writes `vec4(view-space xyz, normalised life)` straight into the interop buffer, then sorts by depth with a cub radix sort. Replaces CPU `std::sort` and matches what `particle.vert` already expects.

### Materials (pluggable)

- `SMOKE`: incompressible, with passive temperature and density.
- `WATER`.
- `ELASTIC`: fixed-corotated.
- `SNOW`: Stomakhin 2013.
- `SAND`: Drucker–Prager, Klár 2016.

## 6. Application 1: the TDA362 project

1. **Do the CPU tutorial exactly as written** (`spawn`, `process_particles`, `kill`, `submit_to_gpu`, plus all milestones). The course demo requires it. Keep it as the fallback backend.
2. **Add a CUDA backend behind the same `ParticleSystem` API**, with an ImGui toggle between CPU and CUDA.
3. **Make the exhaust real smoke:**
   - The ship's exhaust injects hot smoke particles into a world-fixed grid.
   - Buoyancy makes the smoke rise; vorticity confinement keeps its swirls.
   - Render with the existing textured point-sprite billboards.
   - Expose thrust, buoyancy and confinement strength in ImGui.
4. **CMake changes (this target only):**
   - `enable_language(CUDA)`, or `LANGUAGES CXX CUDA`;
   - `set_target_properties(... CUDA_ARCHITECTURES 86)`;
   - `target_compile_features(... cxx_std_17)`, since the labs stay on C++11;
   - `find_package(CUDAToolkit)` and link `CUDA::cudart`.
   - Test a one-kernel build first: CUDA 13 + MSVC + CMake compatibility is a risk.
5. **Interop:**
   - `cudaGraphicsGLRegisterBuffer(gl_buffer, cudaGraphicsRegisterFlagsWriteDiscard)`.
   - Each frame: map, get the mapped pointer, run `extract`, unmap, then `glDrawArrays`.

## 7. Application 2: the ETH research demo (Vulkan)

Reuse the Vulkan–CUDA interop from the user's existing Vulkan projects and the same usim library. Run research-style experiments, not just a pretty demo.

1. **Experiment A: how much swirling motion each transfer method keeps.** This links to Impulse PIC.
   - Run Taylor–Green vortex or Kelvin–Helmholtz tests with PIC, FLIP and APIC.
   - Track kinetic energy and enstrophy over time, plus FLIP's particle noise.
   - Read the Impulse PIC paper and reproduce its baseline comparisons.
   - Stretch: implement Impulse PIC itself.
2. **Experiment B: validating MPM materials.** This links to the Coros lab.
   - Collapse a granular column and compare the runout against published experimental scaling laws.
   - Add elastic (jelly drop) and snow demos.
3. **Performance study:**
   - P2G is the bottleneck. Compare global atomics, sorting plus shared-memory reduction, and warp-level reduction.
   - Put kernels on a roofline (Nsight Compute) and report particles per second up to millions of particles.
   - Compare Jacobi against multigrid for the pressure solve.
   - Measure energy per step under DVFS, using DAT278 methods.
4. **Stretch:** MPM on a Gaussian-splat scene.

## 8. Milestones (from 1 Dec 2026)

| When | Milestone |
|---|---|
| Days 1–2 | CPU particle tutorial complete, all course milestones |
| Days 3–5 | usim core: emit, compact and extract with GL interop; GPU depth sort; CPU/CUDA toggle |
| Days 6–9 | Grid smoke: APIC transfers, buoyancy, vorticity confinement, Jacobi pressure solve; fighter exhaust as real smoke |
| Days 10–12 | Experiment A (PIC/FLIP/APIC energy and enstrophy plots) plus one profiling finding on P2G |
| Days 13–14 | README, short report, video from the OpenGL app, ETH letter; **submit by 16 Dec** |
| After 16 Dec | MPM solids and sand-collapse validation, Vulkan front-end, multigrid, energy study, Gaussian splats; aim for the CERN deadline of 21 Jan |

**Minimum for ETH:** the smoke solver plus Experiment A, shown from the OpenGL app. ETH reviewers won't care which graphics API renders it.

## 9. Risks and open questions

- **Course rules:** ask the TAs or Erik Sintorn whether a CUDA backend is allowed and whether the demo can run on the user's laptop. Keep the CPU path regardless.
- **Scope:** MPM solids before 16 Dec is too much. Defer them.
- **Toolchain:** confirm that CUDA 13.0 works with the installed MSVC version and CMake before writing anything large.
- **Bug to avoid:** in the CPU path, the kill loop must not skip the particle that is swapped into the removed index. Iterate backwards, or don't advance the index after a kill.

## 10. Next step when resuming

Scaffold the code, which was not started as of 1 Dec 2026:

- Finish the CPU `ParticleSystem` first.
- Then create a `usim/` folder with `usim.h` (a C++ API without graphics headers), `usim.cu` (the kernels) and `interop_gl.cpp`.
- Add the CUDA settings to `project/CMakeLists.txt` and test with a one-kernel smoke test.
