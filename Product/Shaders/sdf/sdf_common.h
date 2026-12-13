#ifndef KAPP_SDF_COMMON_H
#define KAPP_SDF_COMMON_H

#define SDF_MAX_CLIPMAP_LEVELS 8u
#define SDF_UPDATE_GROUP_SIZE 8u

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

#endif
