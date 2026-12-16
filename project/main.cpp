

#ifdef _WIN32
extern "C" _declspec(dllexport) unsigned int NvOptimusEnablement = 0x00000001;
#endif

#include <GL/glew.h>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <chrono>

#include <labhelper.h>
#include <imgui.h>
#include <imgui_impl_sdl_gl3.h>

#include <glm/glm.hpp>
#include <glm/gtx/transform.hpp>
using namespace glm;

#include <Model.h>
#include "hdr.h"
#include "fbo.h"
#include "ParticleSystem.h"
#include <stb_image.h>




using std::min;
using std::max;

///////////////////////////////////////////////////////////////////////////////
// Various globals
///////////////////////////////////////////////////////////////////////////////
SDL_Window* g_window = nullptr;
float currentTime = 0.0f;
float previousTime = 0.0f;
float deltaTime = 0.0f;
bool showUI = false;
int windowWidth, windowHeight;

// Mouse input
ivec2 g_prevMouseCoords = { -1, -1 };
bool g_isMouseDragging = false;

///////////////////////////////////////////////////////////////////////////////
// Shader programs
///////////////////////////////////////////////////////////////////////////////
GLuint shaderProgram;       // Shader for rendering the final image
GLuint simpleShaderProgram; // Shader used to draw the shadow map
GLuint backgroundProgram;

///////////////////////////////////////////////////////////////////////////////
// Environment
///////////////////////////////////////////////////////////////////////////////
float environment_multiplier = 1.2f;
GLuint environmentMap, irradianceMap, reflectionMap;
const std::string envmap_base_name = "001";

///////////////////////////////////////////////////////////////////////////////
// Light source
///////////////////////////////////////////////////////////////////////////////
vec3 lightPosition;
vec3 point_light_color = vec3(1.f, 1.f, 1.f);

float point_light_intensity_multiplier = 1000.0f;

///////////////////////////////////////////////////////////////////////////////
// Camera parameters.
///////////////////////////////////////////////////////////////////////////////
vec3 cameraPosition(-70.0f, 50.0f, 70.0f);
vec3 cameraDirection = normalize(vec3(0.0f) - cameraPosition);
float cameraSpeed = 10.f;

vec3 worldUp(0.0f, 1.0f, 0.0f);

///////////////////////////////////////////////////////////////////////////////
// Models
///////////////////////////////////////////////////////////////////////////////
labhelper::Model* fighterModel = nullptr;
labhelper::Model* landingpadModel = nullptr;

mat4 roomModelMatrix;
mat4 landingPadModelMatrix;
mat4 fighterModelMatrix;

float shipSpeed = 50;
float shipTurnSpeed = 1.5f; // radians per second
bool shipThrusting = false; // set in handleEvents() while the thrust key is held

///////////////////////////////////////////////////////////////////////////////
// Particle system
///////////////////////////////////////////////////////////////////////////////
// Capacity for the B4 stress test (1M+ live particles). Memory: about 32 MB on the CPU and 32 MB for
// the GL buffer; the CUDA backend adds about 160 MB of GPU memory.
ParticleSystem particle_system(2000000);
int particles_per_frame = 64;
float spawnMs = 0.f; // CPU time of the spawn loop in display(), shown in the GUI and the benchmark

// Shape of the cone particles are emitted in (in emitter space).
enum EmitterShape
{
	EMIT_SPHERE = 0,   // all directions
	EMIT_FOUNTAIN = 1, // narrow cone around +Y
	EMIT_SIDEWAYS = 2  // narrow cone around +X
};
int emitterShape = EMIT_SIDEWAYS;
float particleSpeed = 10.f;
float particleLifeLength = 5.f;

// Attach the emitter to the fighter. The model's nose points along -X and its main
// exhaust is at about (11.4, 4.4, 0) in model space, so the +X cone points out the back.
bool attachEmitterToShip = true;
vec3 exhaustOffset = vec3(11.5f, 4.4f, 0.0f);
// When attached, only emit while the ship is thrusting (the engine is "on").
bool emitOnlyWhileThrusting = false;

// Rendering: textured point sprites, or plain green points (milestone 1 debug view).
GLuint particleProgram;
GLuint explosionTexture = 0;
bool drawParticlesAsDebugPoints = false;

