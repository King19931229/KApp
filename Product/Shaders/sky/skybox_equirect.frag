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

	// Compute wrap-continuous screen-space derivatives to eliminate the 1px vertical seam at u = 0/1
	vec2 eqUVWrapped = vec2(fract(eqUV.x + 0.5), eqUV.y);
	vec2 ddxA = dFdx(eqUV);
	vec2 ddyA = dFdy(eqUV);
	vec2 ddxB = dFdx(eqUVWrapped);
	vec2 ddyB = dFdy(eqUVWrapped);
	vec2 ddx = vec2(abs(ddxA.x) < abs(ddxB.x) ? ddxA.x : ddxB.x, ddxA.y);
	vec2 ddy = vec2(abs(ddyA.x) < abs(ddyB.x) ? ddyA.x : ddyB.x, ddyA.y);

	vec3 col = textureGrad(samplerEquirect, eqUV, ddx, ddy).rgb;
	if (skyParams.params.z > 0.5)
	{
		col = SkySRGBToLinear(max(col, vec3(0.0)));
	}
	col = SanitizeSkyColor(col * skyParams.params.y);
	outColor = vec4(col, 1.0);
}
