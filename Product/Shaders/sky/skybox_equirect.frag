#include "public.h"
#include "sky/sky_common.h"

layout(location = 0) in vec3 uvw;
layout(location = 0) out vec4 outColor;

layout(binding = BINDING_TEXTURE0) uniform sampler2D samplerEquirect;

layout(binding = BINDING_OBJECT)
uniform SkyBoxParams_DYN_UNIFORM
{
	vec4 params; // x = yawRad, y = intensity, z = srgbToLinear, w = 0
} skyParams;

void main()
{
	vec3 worldDir = normalize(uvw);
	vec3 sampleDir = RotateYaw(worldDir, -skyParams.params.x);
	vec2 eqUV = WorldDirToEquirectUV(sampleDir);

	// Sample mip 0 directly: avoids non-wrapping hardware blit mip seams at u = 0/1 and zenith pole starbursts.
	vec3 col = textureLod(samplerEquirect, eqUV, 0.0).rgb;
	if (skyParams.params.z > 0.5)
	{
		col = SkySRGBToLinear(max(col, vec3(0.0)));
	}
	col = SanitizeSkyColor(col * skyParams.params.y);
	outColor = vec4(col, 1.0);
}