// Smoke shading
bool shadeSmoke = true;
vec3 smokeColor = vec3(0.6f);
float smokeEmission = 1.0f;


///////////////////////////////////////////////////////////////////////////////
/// Returns a random unit direction for the given emitter shape
///////////////////////////////////////////////////////////////////////////////
vec3 sampleEmitDirection(int shape)
{
	// Uniform sphere sampling: u is the coordinate along the cone axis, theta the angle around it.
	// Restricting u to [0.95, 1] gives a narrow cone instead of the full sphere.
	const float theta = labhelper::uniform_randf(0.f, 2.f * float(M_PI));
	const float u = (shape == EMIT_SPHERE) ? labhelper::uniform_randf(-1.f, 1.f)
	                                       : labhelper::uniform_randf(0.95f, 1.f);
	const float r = sqrtf(1.f - u * u);

	if(shape == EMIT_SIDEWAYS)
		return vec3(u, r * cosf(theta), r * sinf(theta)); // axis +X
	return vec3(r * cosf(theta), u, r * sinf(theta));     // axis +Y
}


void loadShaders(bool is_reload)
{
	GLuint shader = labhelper::loadShaderProgram("../project/simple.vert", "../project/simple.frag",
	                                             is_reload);
	if(shader != 0)
	{
		simpleShaderProgram = shader;
	}

	shader = labhelper::loadShaderProgram("../project/particle.vert", "../project/particle.frag", is_reload);
	if(shader != 0)
	{
		particleProgram = shader;
	}

	shader = labhelper::loadShaderProgram("../project/fullscreenQuad.vert", "../project/background.frag",
	                                      is_reload);
	if(shader != 0)
	{
		backgroundProgram = shader;
	}

	shader = labhelper::loadShaderProgram("../project/shading.vert", "../project/shading.frag", is_reload);
	if(shader != 0)
	{
		shaderProgram = shader;
	}
}



///////////////////////////////////////////////////////////////////////////////
/// This function is called once at the start of the program and never again
///////////////////////////////////////////////////////////////////////////////
void initialize()
{
	ENSURE_INITIALIZE_ONLY_ONCE();

	///////////////////////////////////////////////////////////////////////
	//		Load Shaders
	///////////////////////////////////////////////////////////////////////
	loadShaders(false);

	///////////////////////////////////////////////////////////////////////
	// Load models and set up model matrices
	///////////////////////////////////////////////////////////////////////
	fighterModel = labhelper::loadModelFromOBJ("../scenes/space-ship.obj");
	landingpadModel = labhelper::loadModelFromOBJ("../scenes/landingpad.obj");

	roomModelMatrix = mat4(1.0f);
	fighterModelMatrix = translate(15.0f * worldUp);
	landingPadModelMatrix = mat4(1.0f);

	///////////////////////////////////////////////////////////////////////
	// Load environment map
	///////////////////////////////////////////////////////////////////////
	const int roughnesses = 8;
	std::vector<std::string> filenames;
	for(int i = 0; i < roughnesses; i++)
		filenames.push_back("../scenes/envmaps/" + envmap_base_name + "_dl_" + std::to_string(i) + ".hdr");

	environmentMap = labhelper::loadHdrTexture("../scenes/envmaps/" + envmap_base_name + ".hdr");
	irradianceMap = labhelper::loadHdrTexture("../scenes/envmaps/" + envmap_base_name + "_irradiance.hdr");
	reflectionMap = labhelper::loadHdrMipmapTexture(filenames);



	glEnable(GL_DEPTH_TEST); // enable Z-buffering
	glEnable(GL_CULL_FACE);  // enables backface culling

	///////////////////////////////////////////////////////////////////////
	// Particle system
	///////////////////////////////////////////////////////////////////////
	particle_system.init_gpu_data();

	// Point-sprite texture for the particles
	int w, h, comp;
	unsigned char* image = stbi_load("../scenes/textures/explosion.png", &w, &h, &comp, STBI_rgb_alpha);
	if(image == nullptr)
	{
		fprintf(stderr, "Failed to load ../scenes/textures/explosion.png\n");
	}
	else
	{
		glGenTextures(1, &explosionTexture);
		glBindTexture(GL_TEXTURE_2D, explosionTexture);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
		stbi_image_free(image);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glGenerateMipmap(GL_TEXTURE_2D);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glBindTexture(GL_TEXTURE_2D, 0);
	}

}

