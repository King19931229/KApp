#include "public.h"
#include "sky/sky_common.h"

layout(location = 0) in vec3 uvw;
layout(location = 0) out vec4 outColor;

layout(binding = BINDING_TEXTURE0) uniform sampler2D facePX;
layout(binding = BINDING_TEXTURE1) uniform sampler2D faceNX;
layout(binding = BINDING_TEXTURE2) uniform sampler2D facePY;
layout(binding = BINDING_TEXTURE3) uniform sampler2D faceNY;
layout(binding = BINDING_TEXTURE4) uniform sampler2D facePZ;
layout(binding = BINDING_TEXTURE5) uniform sampler2D faceNZ;

layout(binding = BINDING_OBJECT)
uniform SkyBoxParams_DYN_UNIFORM
{
	vec4 params; // x = yawRad, y = intensity, z = srgbToLinear, w = 0
} skyParams;

vec3 SampleClampedFace(sampler2D faceTex, vec2 uv)
{
	vec2 texSize = max(vec2(textureSize(faceTex, 0)), vec2(1.0));
	vec2 halfTexel = 0.5 / texSize;
	vec2 safeUV = clamp(uv, halfTexel, vec2(1.0) - halfTexel);
	// Explicit LOD 0 avoids screen-space derivative jumps across cube face seams
	return textureLod(faceTex, safeUV, 0.0).rgb;
}

void main()
{
	vec3 worldDir = normalize(uvw);
	vec3 sampleDir = RotateYaw(worldDir, -skyParams.params.x);

	uint srcFace;
	vec2 faceUV;
	WorldDirToSixFaceUV(sampleDir, srcFace, faceUV);

	vec3 col = vec3(0.0);
	if (srcFace == 0u)      col = SampleClampedFace(facePX, faceUV);
	else if (srcFace == 1u) col = SampleClampedFace(faceNX, faceUV);
	else if (srcFace == 2u) col = SampleClampedFace(facePY, faceUV);
	else if (srcFace == 3u) col = SampleClampedFace(faceNY, faceUV);
	else if (srcFace == 4u) col = SampleClampedFace(facePZ, faceUV);
	else                    col = SampleClampedFace(faceNZ, faceUV);

	if (skyParams.params.z > 0.5)
	{
		col = SkySRGBToLinear(max(col, vec3(0.0)));
	}
	col = SanitizeSkyColor(col * skyParams.params.y);
	outColor = vec4(col, 1.0);
}
