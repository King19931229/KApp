#ifndef LIGHT_TYPES_H
#define LIGHT_TYPES_H

// Must match KRender/Internal/Light/KLightManager.h byte-for-byte.
#define LIGHT_TYPE_DIRECTIONAL 0u
#define LIGHT_TYPE_POINT       1u
#define LIGHT_TYPE_SPOT        2u
#define LIGHT_TYPE_RECT_AREA   3u

#define LIGHT_FLAG_TWO_SIDED   1u
#define LIGHT_FLAG_PRIMARY_SUN 2u
#define LIGHT_FLAG_CAST_SHADOW 4u

#define LIGHT_HEADER_CLUSTERED    1u
#define LIGHT_HEADER_SHADOW_ATLAS 2u

struct GPULightHeader
{
	uvec4 counts;         // x = directionalCount, y = localCount, z = shadowTileCount, w = flags
	uvec4 clusterDim;     // x = gridX, y = gridY, z = gridZ, w = maxLightsPerCluster
	vec4  clusterZParams; // x = logScale, y = logBias, z = nearZ, w = farZ
};

struct GPULight
{
	vec4 positionAndRange;      // xyz = worldPos, w = range (0 for directional)
	vec4 directionAndType;      // xyz = forward dir (pre-normalized), w = uintBitsToFloat(type | (flags << 8))
	vec4 colorAndVolumetric;    // rgb = linearColor * intensity, w = volumetricIntensity
	vec4 shapeParams;           // Spot:(cosInner,cosOuter,invRangeSq,0) Point:(radius,invRangeSq,0,0) Area:(halfW,halfH,invRangeSq,0)
	vec4 areaRightAndShadowIdx; // xyz = areaRight, w = intBitsToFloat(shadowTileBaseIndex, -1 = none)
	vec4 areaUpAndShadowBias;   // xyz = areaUp, w = shadowNormalBias
};

struct GPUShadowTile
{
	mat4 lightViewProj;
	vec4 atlasRect; // xy = uvOffset, zw = uvScale
	vec4 params;    // x = depthBias, y = normalBias, z = texelSize, w = nearPlane
};

// Compact 32-byte view-space culling payload (matches KGPULightCullData)
struct GPULightCullData
{
	vec4 viewSphere;     // xyz = view-space tight bounding sphere center, w = radius
	vec4 viewDirAndMeta; // xyz = view-space forward dir, w = uintBitsToFloat(type | (hasShadow<<8) | (twoSided<<9) | (cosOuter16<<16))
};

uint GetLightType(GPULight l)
{
	return floatBitsToUint(l.directionAndType.w) & 0xFFu;
}

uint GetLightFlags(GPULight l)
{
	return (floatBitsToUint(l.directionAndType.w) >> 8u) & 0xFFu;
}

int GetLightShadowBaseIndex(GPULight l)
{
	return floatBitsToInt(l.areaRightAndShadowIdx.w);
}

#endif