void debugDrawLight(const glm::mat4& viewMatrix,
                    const glm::mat4& projectionMatrix,
                    const glm::vec3& worldSpaceLightPos)
{
	mat4 modelMatrix = glm::translate(worldSpaceLightPos);
	glUseProgram(simpleShaderProgram);
	labhelper::setUniformSlow(simpleShaderProgram, "modelViewProjectionMatrix",
	                          projectionMatrix * viewMatrix * modelMatrix);
	labhelper::setUniformSlow(simpleShaderProgram, "material_color", vec3(1, 1, 1));
	labhelper::debugDrawSphere();
}


void drawBackground(const mat4& viewMatrix, const mat4& projectionMatrix)
{
	glUseProgram(backgroundProgram);
	labhelper::setUniformSlow(backgroundProgram, "environment_multiplier", environment_multiplier);
	labhelper::setUniformSlow(backgroundProgram, "inv_PV", inverse(projectionMatrix * viewMatrix));
	labhelper::setUniformSlow(backgroundProgram, "camera_pos", cameraPosition);
	labhelper::drawFullScreenQuad();
}


///////////////////////////////////////////////////////////////////////////////
/// This function is used to draw the main objects on the scene
///////////////////////////////////////////////////////////////////////////////
void drawScene(GLuint currentShaderProgram,
               const mat4& viewMatrix,
               const mat4& projectionMatrix,
               const mat4& lightViewMatrix,
               const mat4& lightProjectionMatrix)
{
	glUseProgram(currentShaderProgram);
	// Light source
	vec4 viewSpaceLightPosition = viewMatrix * vec4(lightPosition, 1.0f);
	labhelper::setUniformSlow(currentShaderProgram, "point_light_color", point_light_color);
	labhelper::setUniformSlow(currentShaderProgram, "point_light_intensity_multiplier",
	                          point_light_intensity_multiplier);
	labhelper::setUniformSlow(currentShaderProgram, "viewSpaceLightPosition", vec3(viewSpaceLightPosition));
	labhelper::setUniformSlow(currentShaderProgram, "viewSpaceLightDir",
	                          normalize(vec3(viewMatrix * vec4(-lightPosition, 0.0f))));


	// Environment
	labhelper::setUniformSlow(currentShaderProgram, "environment_multiplier", environment_multiplier);

	// camera
	labhelper::setUniformSlow(currentShaderProgram, "viewInverse", inverse(viewMatrix));

	// landing pad
	labhelper::setUniformSlow(currentShaderProgram, "modelViewProjectionMatrix",
	                          projectionMatrix * viewMatrix * landingPadModelMatrix);
	labhelper::setUniformSlow(currentShaderProgram, "modelViewMatrix", viewMatrix * landingPadModelMatrix);
	labhelper::setUniformSlow(currentShaderProgram, "normalMatrix",
	                          inverse(transpose(viewMatrix * landingPadModelMatrix)));

	labhelper::render(landingpadModel);

	// Fighter
	labhelper::setUniformSlow(currentShaderProgram, "modelViewProjectionMatrix",
	                          projectionMatrix * viewMatrix * fighterModelMatrix);
	labhelper::setUniformSlow(currentShaderProgram, "modelViewMatrix", viewMatrix * fighterModelMatrix);
	labhelper::setUniformSlow(currentShaderProgram, "normalMatrix",
	                          inverse(transpose(viewMatrix * fighterModelMatrix)));

	labhelper::render(fighterModel);
}


