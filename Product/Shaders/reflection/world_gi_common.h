#ifndef WORLD_GI_COMMON_H
#define WORLD_GI_COMMON_H

const ivec3 WORLD_GI_SIZE = ivec3(48, 24, 48);
const uint WORLD_GI_FACE_COUNT = 6u;
const float WORLD_GI_CELL_SIZE = 32.0;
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
	ivec3 rem = worldCell % WORLD_GI_SIZE;
	return rem + ivec3(lessThan(rem, ivec3(0))) * WORLD_GI_SIZE;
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
