#include "public.h"
layout(binding = BINDING_TEXTURE0) uniform sampler2D stableDepth;
void main()
{
	float z = texelFetch(stableDepth, ivec2(gl_FragCoord.xy), 0).r;
	vec4 clip = camera.unjitteredProj * vec4(0.0, 0.0, -max(z, 1e-6), 1.0);
	gl_FragDepth = z > 0.0 ? clamp(clip.z / clip.w, 0.0, 1.0) : 1.0;
}