///////////////////////////////////////////////////////////////////////////////
/// This function will be called once per frame, so the code to set up
/// the scene for rendering should go here
///////////////////////////////////////////////////////////////////////////////
void display(void)
{
	///////////////////////////////////////////////////////////////////////////
	// Check if window size has changed and resize buffers as needed
	///////////////////////////////////////////////////////////////////////////
	{
		int w, h;
		SDL_GetWindowSize(g_window, &w, &h);
		if(w != windowWidth || h != windowHeight)
		{
			windowWidth = w;
			windowHeight = h;
		}
	}


	///////////////////////////////////////////////////////////////////////////
	// setup matrices
	///////////////////////////////////////////////////////////////////////////
	mat4 projMatrix = perspective(radians(45.0f), float(windowWidth) / float(windowHeight), 5.0f, 2000.0f);
	mat4 viewMatrix = lookAt(cameraPosition, cameraPosition + cameraDirection, worldUp);

	vec4 lightStartPosition = vec4(40.0f, 40.0f, 0.0f, 1.0f);
	lightPosition = vec3(rotate(currentTime, worldUp) * lightStartPosition);
	mat4 lightViewMatrix = lookAt(lightPosition, vec3(0.0f), worldUp);
	mat4 lightProjMatrix = perspective(radians(45.0f), 1.0f, 25.0f, 100.0f);

	///////////////////////////////////////////////////////////////////////////
	// Bind the environment map(s) to unused texture units
	///////////////////////////////////////////////////////////////////////////
	glActiveTexture(GL_TEXTURE6);
	glBindTexture(GL_TEXTURE_2D, environmentMap);
	glActiveTexture(GL_TEXTURE7);
	glBindTexture(GL_TEXTURE_2D, irradianceMap);
	glActiveTexture(GL_TEXTURE8);
	glBindTexture(GL_TEXTURE_2D, reflectionMap);
	glActiveTexture(GL_TEXTURE0);



	///////////////////////////////////////////////////////////////////////////
	// Draw from camera
	///////////////////////////////////////////////////////////////////////////
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glViewport(0, 0, windowWidth, windowHeight);
	glClearColor(0.2f, 0.2f, 0.8f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	drawBackground(viewMatrix, projMatrix);
	drawScene(shaderProgram, viewMatrix, projMatrix, lightViewMatrix, lightProjMatrix);
	debugDrawLight(viewMatrix, projMatrix, vec3(lightPosition));

	///////////////////////////////////////////////////////////////////////////
	// Particles: spawn, simulate and draw
	///////////////////////////////////////////////////////////////////////////
	// Emitter frame: the fighter's model matrix when attached, otherwise the world origin.
	const mat4 emitterMatrix = attachEmitterToShip ? fighterModelMatrix : mat4(1.f);
	const vec3 emitterPosition = vec3(emitterMatrix * vec4(attachEmitterToShip ? exhaustOffset : vec3(0.f), 1.f));
	const mat3 emitterRotation = mat3(emitterMatrix);

	// The engine only fires while thrusting (shipThrusting is set in handleEvents()).
	const bool emitting = !attachEmitterToShip || !emitOnlyWhileThrusting || shipThrusting;
	const int spawnCount = emitting ? particles_per_frame : 0;

	const auto spawnStart = std::chrono::high_resolution_clock::now();
	if(particle_system.uses_gpu_emission())
	{
		// CUDA backend: describe the batch once; the emit kernel samples the directions on the GPU.
		ParticleEmitter emitter;
		emitter.position = emitterPosition;
		emitter.rotation = emitterRotation;
		emitter.shape = emitterShape;
		emitter.speed = particleSpeed;
		emitter.life_length = particleLifeLength;
		particle_system.emit(emitter, spawnCount);
	}
	else
	{
		for(int i = 0; i < spawnCount; i++)
		{
			Particle p;
			p.pos = emitterPosition;
			p.velocity = particleSpeed * normalize(emitterRotation * sampleEmitDirection(emitterShape));
			p.lifetime = 0.f;
			p.life_length = particleLifeLength;
			particle_system.spawn(p);
		}
	}
	spawnMs = std::chrono::duration<float, std::milli>(std::chrono::high_resolution_clock::now() - spawnStart).count();
	particle_system.process_particles(deltaTime);

	// The particle data is already in view space, so only the projection is applied.
	if(drawParticlesAsDebugPoints)
	{
		glUseProgram(simpleShaderProgram);
		labhelper::setUniformSlow(simpleShaderProgram, "modelViewProjectionMatrix", projMatrix);
		labhelper::setUniformSlow(simpleShaderProgram, "material_color", vec3(0.f, 1.f, 0.f));
		particle_system.submit_to_gpu(viewMatrix);
	}
	else
	{
		// Textured point sprites: the vertex shader sizes each point from its depth and age,
		// the fragment shader textures it with gl_PointCoord and fades it out with age.
		glUseProgram(particleProgram);
		labhelper::setUniformSlow(particleProgram, "P", projMatrix);
		labhelper::setUniformSlow(particleProgram, "screen_x", float(windowWidth));
		labhelper::setUniformSlow(particleProgram, "screen_y", float(windowHeight));

		// Smoke shading: the same light, environment and camera uniforms as drawScene() sets for the
		// ship. The environment maps are already bound to texture units 6-8 at the top of display().
		labhelper::setUniformSlow(particleProgram, "shade_smoke", GLint(shadeSmoke ? 1 : 0));
		labhelper::setUniformSlow(particleProgram, "smoke_color", smokeColor);
		labhelper::setUniformSlow(particleProgram, "smoke_emission", smokeEmission);
		labhelper::setUniformSlow(particleProgram, "point_light_color", point_light_color);
		labhelper::setUniformSlow(particleProgram, "point_light_intensity_multiplier",
		                          point_light_intensity_multiplier);
		labhelper::setUniformSlow(particleProgram, "viewSpaceLightPosition",
		                          vec3(viewMatrix * vec4(lightPosition, 1.0f)));
		labhelper::setUniformSlow(particleProgram, "environment_multiplier", environment_multiplier);
		labhelper::setUniformSlow(particleProgram, "viewInverse", inverse(viewMatrix));

		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, explosionTexture);

		glEnable(GL_PROGRAM_POINT_SIZE);
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		particle_system.submit_to_gpu(viewMatrix); // sorted back to front for correct blending
		glDisable(GL_BLEND);
		glDisable(GL_PROGRAM_POINT_SIZE);
	}
}


