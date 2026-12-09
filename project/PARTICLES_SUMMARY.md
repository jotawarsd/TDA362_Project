# Particle System Tutorial: Summary

Source: <https://www.cse.chalmers.se/edu/course/TDA362/tutorials/particles.html>

## Goal

Build a CPU-side particle system and use it to draw an engine-exhaust trail behind a space ship you can fly with the keyboard.

Starting files already in this folder:

- `ParticleSystem.h`: the header, already declared.
- `ParticleSystem.cpp`: the functions are empty.
- `particle.vert` and `particle.frag`: finished shaders.
- `../scenes/textures/explosion.png`: the particle texture.

## What happens each frame

1. **Spawn** new particles.
2. **Process**: update the living particles, then remove the dead ones.
3. **Submit**: copy the particles into a GPU buffer in view space, sort them, upload them and draw them as points.

Each particle is stored as a `Particle` (`pos`, `velocity`, `lifetime`, `life_length`). The GPU gets one `vec4` per particle:

- `xyz` is the view-space position.
- `w` is its age as a fraction of its lifespan (`lifetime / life_length`), from 0 (just spawned) to 1 (about to die).

## Steps, in order

1. **`init_gpu_data()`**
   - Create a VAO and a buffer with `glBufferData(..., nullptr, ...)` sized for 100,000 `vec4`s.
   - Set up one vertex attribute: the `vec4` at location 0.
   - Don't upload anything yet.

2. **`submit_to_gpu(viewMat)`**
   - Fill `gl_data_temp_buffer` with view-space position and age for each particle.
   - Sort the active range by `.z` (depth) with `std::sort`, so transparent particles blend correctly.
   - Upload only the active ones with `glBufferSubData`. The size is `sizeof(vec4) * num_active`. Use `data.data()` rather than `&data[0]`, which crashes on an empty vector.
   - Draw with `glDrawArrays(GL_POINTS, 0, num_active)`.

3. **Milestone 1: sphere test**
   - Generate points on a sphere with `labhelper::uniform_randf`.
   - Pick θ in [0, 2π) and u in [-1, 1], then use `(sqrt(1-u²)·cos θ, u, sqrt(1-u²)·sin θ)` and scale by 10.
   - Draw them green with a simple shader that only applies the projection, not the particle shaders.

4. **`spawn` / `kill`**
   - `spawn` adds the particle only if `particles.size() < max_size`.
   - `kill` swaps the dead particle with the last one (`std::swap`) and calls `pop_back()`.
   - Each is about 2–4 lines.

5. **`process_particles(dt)`**
   - Use two loops: first update every particle (`pos += velocity * dt`, `lifetime += dt`), then remove the ones where `lifetime > life_length`.
   - It needs two loops because swap-and-pop reorders the array.
   - Gravity or drag is optional.

6. **Use the system in `main.cpp`**
   - Create a global `ParticleSystem particle_system(100000);` and call `particle_system.init_gpu_data();` in `initialize()`.
   - Spawn 64 particles per frame at the origin, each with a velocity taken from the sphere formula, `lifetime = 0` and `life_length = 5`.
   - **Fountain:** limit u to `labhelper::uniform_randf(0.95f, 1.f)` to get a vertical cone.
   - **Sideways cone:** use `vec3(u, sqrt(1-u*u)*cosf(theta), sqrt(1-u*u)*sinf(theta))` so the cone points along x.

7. **Attach it to the ship**
   - Transform spawn positions by the fighter's model matrix and offset them to the exhaust. Use `ImGui::DragFloat3` to tune the offset live.
   - Add keyboard controls like the car in lab3, using glm `rotate()` and `translate()`. Note the ship's forward direction is +X.
   - Spawn particles when the ship moves, and rotate their direction with the ship.

8. **Make it look good**
   - Switch to `particle.vert` and `particle.frag`.
   - Before drawing, call `glEnable(GL_PROGRAM_POINT_SIZE)`, `glEnable(GL_BLEND)` and `glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)`. Turn both off after drawing.
   - Bind `explosion.png` to texture unit 0.
   - Set the `screen_x` and `screen_y` uniforms to the window width and height as floats with `labhelper::setUniformSlow`. The shaders use them to scale point size.

## Optional extras

- Several particle systems, for example one per engine or per ship, each with its own emit point and direction.
- Different kinds of particles whose fading and growth are controlled by parameters instead of being hard-coded for exhaust.

## How it's checked

There's no file to hand in. You show the program running to a lab assistant and explain how it works.

## Note on this repo

`ParticleSystem.h` also declares `release_gpu_data()`, which the tutorial doesn't mention. It should free the VAO and buffer while the OpenGL context still exists, and calling it twice should be safe.
