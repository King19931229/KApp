#include "public.h"

layout(location = SCREENQAUD_POS) in vec2 inPos;

layout(location = 0) out vec3 uvw;

void main()
{
	// Fullscreen quad at exact far plane (z = 1.0, w = 1.0): eliminates 3D cube-mesh edge/diagonal
	// far-clipping seams (1-ULP z/w rounding) and behind-camera w <= 0 clipping artifacts.
	vec4 viewH = camera.projInv * vec4(inPos, 1.0, 1.0);
	vec3 viewDir = viewH.xyz / max(abs(viewH.w), 1e-6);
	if (viewH.w < 0.0)
	{
		viewDir = -viewDir;
	}
	uvw = mat3(camera.viewInv) * viewDir;
	gl_Position = vec4(inPos, 1.0, 1.0);
}