///////////////////////////////////////////////////////////////////////////////
/// This function is used to update the scene according to user input
///////////////////////////////////////////////////////////////////////////////
bool handleEvents(void)
{
	// Allow ImGui to capture events.
	ImGuiIO& io = ImGui::GetIO();

	// check events (keyboard among other)
	SDL_Event event;
	bool quitEvent = false;
	while(SDL_PollEvent(&event))
	{
		ImGui_ImplSdlGL3_ProcessEvent(&event);

		if(event.type == SDL_QUIT || (event.type == SDL_KEYUP && event.key.keysym.sym == SDLK_ESCAPE))
		{
			quitEvent = true;
		}
		else if(event.type == SDL_KEYUP && event.key.keysym.sym == SDLK_g)
		{
			showUI = !showUI;
		}
		else if(event.type == SDL_KEYUP && event.key.keysym.sym == SDLK_PRINTSCREEN)
		{
			labhelper::saveScreenshot();
		}
		if(event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT
		   && (!showUI || !io.WantCaptureMouse))
		{
			g_isMouseDragging = true;
			int x;
			int y;
			SDL_GetMouseState(&x, &y);
			g_prevMouseCoords.x = x;
			g_prevMouseCoords.y = y;
		}

		if(!(SDL_GetMouseState(NULL, NULL) & SDL_BUTTON(SDL_BUTTON_LEFT)))
		{
			g_isMouseDragging = false;
		}

		if(event.type == SDL_MOUSEMOTION && g_isMouseDragging && !io.WantCaptureMouse)
		{
			// More info at https://wiki.libsdl.org/SDL_MouseMotionEvent
			int delta_x = event.motion.x - g_prevMouseCoords.x;
			int delta_y = event.motion.y - g_prevMouseCoords.y;
			float rotationSpeed = 0.4f;
			mat4 yaw = rotate(rotationSpeed * deltaTime * -delta_x, worldUp);
			mat4 pitch = rotate(rotationSpeed * deltaTime * -delta_y,
			                    normalize(cross(cameraDirection, worldUp)));
			cameraDirection = vec3(pitch * yaw * vec4(cameraDirection, 0.0f));
			g_prevMouseCoords.x = event.motion.x;
			g_prevMouseCoords.y = event.motion.y;
		}
	}

	// check keyboard state (which keys are still pressed)
	const uint8_t* state = SDL_GetKeyboardState(nullptr);

	static bool was_shift_pressed = state[SDL_SCANCODE_LSHIFT];
	if(was_shift_pressed && !state[SDL_SCANCODE_LSHIFT])
	{
		cameraSpeed /= 5;
	}
	if(!was_shift_pressed && state[SDL_SCANCODE_LSHIFT])
	{
		cameraSpeed *= 5;
	}
	was_shift_pressed = state[SDL_SCANCODE_LSHIFT];


	vec3 cameraRight = cross(cameraDirection, worldUp);

	if(state[SDL_SCANCODE_W])
	{
		cameraPosition += cameraSpeed * deltaTime * cameraDirection;
	}
	if(state[SDL_SCANCODE_S])
	{
		cameraPosition -= cameraSpeed * deltaTime * cameraDirection;
	}
	if(state[SDL_SCANCODE_A])
	{
		cameraPosition -= cameraSpeed * deltaTime * cameraRight;
	}
	if(state[SDL_SCANCODE_D])
	{
		cameraPosition += cameraSpeed * deltaTime * cameraRight;
	}
	if(state[SDL_SCANCODE_Q])
	{
		cameraPosition -= cameraSpeed * deltaTime * worldUp;
	}
	if(state[SDL_SCANCODE_E])
	{
		cameraPosition += cameraSpeed * deltaTime * worldUp;
	}

	// Ship controls (arrow keys; WASD/QE move the camera). Transformations are applied in the
	// ship's own model space by right-multiplying, so "forward" and "up" follow the ship.
	// The ship model's nose points along -X.
	shipThrusting = false;
	if(state[SDL_SCANCODE_UP])
	{
		fighterModelMatrix = fighterModelMatrix * translate(vec3(-shipSpeed * deltaTime, 0.f, 0.f));
		shipThrusting = true;
	}
	if(state[SDL_SCANCODE_DOWN])
	{
		fighterModelMatrix = fighterModelMatrix * translate(vec3(shipSpeed * deltaTime, 0.f, 0.f));
	}
	if(state[SDL_SCANCODE_LEFT])
	{
		fighterModelMatrix = fighterModelMatrix * rotate(shipTurnSpeed * deltaTime, vec3(0.f, 1.f, 0.f));
	}
	if(state[SDL_SCANCODE_RIGHT])
	{
		fighterModelMatrix = fighterModelMatrix * rotate(-shipTurnSpeed * deltaTime, vec3(0.f, 1.f, 0.f));
	}
	return quitEvent;
}


