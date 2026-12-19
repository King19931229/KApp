#ifndef RT_OPACITY_H
#define RT_OPACITY_H

#include "numerical.h"

// Shared RT opacity decision rule used by RTAO, RTR primary trace, RTR secondary trace, and RTR sun shadow.
// Callers must enable GL_EXT_ray_query.
// If BINDING_RT_OPACITY_INSTANCES and BINDING_RT_OPACITY_TEXTURES are defined before including this header,
// callers must also enable:
//   GL_EXT_nonuniform_qualifier
//   GL_EXT_buffer_reference2
//   GL_EXT_shader_explicit_arithmetic_types_int64
//   GL_EXT_scalar_block_layout

bool RTShouldConfirmOpacityAlpha(float alpha, bool isBlend, bool isMasked, float alphaCutoff, inout uint seed)
{
	float clampedAlpha = clamp(alpha, 0.0, 1.0);
	if (isBlend)
	{
		// Stochastic transparency: unbiased gradient occlusion for Alpha Blend,
		// naturally compatible with arbitrary BVH traversal order.
		return (clampedAlpha >= 0.999) || (clampedAlpha > 0.001 && RND(seed) < clampedAlpha);
	}
	if (isMasked)
	{
		return clampedAlpha >= alphaCutoff;
	}
	return true;
}

#define RT_PROCEED_RAY_QUERY_WITH_TEST(rayQuery, confirmExpr) \
	do \
	{ \
		while (rayQueryProceedEXT(rayQuery)) \
		{ \
			if (rayQueryGetIntersectionTypeEXT(rayQuery, false) == gl_RayQueryCandidateIntersectionTriangleEXT) \
			{ \
				if (confirmExpr) \
				{ \
					rayQueryConfirmIntersectionEXT(rayQuery); \
				} \
			} \
		} \
	} while (false)

#if defined(BINDING_RT_OPACITY_INSTANCES) && defined(BINDING_RT_OPACITY_TEXTURES)

struct RTOpacityVertex
{
	vec3 pos;
	vec3 nrm;
	vec2 uv;
};

layout(buffer_reference, scalar) readonly buffer RTOpacityVertices { RTOpacityVertex v[]; };
layout(buffer_reference, scalar) readonly buffer RTOpacityIndices32 { uint i[]; };

struct RTOpacityInstance
{
	uint64_t vertexAddress;
	uint64_t indexAddress;
	uint indexCount;
	uint indexIs16Bit;
	int  diffuseTexIndex;
	uint flags;
	float baseColorAlpha;
	float alphaCutoff;
	uint pad0;
	uint pad1;
};

const uint RT_OPACITY_FLAG_ALPHA_MASKED = 1u << 0u;
const uint RT_OPACITY_FLAG_ALPHA_BLEND  = 1u << 1u;

layout(std430, binding = BINDING_RT_OPACITY_INSTANCES) readonly buffer RTOpacityInstanceBuffer
{
	RTOpacityInstance OpacityInstances[];
};

layout(binding = BINDING_RT_OPACITY_TEXTURES) uniform sampler2D OpacityTextures[];

uint RTLoadOpacityCandidateIndex(uint64_t indexAddress, uint indexIs16Bit, uint idx)
{
	if (indexIs16Bit == 0u)
	{
		return RTOpacityIndices32(indexAddress).i[idx];
	}
	uint64_t byteOffset = uint64_t(idx) * 2ul;
	uint64_t alignedAddr = (indexAddress + byteOffset) & ~3ul;
	uint word = RTOpacityIndices32(alignedAddr).i[0];
	uint shift = uint((indexAddress + byteOffset) & 2ul) * 8u;
	return (word >> shift) & 0xFFFFu;
}

float RTEvaluateOpacityCandidateAlpha(in RTOpacityInstance inst, in rayQueryEXT rayQuery)
{
	float alpha = inst.baseColorAlpha;
	if (inst.diffuseTexIndex < 0 || inst.vertexAddress == 0ul || inst.indexAddress == 0ul)
	{
		return clamp(alpha, 0.0, 1.0);
	}

	uint primID = uint(rayQueryGetIntersectionPrimitiveIndexEXT(rayQuery, false));
	uint triBase = primID * 3u;
	if (triBase + 2u >= inst.indexCount)
	{
		return clamp(alpha, 0.0, 1.0);
	}

	uint i0 = RTLoadOpacityCandidateIndex(inst.indexAddress, inst.indexIs16Bit, triBase + 0u);
	uint i1 = RTLoadOpacityCandidateIndex(inst.indexAddress, inst.indexIs16Bit, triBase + 1u);
	uint i2 = RTLoadOpacityCandidateIndex(inst.indexAddress, inst.indexIs16Bit, triBase + 2u);

	RTOpacityVertices verts = RTOpacityVertices(inst.vertexAddress);
	vec2 uv0 = verts.v[i0].uv;
	vec2 uv1 = verts.v[i1].uv;
	vec2 uv2 = verts.v[i2].uv;

	vec2 bary2 = rayQueryGetIntersectionBarycentricsEXT(rayQuery, false);
	vec3 bary = vec3(1.0 - bary2.x - bary2.y, bary2.x, bary2.y);
	vec2 uv = uv0 * bary.x + uv1 * bary.y + uv2 * bary.z;

	alpha *= textureLod(OpacityTextures[nonuniformEXT(inst.diffuseTexIndex)], uv, 0.0).a;
	return clamp(alpha, 0.0, 1.0);
}

bool RTShouldConfirmOpacityCandidate(in rayQueryEXT rayQuery, inout uint seed)
{
	uint instIdx = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(rayQuery, false)) + uint(rayQueryGetIntersectionGeometryIndexEXT(rayQuery, false));
	if (instIdx >= uint(OpacityInstances.length()))
	{
		return true;
	}
	RTOpacityInstance inst = OpacityInstances[instIdx];
	float alpha = RTEvaluateOpacityCandidateAlpha(inst, rayQuery);
	bool isBlend = (inst.flags & RT_OPACITY_FLAG_ALPHA_BLEND) != 0u;
	bool isMasked = (inst.flags & RT_OPACITY_FLAG_ALPHA_MASKED) != 0u;
	return RTShouldConfirmOpacityAlpha(alpha, isBlend, isMasked, inst.alphaCutoff, seed);
}

#define RT_PROCEED_RAY_QUERY_WITH_OPACITY(rayQuery, seed) \
	RT_PROCEED_RAY_QUERY_WITH_TEST(rayQuery, RTShouldConfirmOpacityCandidate(rayQuery, seed))

#endif

#endif
