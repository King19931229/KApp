#ifndef WORLD_GI_COMMON_H
#define WORLD_GI_COMMON_H

#include "reflection/reflection_config.h"

const ivec3 WORLD_GI_SIZE = ivec3(WORLD_GI_GRID_X, WORLD_GI_GRID_Y, WORLD_GI_GRID_Z);
const float WORLD_GI_NORMAL_OFFSET = 0.5 * WORLD_GI_CELL_SIZE;
const vec3 WORLD_GI_LUMA = vec3(0.2126, 0.7152, 0.0722);

layout(std140, binding = BINDING_OBJECT) uniform WorldGIUpdate
{
	ivec4 originAndPhase;
	ivec4 previousOriginAndReset;
	uvec4 injectionParams; // x = fixed-point scale, y = Reinhard input
} worldGI;

ivec3 WorldGIPhysicalCell(ivec3 worldCell)
{
	const uvec3 size = uvec3(WORLD_GI_SIZE);
	bvec3 negative = lessThan(worldCell, ivec3(0));
	uvec3 bits = uvec3(worldCell);
	// For x < 0, ~uint(x) represents -x - 1 even at INT_MIN.
	uvec3 remainder = mix(bits, ~bits, negative) % size;
	return ivec3(mix(remainder, size - 1u - remainder, negative));
}

ivec3 WorldGIAbsoluteCell(ivec3 physicalCell)
{
	ivec3 origin = worldGI.originAndPhase.xyz;
	return origin + WorldGIPhysicalCell(physicalCell - origin);
}

bool WorldGIContains(ivec3 worldCell, ivec3 origin)
{
	ivec3 localCell = worldCell - origin;
	return all(greaterThanEqual(localCell, ivec3(0))) && all(lessThan(localCell, WORLD_GI_SIZE));
}

uint WorldGILinearIndex(ivec3 cell)
{
	return uint(cell.x + WORLD_GI_SIZE.x * (cell.y + WORLD_GI_SIZE.y * cell.z));
}

uint WorldGIFaceLinearIndex(ivec3 cell, uint face)
{
	return WorldGILinearIndex(cell) * WORLD_GI_FACE_COUNT + face;
}

#endif
