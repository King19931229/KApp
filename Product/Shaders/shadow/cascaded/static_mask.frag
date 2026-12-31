#include "public.h"

#define BINDING_STATIC_CSM0 BINDING_TEXTURE1
#define BINDING_STATIC_CSM1 BINDING_TEXTURE2
#define BINDING_STATIC_CSM2 BINDING_TEXTURE3
#define BINDING_STATIC_CSM3 BINDING_TEXTURE4

#include "static_mask.h"
#include "shading/gbuffer.h"
#include "cloud/cloud_shadow_common.h"

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(binding = BINDING_TEXTURE0) uniform sampler2D gbuffer0;
layout(binding = BINDING_TEXTURE5) uniform sampler2D cloudShadowMap;

layout(binding = BINDING_OBJECT)
uniform CloudShadow_DYN_UNIFORM
{
	VolumetricCloudShadowParams cloudShadow;
};

void main()
{
	vec4 gb0 = texture(gbuffer0, inUV);
	if (!UseLightSizeShadow && gb0.w >= 0.9999)
	{
		outColor = vec4(1.0);
		return;
	}
	vec3 worldPos = DecodePosition(gb0, inUV);
	vec4 shadow = CalcStaticCSM(worldPos);
	shadow *= SampleCloudShadowMap(cloudShadowMap, cloudShadow, worldPos);
	outColor = (gb0.w >= 0.9999) ? vec4(1.0) : shadow;
}