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

#include "material_vertex_code.h"
#ifdef KMAT_DISPLACEMENT
layout(location = NORMAL) in vec3 normal;
layout(location = TEXCOORD0) in vec2 texcoord0;
#endif

void main()
{
	vec3 localPosition = position;
#ifdef KMAT_DISPLACEMENT
	localPosition = KMatDisplace(position, normal, texcoord0, camera.temporalParameters.z);
#endif
	gl_Position = shadowTiles[object.tileIndex].lightViewProj * (object.model * vec4(localPosition, 1.0));
}
