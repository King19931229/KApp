#include "public.h"
#include "voxel/clipmap/voxel_clipmap_common.h"

#extension GL_ARB_shader_image_load_store : require
#extension GL_EXT_shader_image_load_formatted : require

layout(location = 0) in GeometryOut
{
	vec3 wsPosition;
	vec3 position;
	vec3 normal;
	vec2 texCoord;
	flat vec4 triangleAABB;
	flat vec3[3] trianglePosW;
} In;

layout (location = 0) out vec4 fragColor;
/*layout (pixel_center_integer)*/ in vec4 gl_FragCoord;

layout(binding = BINDING_TEXTURE12) uniform sampler2D diffuseMap;
layout(binding = BINDING_TEXTURE13) uniform sampler2D opacityMap;
layout(binding = BINDING_TEXTURE14) uniform sampler2D emissiveMap;

layout(binding = BINDING_TEXTURE3, r32ui) uniform volatile uimage3D voxelAlbedo;
layout(binding = BINDING_TEXTURE4, r32ui) uniform volatile uimage3D voxelNormal;
layout(binding = BINDING_TEXTURE5, r32ui) uniform volatile uimage3D voxelEmission;
layout(binding = BINDING_TEXTURE6, rgba8) uniform writeonly image3D voxelVisibility;
layout(binding = BINDING_TEXTURE7, r8) uniform image3D staticVoxelFlag;

#if 0
uniform struct Material
{
	vec3 diffuse;
	vec3 emissive;
} material;
#endif

layout(binding = BINDING_OBJECT)
uniform Object_DYN_UNIFORM
{
	mat4 model;
	vec4 baseColorFactor;
	vec4 emissiveFactor;
	uint level;
	uint srgbToLinear;
	uint emissiveSrgbToLinear;
	uint pad0;
} object;

#define IMAGE_ATOMIC_RGBA_AVG_DECL(grid)\
void imageAtomicRGBA8Avg__##grid(ivec3 coords, vec4 value)\
{\
	value.rgb *= 255.0;\
	uint previous = 0u;\
	for (;;)\
	{\
		vec4 stored = convRGBA8ToVec4(previous);\
		float count = stored.a + 1.0;\
		vec4 average = vec4((stored.rgb * stored.a + value.rgb) / count, min(count, 255.0));\
		uint next = convVec4ToRGBA8(average);\
		uint observed = imageAtomicCompSwap(grid, coords, previous, next);\
		if (observed == previous) break;\
		previous = observed;\
	}\
}

IMAGE_ATOMIC_RGBA_AVG_DECL(voxelAlbedo);
IMAGE_ATOMIC_RGBA_AVG_DECL(voxelNormal);
IMAGE_ATOMIC_RGBA_AVG_DECL(voxelEmission);

#define IMAGE_ATOMIC_RGBA_AVG_CALL(grid, coords, value) imageAtomicRGBA8Avg__##grid(coords, value)

void main()
{
	if( In.position.x < In.triangleAABB.x || In.position.y < In.triangleAABB.y || 
		In.position.x > In.triangleAABB.z || In.position.y > In.triangleAABB.w )
	{
		discard;
	}

	const float voxelSize = voxel_clipmap.region_min_and_voxelsize[object.level].w;

	if (!IntersectsTriangle(In.wsPosition, voxelSize, In.trianglePosW))
		discard;

	if (!InsideUpdateRegion(In.wsPosition, object.level))
		discard;

	// writing coords position
	ivec3 position = WorldPositionToImageCoord(In.wsPosition, object.level, 0);

	// fragment albedo
	vec4 albedo = texture(diffuseMap, In.texCoord.xy);
#if 0
	float opacity = min(albedo.a, texture(opacityMap, In.texCoord.xy).r);
#else
	float opacity = 1.0;
#endif

	// alpha cutoff
	if(opacity > 0.0f)
	{
		// Match BasePass MaterialSRGBToLinear: decode UNORM sRGB diffuse textures to linear space.
		if (object.srgbToLinear != 0u)
		{
			albedo.rgb = pow(max(albedo.rgb, vec3(0.0)), vec3(2.2));
		}
		albedo.rgb *= max(object.baseColorFactor.rgb, vec3(0.0));
		// premultiplied alpha
		albedo.rgb *= opacity;
		albedo.a = 1.0f;
		// HDR emission value (sRGB->Linear decode + emissiveFactor + invertible HDR encode)
		vec3 emissiveLinear = texture(emissiveMap, In.texCoord.xy).rgb;
		if (object.emissiveSrgbToLinear != 0u)
		{
			emissiveLinear = pow(max(emissiveLinear, vec3(0.0)), vec3(2.2));
		}
		emissiveLinear *= max(object.emissiveFactor.rgb, vec3(0.0));
		vec4 emissive = vec4(EncodeVoxelEmissiveHDR(emissiveLinear), 1.0f);
		// bring normal to 0-1 range
		vec4 normal = vec4(EncodeNormal(normalize(In.normal)), 1.0f);
		// average normal per fragments sorrounding the voxel volume
		IMAGE_ATOMIC_RGBA_AVG_CALL(voxelNormal, position, normal);
		// average albedo per fragments sorrounding the voxel volume
		IMAGE_ATOMIC_RGBA_AVG_CALL(voxelAlbedo, position, albedo);
		// average emission per fragments sorrounding the voxel volume
		IMAGE_ATOMIC_RGBA_AVG_CALL(voxelEmission, position, emissive);

		// store the visibility into the alpha channel
		for (uint face = 0; face < 6; ++face)
		{
			imageStore(voxelVisibility, position + GetFaceOffset(face), vec4(1));
		}

		// doing a static flagging pass for static geometry voxelization
		if (storeVisibility == 1)
		{
			imageStore(staticVoxelFlag, position, vec4(1.0));
		}
	}
}