///////////////////////////////////////////////////////////////////////////////
/// This function is to hold the general GUI logic
///////////////////////////////////////////////////////////////////////////////
void gui()
{
	// ----------------- Set variables --------------------------
	ImGui::Text("Application average %.3f ms/frame (%.1f FPS)", 1000.0f / ImGui::GetIO().Framerate,
	            ImGui::GetIO().Framerate);

	if(ImGui::CollapsingHeader("Particles", ImGuiTreeNodeFlags_DefaultOpen))
	{
		ImGui::RadioButton("Sphere", &emitterShape, EMIT_SPHERE);
		ImGui::SameLine();
		ImGui::RadioButton("Fountain (+Y)", &emitterShape, EMIT_FOUNTAIN);
		ImGui::SameLine();
		ImGui::RadioButton("Sideways (+X)", &emitterShape, EMIT_SIDEWAYS);
		ImGui::SliderInt("Particles per frame", &particles_per_frame, 0, 20000);
		ImGui::SliderFloat("Speed", &particleSpeed, 0.f, 50.f);
		ImGui::SliderFloat("Life length (s)", &particleLifeLength, 0.1f, 10.f);
		ImGui::Checkbox("Attach emitter to ship", &attachEmitterToShip);
		ImGui::DragFloat3("Exhaust offset", &exhaustOffset.x, 0.1f);
		ImGui::Checkbox("Emit only while thrusting", &emitOnlyWhileThrusting);
		ImGui::Checkbox("Debug: draw as green points", &drawParticlesAsDebugPoints);
		ImGui::Checkbox("Shade smoke", &shadeSmoke);
		ImGui::ColorEdit3("Smoke color", &smokeColor.x);
		ImGui::SliderFloat("Smoke emission", &smokeEmission, 0.f, 5.f);
	}

	if(ImGui::CollapsingHeader("CUDA", ImGuiTreeNodeFlags_DefaultOpen))
	{
#ifdef USE_CUDA
		if(particle_system.cuda_available())
		{
			// ImGui identifies widgets by their label, and CollapsingHeader does not open a new ID
			// scope: without PushID the "CUDA" radio button would share its ID with the "CUDA"
			// header above and its clicks would be swallowed by the header.
			ImGui::PushID("backend");
			ImGui::RadioButton("CPU", &particle_system.backend, PARTICLES_CPU);
			ImGui::SameLine();
			ImGui::RadioButton("CUDA", &particle_system.backend, PARTICLES_CUDA);
			ImGui::PopID();
		}
		else
		{
			ImGui::Text("CUDA unavailable (see the console). Using the CPU backend.");
		}
#else
		ImGui::Text("Built without CUDA (PROJECT_USE_CUDA=OFF). Using the CPU backend.");
#endif
		const ParticleTimings& t = particle_system.timings();
		ImGui::Text("Live particles: %d / %d", particle_system.num_alive(), particle_system.capacity());
		ImGui::Text("CPU spawn / emit:        %7.3f ms", spawnMs);
		ImGui::Text("CPU process_particles:   %7.3f ms", t.cpu_process_ms);
		ImGui::Text("CPU submit_to_gpu:       %7.3f ms", t.cpu_submit_ms);
		if(particle_system.active_backend() == PARTICLES_CUDA)
		{
			ImGui::Text("GPU emit + update:       %7.3f ms", t.gpu_simulate_ms);
			ImGui::Text("GPU keys + sort + verts: %7.3f ms", t.gpu_vertices_ms);
		}
		ImGui::Text("Release builds only give meaningful numbers.");
	}

	if(ImGui::CollapsingHeader("Ship", ImGuiTreeNodeFlags_DefaultOpen))
	{
		ImGui::Text("Arrow keys: Up = thrust, Down = reverse, Left/Right = turn");
		ImGui::SliderFloat("Ship speed", &shipSpeed, 0.f, 150.f);
		ImGui::SliderFloat("Turn speed (rad/s)", &shipTurnSpeed, 0.f, 5.f);
		if(ImGui::Button("Reset ship"))
		{
			fighterModelMatrix = translate(15.0f * worldUp);
		}
	}
	// ----------------------------------------------------------
}

