#version 420
layout(location = 0) in vec4 particle;
uniform mat4 P;
uniform float screen_x;
uniform float screen_y;
out float life;
// For shading: the particle centre in view space and its approximate radius in view-space units.
out vec3 viewSpaceCenter;
out float viewSpaceRadius;
void main()
{
	life = particle.w;
	// Particle is already in view space.
	vec4 particle_vs = vec4(particle.xyz, 1.0);
	// Calculate one projected corner of a quad at the particles view space depth.
	vec4 proj_quad = P * vec4(1.0, 1.0, particle_vs.z, particle_vs.w);
	// Calculate the projected pixel size.
	vec2 proj_pixel = vec2(screen_x, screen_y) * proj_quad.xy / proj_quad.w;
	// Use scale factor as sum of x and y sizes.
	float scale_factor = (proj_pixel.x + proj_pixel.y);
	// Transform position.
	gl_Position = P * particle_vs;
	// Scale the point with regard to the previosly defined scale_factor
	// and the life (it will get larger the older it is)
	float size = mix(0.0, 5.0, pow(life, 1.0 / 4.0));
	gl_PointSize = scale_factor * size;

	// proj_pixel.x is screen_x * P[0][0] / w, which is twice the number of pixels covered by one
	// view-space unit (NDC spans 2 units across the screen). With square pixels x and y are about
	// equal, so scale_factor is roughly 4 pixels per unit. The point is then about 4 * size
	// view-space units wide, giving a radius of about 2 * size.
	viewSpaceCenter = particle.xyz;
	viewSpaceRadius = 2.0 * size;
}
