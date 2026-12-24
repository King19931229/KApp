#include "public.h"
#include "shading/light_types.h"

layout(location = POSITION) in vec3 position;

layout(std430, binding = BINDING_SHADOW_ATLAS_DATA) readonly buffer ShadowAtlasDataBuffer
{
	GPUShadowTile shadowTiles[];
};

layout(binding = BINDING_OBJECT)
uniform Object_DYN_UNIFORM
{
	mat4 model;
	uint tileIndex;
	uvec3 pad;
} object;

void main()
{
	gl_Position = shadowTiles[object.tileIndex].lightViewProj * (object.model * vec4(position, 1.0));
}
