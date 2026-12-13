#version 420

// required by GLSL spec Sect 4.5.3 (though nvidia does not, amd does)
precision highp float;

in float life;
in vec3 viewSpaceCenter;
in float viewSpaceRadius;
uniform float screen_x;
uniform float screen_y;
layout(binding = 0) uniform sampler2D colortexture;
layout(location = 0) out vec4 fragmentColor;

///////////////////////////////////////////////////////////////////////////////
// Smoke parameters
///////////////////////////////////////////////////////////////////////////////
uniform int shade_smoke = 1;              // 0 = the tutorial's unlit look
uniform vec3 smoke_color = vec3(0.6);     // albedo tint, multiplied with the texture
uniform float smoke_emission = 1.0;       // glow of young (hot) particles near the nozzle

///////////////////////////////////////////////////////////////////////////////
// Material parameters used by the BRDF (same names as in shading.frag)
///////////////////////////////////////////////////////////////////////////////
uniform float material_metalness = 0;
uniform float material_fresnel = 0;
uniform float material_shininess = 0;

///////////////////////////////////////////////////////////////////////////////
// Environment
///////////////////////////////////////////////////////////////////////////////
layout(binding = 6) uniform sampler2D environmentMap;
layout(binding = 7) uniform sampler2D irradianceMap;
layout(binding = 8) uniform sampler2D reflectionMap;
uniform float environment_multiplier;

///////////////////////////////////////////////////////////////////////////////
// Light source and camera
///////////////////////////////////////////////////////////////////////////////
uniform vec3 point_light_color = vec3(1.0, 1.0, 1.0);
uniform float point_light_intensity_multiplier = 50.0;
uniform vec3 viewSpaceLightPosition;
uniform mat4 viewInverse;

///////////////////////////////////////////////////////////////////////////////
// Constants
///////////////////////////////////////////////////////////////////////////////
#define PI 3.14159265359

// The shading functions below read viewSpacePosition. In shading.frag it is an input
// from the vertex shader; here it is a point on the particle's sphere, set in main().
vec3 viewSpacePosition;

///////////////////////////////////////////////////////////////////////////////
// Shading functions, copied from shading.frag
///////////////////////////////////////////////////////////////////////////////

vec3 calculateDirectIllumiunation(vec3 wo, vec3 n, vec3 base_color)
{
	vec3 direct_illum = base_color;
	///////////////////////////////////////////////////////////////////////////
	// Task 1.2 - Calculate the radiance Li from the light, and the direction
	//            to the light. If the light is backfacing the triangle,
	//            return vec3(0);
	///////////////////////////////////////////////////////////////////////////
	float distance = length(viewSpaceLightPosition - viewSpacePosition);
	vec3 Li = point_light_intensity_multiplier * point_light_color * pow(distance, -2);

	///////////////////////////////////////////////////////////////////////////
	// Task 1.3 - Calculate the diffuse term and return that as the result
	///////////////////////////////////////////////////////////////////////////
	vec3 wi = normalize(viewSpaceLightPosition - viewSpacePosition);
	float ndotwi = max(0.0001, dot(n, wi));
	float ndotwo = max(0.0001, dot(n, wo));
	if(ndotwi <= 0.0)
		return vec3(0.0);
	vec3 diffuse_term = base_color * (1.0 / PI) * ndotwi * Li;

	///////////////////////////////////////////////////////////////////////////
	// Task 2 - Calculate the Torrance Sparrow BRDF and return the light
	//          reflected from that instead
	///////////////////////////////////////////////////////////////////////////
	vec3 wh = normalize(wi + wo);
	float ndotwh = max(0.0001, dot(n, wh));
	float wodotwh = max(0.0001, dot(wo, wh));
	float F = material_fresnel + (1.0 - material_fresnel) * pow(1.0 - dot(wh, wi), 5.0);
	float D = ((material_shininess + 2) / (2 * PI)) * pow(ndotwh, material_shininess);
	float GA = 2 * (ndotwh * ndotwo / wodotwh);
	float GB = 2 * (ndotwh * ndotwi / wodotwh);
	float G = min(1, min(GA, GB));

	float brdf = (F * D * G) / (4 * ndotwo * ndotwi);

	///////////////////////////////////////////////////////////////////////////
	// Task 3 - Make your shader respect the parameters of our material model.
	///////////////////////////////////////////////////////////////////////////
	vec3 dielectric_term = (brdf * ndotwi * Li) + ((1 - F) * diffuse_term);
	vec3 metal_term = brdf * base_color * ndotwi * Li;

	//direct_illum = diffuse_term;
	//return brdf * ndotwi * Li
	direct_illum = material_metalness * metal_term + (1 - material_metalness) * dielectric_term;
	return direct_illum;
}

