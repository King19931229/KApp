#include "public.h"

#define BINDING_STATIC_CSM0 BINDING_TEXTURE1
#define BINDING_STATIC_CSM1 BINDING_TEXTURE2
#define BINDING_STATIC_CSM2 BINDING_TEXTURE3
#define BINDING_STATIC_CSM3 BINDING_TEXTURE4

#include "static_mask.h"

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(binding = BINDING_TEXTURE0) uniform sampler2D gbuffer0;

void main()
{
	vec4 gb0 = texture(gbuffer0, inUV);
	if (!UseLightSizeShadow && gb0.w >= 0.9999)
	{
		outColor = vec4(1.0);
		return;
	}
	float near = camera.proj[3][2] / camera.proj[2][2];
	float far = -camera.proj[3][2] / (camera.proj[2][3] - camera.proj[2][2]);
	float z = -(near + gb0.w * (far - near));
	float depth = (z * camera.proj[2][2] + camera.proj[3][2]) / (z * camera.proj[2][3]);

	vec3 ndc = vec3(2.0 * inUV - vec2(1.0), depth);
	vec4 worldPos = camera.viewInv * camera.projInv * vec4(ndc, 1.0);
	worldPos /= worldPos.w;
	vec4 shadow = CalcStaticCSM(worldPos.xyz);
	outColor = (gb0.w >= 0.9999) ? vec4(1.0) : shadow;
}