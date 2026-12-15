#ifndef _STATIC_MASK_
#define _STATIC_MASK_

#include "public.h"
#include "shadow/shadow_sample.h"

layout(binding = BINDING_STATIC_CSM0) uniform sampler2D cascadedStaticShadowSampler0;
layout(binding = BINDING_STATIC_CSM1) uniform sampler2D cascadedStaticShadowSampler1;
layout(binding = BINDING_STATIC_CSM2) uniform sampler2D cascadedStaticShadowSampler2;
layout(binding = BINDING_STATIC_CSM3) uniform sampler2D cascadedStaticShadowSampler3;

uint CalcStaticCSMIndex(vec3 worldPos)
{
	// Select finest cascade whose own center-box encloses worldPos (allows independent per-cascade staggered updates).
	uint numCascaded = min(static_cascaded.cascaded, 4u);
	if (numCascaded == 0u)
	{
		return 0u;
	}
	for (uint i = 0u; i < numCascaded; ++i)
	{
		vec3 offset = worldPos - static_cascaded.cascadeCenter[i].xyz;
		float dis = max(max(abs(offset.x), abs(offset.y)), abs(offset.z));
		if (dis <= static_cascaded.area[i])
		{
			return i;
		}
	}
	return numCascaded - 1u;
}

float CalcStaticCSMShadow(uint cascaded, vec3 worldPos)
{
	const mat4 biasMat = mat4(
		0.5, 0.0, 0.0, 0.0,
		0.0, 0.5, 0.0, 0.0,
		0.0, 0.0, 1.0, 0.0,
		0.5, 0.5, 0.0, 1.0);

	vec4 shadowCoord = (biasMat * static_cascaded.light_view_proj[cascaded]) * vec4(worldPos, 1.0);

	vec2 lightRadiusUV = static_cascaded.lightInfo[cascaded].xy;
	float lightZNear = static_cascaded.lightInfo[cascaded].z;
	float lightZFar = static_cascaded.lightInfo[cascaded].w;

	vec2 uv = shadowCoord.xy;
	float z = shadowCoord.z;

	// Compute gradient using ddx/ddy before any branching
	vec2 dz_duv = DepthGradient(uv, z);

	if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || z <= 0.0 || z >= 1.0)
	{
		return 1.0;
	}
	// Eye-space z from the light's point of view
	float zEye = -(static_cascaded.light_view[cascaded] * vec4(worldPos, 1.0)).z;

	const float ZNEAR = 1.0;
	float translateZ = ZNEAR - lightZNear;
	lightZNear += translateZ;
	lightZFar += translateZ;
	zEye += translateZ;

	float shadow = 1.0;

	if(cascaded == 0)
	{
		shadow = SoftShadow(cascadedStaticShadowSampler0,
			lightRadiusUV, lightZNear, lightZFar,
			uv, z, dz_duv, zEye);
	}
	else if(cascaded == 1)
	{
		shadow = SoftShadow(cascadedStaticShadowSampler1,
			lightRadiusUV, lightZNear, lightZFar,
			uv, z, dz_duv, zEye);
	}
	else if(cascaded == 2)
	{
		shadow = SoftShadow(cascadedStaticShadowSampler2,
			lightRadiusUV, lightZNear, lightZFar,
			uv, z, dz_duv, zEye);
	}
	else if(cascaded == 3)
	{
		shadow = SoftShadow(cascadedStaticShadowSampler3,
			lightRadiusUV, lightZNear, lightZFar,
			uv, z, dz_duv, zEye);
	}

	return 1.0 - shadow;
}

vec4 CalcStaticCSM(vec3 worldPos)
{
	if (static_cascaded.cascaded == 0u)
	{
		return vec4(1.0);
	}
	vec4 outColor;
	uint cascaded = CalcStaticCSMIndex(worldPos);
	float shadow = CalcStaticCSMShadow(cascaded, worldPos);
	if (EnableCSMDebugLayer)
	{
		outColor = shadow * BlendCSMColor(cascaded, vec4(1.0f));
	}
	else
	{
		outColor = vec4(shadow);
	}
	return outColor;
}

float CalcStaticCSMHardShadow(uint cascaded, vec3 worldPos)
{
	const mat4 biasMat = mat4(
		0.5, 0.0, 0.0, 0.0,
		0.0, 0.5, 0.0, 0.0,
		0.0, 0.0, 1.0, 0.0,
		0.5, 0.5, 0.0, 1.0);

	vec4 shadowCoord = (biasMat * static_cascaded.light_view_proj[cascaded]) * vec4(worldPos, 1.0);
	vec2 uv = shadowCoord.xy;
	float z = shadowCoord.z;

	if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || z <= 0.0 || z >= 1.0)
	{
		return 1.0;
	}

	float shadow = 1.0;

	if(cascaded == 0)
	{
		shadow = HardShadow(cascadedStaticShadowSampler0, uv, z);
	}
	else if(cascaded == 1)
	{
		shadow = HardShadow(cascadedStaticShadowSampler1, uv, z);
	}
	else if(cascaded == 2)
	{
		shadow = HardShadow(cascadedStaticShadowSampler2, uv, z);
	}
	else if(cascaded == 3)
	{
		shadow = HardShadow(cascadedStaticShadowSampler3, uv, z);
	}

	return 1.0 - shadow;
}

vec4 CalcStaticCSMHard(vec3 worldPos)
{
	if (static_cascaded.cascaded == 0u)
	{
		return vec4(1.0);
	}
	vec4 outColor;
	uint cascaded = CalcStaticCSMIndex(worldPos);
	float shadow = CalcStaticCSMHardShadow(cascaded, worldPos);
	if (EnableCSMDebugLayer)
	{
		outColor = shadow * BlendCSMColor(cascaded, vec4(1.0f));
	}
	else
	{
		outColor = vec4(shadow);
	}
	return outColor;
}

#endif