vec3 calculateIndirectIllumination(vec3 wo, vec3 n, vec3 base_color)
{
	vec3 indirect_illum = vec3(0.f);
	///////////////////////////////////////////////////////////////////////////
	// Task 5 - Lookup the irradiance from the irradiance map and calculate
	//          the diffuse reflection
	///////////////////////////////////////////////////////////////////////////
	vec3 world_normal = normalize(vec3(viewInverse * vec4(n, 0.0)));

	// Calculate the spherical coordinates of the direction
	float theta = acos(max(-1.0f, min(1.0f, world_normal.y)));
	float phi = atan(world_normal.z, world_normal.x);
	if(phi < 0.0f)
		phi = phi + 2.0f * PI;
	vec2 lookup = vec2(phi / (2.0 * PI), 1.0 - theta / PI);

	vec3 irradiance = environment_multiplier * texture(irradianceMap, lookup).rgb;
	vec3 diffuse_term = base_color * (1.0 / PI) * irradiance;

	///////////////////////////////////////////////////////////////////////////
	// Task 6 - Look up in the reflection map from the perfect specular
	//          direction and calculate the dielectric and metal terms.
	///////////////////////////////////////////////////////////////////////////
	vec3 wi = normalize(reflect(-wo, n));
	vec3 world_wi = normalize(vec3(viewInverse * vec4(wi, 0.0)));

	theta = acos(max(-1.0f, min(1.0f, world_wi.y)));
	phi = atan(world_wi.z, world_wi.x);
	if(phi < 0.0f)
		phi = phi + 2.0f * PI;
	lookup = vec2(phi / (2.0 * PI), 1.0 - theta / PI);

	float roughness = sqrt(sqrt(2.0 / (material_shininess + 2.0)));
	vec3 Li = environment_multiplier * textureLod(reflectionMap, lookup, roughness * 7.0).rgb;

	float F = material_fresnel
	          + (1.0 - material_fresnel) * pow(1.0 - max(0.0, dot(n, wi)), 5.0);

	vec3 dielectric_term = F * Li + (1.0 - F) * diffuse_term;
	vec3 metal_term = F * base_color * Li;

	indirect_illum = mix(dielectric_term, metal_term, material_metalness);

	return indirect_illum;
}

void main()
{
	vec4 tex = texture(colortexture, gl_PointCoord);

	// Make it fade out the older it is, also all particles have a
	// very low base alpha so they blend together.
	float alpha = tex.a * (1.0 - pow(life, 4.0)) * 0.05;

	if(shade_smoke == 0)
	{
		// Tutorial look: texture colour, darker the older it is.
		fragmentColor = vec4(tex.rgb * (1.0 - life), alpha);
		return;
	}

	// Treat the point sprite as a small sphere facing the camera (a "sphere impostor").
	// gl_PointCoord goes from 0 to 1 with y pointing down; map it to a disc in [-1, 1]
	// with y up, matching view space. The sphere's normal there is (x, y, sqrt(1 - x^2 - y^2)).
	vec2 d = vec2(2.0 * gl_PointCoord.x - 1.0, 1.0 - 2.0 * gl_PointCoord.y);
	float r2 = dot(d, d);
	vec3 n = (r2 < 1.0) ? vec3(d, sqrt(1.0 - r2)) : vec3(normalize(d), 0.0);

	// The shaded point is on the sphere's surface, so the light falloff and the
	// light direction vary across the sprite.
	viewSpacePosition = viewSpaceCenter + viewSpaceRadius * n;
	vec3 wo = -normalize(viewSpacePosition);

	vec3 base_color = smoke_color * tex.rgb;

	vec3 direct_illumination_term = calculateDirectIllumiunation(wo, n, base_color);
	vec3 indirect_illumination_term = calculateIndirectIllumination(wo, n, base_color);
	// Hot exhaust glows near the nozzle and cools (stops glowing) as it ages.
	vec3 emission_term = smoke_emission * tex.rgb * (1.0 - life);

	vec3 shading = direct_illumination_term + indirect_illumination_term + emission_term;
	fragmentColor = vec4(shading, alpha);
}