///////////////////////////////////////////////////////////////////////////////
/// Benchmark (B4): run `project.exe --benchmark` (in a Release build).
/// Runs the CPU and the CUDA backend at about 10k, 100k and 1M live particles and prints a table.
/// The simulation uses a fixed time step of 1/60 s, so the number of live particles is the same for
/// both backends whatever their frame rate.
///////////////////////////////////////////////////////////////////////////////
namespace benchmark
{
struct Run
{
	int backend;
	int perFrame;
};
struct Result
{
	Run run;
	double alive, spawn, process, submit, gpuSimulate, gpuVertices, frame;
};

const int warmupFrames = 330;  // longer than one 5 s particle life (300 frames), so the count is steady
const int measureFrames = 60;  // averaged
std::vector<Run> runs;
std::vector<Result> results;
Result acc;
int runIndex = -1;
int frameInRun = 0;
bool active = false;

const char* backendName(int b)
{
	return b == PARTICLES_CUDA ? "CUDA" : "CPU";
}

void beginRun(int i)
{
	runIndex = i;
	frameInRun = 0;
	acc = Result{runs[i], 0, 0, 0, 0, 0, 0, 0};
	particles_per_frame = runs[i].perFrame;
	particle_system.backend = runs[i].backend;
	particle_system.clear();
	printf("Benchmark run %d/%d: %s, %d particles per frame...\n", i + 1, int(runs.size()),
	       backendName(runs[i].backend), runs[i].perFrame);
	fflush(stdout);
}

/// sprites = false: 1-pixel points, which keeps drawing cost out of the measurement.
/// sprites = true: the real textured, blended point sprites, as seen in the normal view.
void start(bool sprites)
{
	active = true;
	SDL_GL_SetSwapInterval(0); // no vsync, so frame times are not capped at the display rate
	attachEmitterToShip = true;
	emitOnlyWhileThrusting = false;
	particleLifeLength = 5.f;
	drawParticlesAsDebugPoints = !sprites;
	printf("Benchmark: %s\n", sprites ? "textured point sprites (--sprites)" : "1-pixel debug points");

	// Points: about 10k, 100k and 1M live particles (rate * 300 frames per 5 s life).
	// Sprites: the default 64 per frame (about 19k) and about 100k.
	const std::vector<int> rates = sprites ? std::vector<int>{64, 334} : std::vector<int>{34, 334, 3334};
	for(int rate : rates)
	{
		runs.push_back({PARTICLES_CPU, rate});
		if(particle_system.cuda_available())
			runs.push_back({PARTICLES_CUDA, rate});
	}
	beginRun(0);
}

void printResults()
{
	printf("\nParticle benchmark (averages over %d frames, times in ms)\n", measureFrames);
	printf("%-8s %9s %9s %8s %9s %9s %9s %9s %9s\n", "backend", "per frame", "alive", "spawn", "process",
	       "submit", "gpu sim", "gpu vert", "frame");
	for(const Result& r : results)
	{
		printf("%-8s %9d %9.0f %8.3f %9.3f %9.3f %9.3f %9.3f %9.3f\n", backendName(r.run.backend), r.run.perFrame,
		       r.alive, r.spawn, r.process, r.submit, r.gpuSimulate, r.gpuVertices, r.frame);
	}
	printf("\nspawn/process/submit: CPU wall-clock time of the spawn loop, process_particles and submit_to_gpu.\n"
	       "gpu sim / gpu vert: GPU time of update_and_compact and of depth keys + radix sort + write_vertices.\n"
	       "frame: whole frame, vsync off.\n");
	fflush(stdout);
}

/// Call once per frame after swapping buffers. Returns true when the benchmark is finished.
bool endFrame(float frameMs)
{
	frameInRun++;
	if(frameInRun > warmupFrames)
	{
		const ParticleTimings& t = particle_system.timings();
		acc.alive += particle_system.num_alive();
		acc.spawn += spawnMs;
		acc.process += t.cpu_process_ms;
		acc.submit += t.cpu_submit_ms;
		acc.gpuSimulate += t.gpu_simulate_ms;
		acc.gpuVertices += t.gpu_vertices_ms;
		acc.frame += frameMs;
	}
	if(frameInRun < warmupFrames + measureFrames)
		return false;

	const double n = measureFrames;
	acc.alive /= n;
	acc.spawn /= n;
	acc.process /= n;
	acc.submit /= n;
	acc.gpuSimulate /= n;
	acc.gpuVertices /= n;
	acc.frame /= n;
	results.push_back(acc);

	if(runIndex + 1 < int(runs.size()))
	{
		beginRun(runIndex + 1);
		return false;
	}
	printResults();
	return true;
}
} // namespace benchmark

