#ifndef KAPP_SDF_COMMON_H
#define KAPP_SDF_COMMON_H

#define SDF_MAX_CLIPMAP_LEVELS 8u
#define SDF_UPDATE_GROUP_SIZE 8u

#define SDF_INVALID_SEED 0xFFFFFFFFu

#define SDF_SEED_MODE_UNSIGNED_OCCUPANCY 0u
#define SDF_SEED_MODE_UNSIGNED_PLANE     1u
#define SDF_SEED_MODE_SIGNED_2VOXEL      2u

#define SDF_FLOOD_INJECT_RESET 0u
#define SDF_FLOOD_INJECT_WRITE 1u

#define SDF_BRICK_SIZE 8u
#define SDF_BRICK_UNIQUE 7u
#define SDF_ATLAS_BRICKS_X 32u
#define SDF_ATLAS_BRICKS_Y 32u
#define SDF_ATLAS_BRICKS_Z 32u
#define SDF_ATLAS_TEXELS_X 256.0
#define SDF_ATLAS_TEXELS_Y 256.0
#define SDF_ATLAS_TEXELS_Z 256.0
#define SDF_INVALID_BRICK_OUTSIDE 0xFFFFFFFFu
#define SDF_INVALID_BRICK_INSIDE  0xFFFFFFFEu

struct MeshSDFDesc
{
	vec4 localMinAndVoxelSize;     // xyz = localMin, w = voxelSize
	vec4 localMaxAndMaxDist;       // xyz = localMax, w = maxDistance
	uvec4 brickGridDimAndIndirOff; // xyz = brickGridDim, w = indirectionOffset (uint32 index)
	uvec4 flagsAndBrickCount;      // x = flags, y = brickCount, zw = reserved
};

struct SDFInstanceDesc
{
	mat4 worldToLocal;
	vec4 worldBoundMinAndMinScale; // xyz = worldAABB.min, w = minScale
	vec4 worldBoundMaxAndMeshIdx;  // xyz = worldAABB.max, w = uintBitsToFloat(meshSDFIndex)
};

ivec3 SDF_PositiveMod(ivec3 logicalCoord, int dim)
{
	const uvec3 size = uvec3(uint(dim));
	const bvec3 negative = lessThan(logicalCoord, ivec3(0));
	const uvec3 bits = uvec3(logicalCoord);
	// ~uint(x) == -x - 1 even at INT_MIN, matching KClipmapGrid::PositiveMod bit-for-bit.
	const uvec3 rem = mix(bits, ~bits, negative) % size;
	return ivec3(mix(rem, size - 1u - rem, negative));
}

// 1-cycle exact PositiveMod for power-of-2 clipmap dimensions (KClipmapGrid guarantees dim is Po2 >= 8).
ivec3 SDF_PositiveModPow2(ivec3 logicalCoord, int dimMask)
{
	return logicalCoord & ivec3(dimMask);
}

struct SDFFloodLevelDesc
{
	ivec4 currentMinAndDim;           // xyz = current logicalBounds.min, w = dim
	ivec4 currentMaxAndFullReset;     // xyz = current logicalBounds.max, w = fullReset (0/1)
	ivec4 previousMinAndHistoryValid; // xyz = previous logicalBounds.min, w = historyValid (0/1)
	ivec4 previousMaxAndReserved;     // xyz = previous logicalBounds.max, w = reserved
	vec4 voxelSizeAndTrunc;           // x = voxelSize (h), y = truncVoxels (T), z = truncWorld (T*h), w = invVoxelSize (1/h)
};

#define SDF_FLOOD_GRID_UBO_FIELDS \
	SDFFloodLevelDesc levels[SDF_MAX_CLIPMAP_LEVELS]; \
	uvec4 gridAndRenderSize; /* x = dim, y = levelCount, z = renderW, w = renderH */ \
	uvec4 floodConfig;       /* x = seedMode, y = neighborMode (0=6, 1=26), z = signedPropagation, w = enableCoarseToFine */ \
	vec4 tolerances;         /* x = depthTolVoxels, y = depthTolBase, z = hiZMaxMip, w = allowSkyEmpty */

bool SDF_IsFinite1(float v)
{
	return !isnan(v) && !isinf(v);
}

bool SDF_IsFinite3(vec3 v)
{
	return all(not(isnan(v))) && all(not(isinf(v)));
}

bool SDF_InsideBounds(ivec3 q, ivec3 bmin, ivec3 bmax)
{
	return all(greaterThanEqual(q, bmin)) && all(lessThan(q, bmax));
}

bool SDF_IsValidSeed(uint packedSeed)
{
	return packedSeed != SDF_INVALID_SEED;
}

uint SDF_PackSeed(float d)
{
	// Caller must filter NaN/Inf. abs(-0.0) normalizes to +0.0; tie-break prefers positive sign (LSB=0).
	float a = abs(d);
	uint bits = floatBitsToUint(a);
	return (bits << 1u) | uint(d < 0.0);
}

float SDF_UnpackSeed(uint packedSeed)
{
	float a = uintBitsToFloat(packedSeed >> 1u);
	return ((packedSeed & 1u) != 0u) ? -a : a;
}

#endif
