#include "public.h"
#include "voxel/svo/voxel_common.h"

#extension GL_ARB_shader_image_load_store : require
#extension GL_EXT_shader_image_load_formatted : require

layout(location = 0) in GeometryOut
{
	vec3 wsPosition;
	vec3 position;
	vec3 normal;
	vec2 texCoord;
	flat vec4 triangleAABB;
} In;

layout (location = 0) out vec4 fragColor;
/*layout (pixel_center_integer)*/ in vec4 gl_FragCoord;

layout(binding = BINDING_TEXTURE12) uniform sampler2D diffuseMap;
layout(binding = BINDING_TEXTURE13) uniform sampler2D opacityMap;
layout(binding = BINDING_TEXTURE14) uniform sampler2D emissiveMap;

layout(binding = BINDING_TEXTURE3, r32ui) uniform volatile uimage3D voxelAlbedo;
layout(binding = BINDING_TEXTURE4, r32ui) uniform volatile uimage3D voxelNormal;
layout(binding = BINDING_TEXTURE5, r32ui) uniform volatile uimage3D voxelEmission;
layout(binding = BINDING_TEXTURE6, r8) uniform image3D staticVoxelFlag;

layout(binding = BINDING_OBJECT)
uniform Object_DYN_UNIFORM
{
	mat4 model;
	vec4 baseColorFactor;
	vec4 emissiveFactor;
	uint srgbToLinear;
	uint emissiveSrgbToLinear;
	uint pad0;
	uint pad1;
}object;

#if 0
uniform struct Material
{
	vec3 diffuse;
	vec3 emissive;
} material;
#endif

#define IMAGE_ATOMIC_RGBA_AVG_DECL(grid)\
void imageAtomicRGBA8Avg__##grid(ivec3 coords, vec4 value)\
{\
	value.rgb *= 255.0;\
	uint newVal = convVec4ToRGBA8(value);\
	uint prevStoredVal = 0;\
	uint curStoredVal;\
	uint numIterations = 0;\
\
	while((curStoredVal = imageAtomicCompSwap(grid, coords, prevStoredVal, newVal))\
			!= prevStoredVal\
			&& numIterations < 4)\
	{\
		prevStoredVal = curStoredVal;\
		vec4 rval = convRGBA8ToVec4(curStoredVal);\
		rval.rgb = (rval.rgb * rval.a);\
		vec4 curValF = rval + value;\
		curValF.rgb /= curValF.a;\
		newVal = convVec4ToRGBA8(curValF);\
\
		++numIterations;\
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

	// writing coords position
	ivec3 position = ivec3(In.wsPosition);
	// fragment albedo
	vec4 albedo = texture(diffuseMap, In.texCoord.xy);
#if 0
	float opacity = min(albedo.a, texture(opacityMap, In.texCoord.xy).r);
#else
	float opacity = 1.0;
#endif

	if (storeVisibility == 0)
	{
		bool isStatic = imageLoad(staticVoxelFlag, position).r > 0.0f;
		// force condition so writing is canceled
		if(isStatic) opacity = 0.0f;
	}

	// alpha cutoff
	if(opacity > 0.0f)
	{
		// Match BasePass sRGB->Linear decode for UNORM diffuse textures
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

		// doing a static flagging pass for static geometry voxelization
		if (storeVisibility == 1)
		{
			imageStore(staticVoxelFlag, position, vec4(1.0));
		}
	}
}