int main(int argc, char* argv[])
{
	g_window = labhelper::init_window_SDL("OpenGL Project");

	initialize();

	bool runBenchmark = false, benchmarkSprites = false;
	for(int i = 1; i < argc; i++)
	{
		const std::string arg = argv[i];
		runBenchmark = runBenchmark || arg == "--benchmark";
		benchmarkSprites = benchmarkSprites || arg == "--sprites";
	}
	if(runBenchmark)
		benchmark::start(benchmarkSprites);

	bool stopRendering = false;
	auto startTime = std::chrono::system_clock::now();

	while(!stopRendering)
	{
		const auto frameStart = std::chrono::high_resolution_clock::now();

		//update currentTime
		std::chrono::duration<float> timeSinceStart = std::chrono::system_clock::now() - startTime;
		previousTime = currentTime;
		currentTime = timeSinceStart.count();
		deltaTime = currentTime - previousTime;
		if(benchmark::active)
		{
			deltaTime = 1.f / 60.f; // fixed step: same particle count for every backend
		}

		// Inform imgui of new frame
		ImGui_ImplSdlGL3_NewFrame(g_window);

		// check events (keyboard among other)
		stopRendering = handleEvents();

		// render to window
		display();

		// Render overlay GUI.
		if(showUI)
		{
			gui();
		}

		// Render the GUI.
		ImGui::Render();

		// Swap front and back buffer. This frame will now been displayed.
		labhelper::swapWindow(g_window);

		if(benchmark::active)
		{
			const float frameMs = std::chrono::duration<float, std::milli>(
			                          std::chrono::high_resolution_clock::now() - frameStart).count();
			if(benchmark::endFrame(frameMs))
				stopRendering = true;
		}
	}
	// Free Models
	labhelper::freeModel(fighterModel);
	labhelper::freeModel(landingpadModel);

	// Free particle GPU data while the GL context is still alive
	particle_system.release_gpu_data();
	glDeleteTextures(1, &explosionTexture);

	// Shut down everything. This includes the window and all other subsystems.
	labhelper::shutDown(g_window);
	return 0;
}
