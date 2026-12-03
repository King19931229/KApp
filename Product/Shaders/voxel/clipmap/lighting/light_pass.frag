#include "public.h"
#include "voxel/clipmap/voxel_clipmap_common.h"
#include "interleave_mapping.h"
#include "shading/gbuffer.h"

layout(location = 0) out vec4 fragColor;

layout(location = 0) in vec2 screenCoord;

layout(binding = VOXEL_CLIPMAP_BINDING_GBUFFER_RT0) uniform sampler2D gbuffer0;
layout(binding = VOXEL_CLIPMAP_BINDING_GBUFFER_RT1) uniform sampler2D gbuffer1;
layout(binding = VOXEL_CLIPMAP_BINDING_GBUFFER_RT2) uniform sampler2D gbuffer2;
layout(binding = VOXEL_CLIPMAP_BINDING_GBUFFER_RT3) uniform sampler2D gbuffer3;

layout(binding = VOXEL_CLIPMAP_BINDING_VISIBILITY) uniform sampler3D voxelVisibility;
layout(binding = VOXEL_CLIPMAP_BINDING_RADIANCE) uniform sampler3D voxelRadiance;

#define GI_BACKEND 1
#define GI_USE_EXTERNAL_RESOURCES
#include "voxel/gi_query.h"

vec3 clipCenter = (voxel_clipmap.region_min_and_voxelsize[0].xyz + voxel_clipmap.region_max_and_extent[0].xyz) * 0.5;
vec4 cameraPosition = camera.viewInv * vec4(0.0, 0.0, 0.0, 1.0);

float baseExtent = voxel_clipmap.region_max_and_extent[0].w;
float baseVoxelSize = voxel_clipmap.region_min_and_voxelsize[0].w;
float lastVoxelSize = voxel_clipmap.region_min_and_voxelsize[levelCount - 1].w;
float lastExtent = voxel_clipmap.region_max_and_extent[levelCount - 1].w;

vec3 lastRegionMin = voxel_clipmap.region_min_and_voxelsize[levelCount - 1].xyz;
vec3 lastRegionMax = voxel_clipmap.region_max_and_extent[levelCount - 1].xyz;

vec2 texCoord = screenCoord;

const ivec2 blockSize = ivec2(2, 3);
const ivec2 splitSize = ivec2(4, 4);

layout(binding = BINDING_OBJECT)
uniform Object_DYN_UNIFORM
{
	ivec4 params;
} object;

ivec2 texSize = object.params.xy;
bool useInterleave = object.params.z != 0;

bool IntersectRayWithWorldAABB(vec3 ro, vec3 rd, out float enter, out float leave)
{
	vec3 tempMin = (lastRegionMin - ro) / rd; 
	vec3 tempMax = (lastRegionMax - ro) / rd;

	vec3 v3Max = max (tempMax, tempMin);
	vec3 v3Min = min (tempMax, tempMin);

	leave = min (v3Max.x, min (v3Max.y, v3Max.z));
	enter = max (max (v3Min.x, 0.0), max (v3Min.y, v3Min.z));    

	return leave > enter;
}

float TraceShadowCone(vec3 position, vec3 direction, float aperture, float maxTracingDistance) 
{
	bool hardShadows = false;

	if(coneShadowTolerance == 1.0f) { hardShadows = true; }

	// directional dominat axis
	uvec3 visibleFace;
	visibleFace.x = (direction.x < 0.0) ? 0 : 1;
	visibleFace.y = (direction.y < 0.0) ? 2 : 3;
	visibleFace.z = (direction.z < 0.0) ? 4 : 5;

	float startLevel = GI_ClipmapMinLevel(clipCenter, position);

	// weight per axis for aniso sampling
	vec3 weight = direction * direction;
	// move further to avoid self collision
	float dst = baseVoxelSize * exp2(startLevel);;
	vec3 startPosition = position + direction * dst;

	// final results
	float visibility = 0.0f;
	vec4 anisoSample = vec4(0.0f);
	float k = exp2(7.0f * coneShadowTolerance);
	// cone will only trace the needed distance
	float maxDistance = lastExtent * maxTracingDistance;
	// out of boundaries check
	float enter = 0.0; float leave = 0.0;

	if(!IntersectRayWithWorldAABB(position, direction, enter, leave))
	{
		visibility = 1.0f;
	}

	float c = lastVoxelSize * 0.5; // Error correction constant
	vec3 correctedRegionMin = lastRegionMin + c;
	vec3 correctedRegionMax = lastRegionMax - c;

	while(visibility < 1.0f && dst <= maxDistance)
	{
		vec3 conePosition = startPosition + direction * dst;

		// outisde bounds
		if (checkBoundaries > 0 && (conePosition.x < correctedRegionMin.x || conePosition.y < correctedRegionMin.y || conePosition.z < correctedRegionMin.z
			|| conePosition.x >= correctedRegionMax.x || conePosition.y >= correctedRegionMax.y || conePosition.z >= correctedRegionMax.z))
		{
			break;
		}

		// cone expansion and respective mip level based on diameter
		float diameter = 2.0f * aperture * dst;

		float distanceToCenter = distance(clipCenter.xyz, conePosition);
		float minLevel = ceil(log2(distanceToCenter * 2 / baseExtent));

		float mipLevel = log2(diameter / baseVoxelSize);
		mipLevel = min(max(max(mipLevel, startLevel), minLevel), levelCount - 1);

		// aniso sampling
		anisoSample = GI_SampleClipmapLinearly(conePosition, mipLevel, visibleFace, weight);

		// hard shadows exit as soon cone hits something
		if(hardShadows && anisoSample.a > EPSILON) { return 0.0f; }  
		// accumulate
		visibility += (1.0f - visibility) * anisoSample.a * k;
		// move further into volume
		dst += diameter * samplingFactor;
	}

	return 1.0f - visibility;
}

float Visibility(vec3 position)
{
	return 1.0;
}

vec3 Ambient(Light light, vec3 albedo)
{
	return max(albedo * light.ambient, 0.0f);
}

vec3 BRDF(Light light, vec3 N, vec3 X, vec3 ka, vec4 ks)
{
	// common variables
	vec3 L = light.direction;
	vec3 V = normalize(cameraPosition.xyz / cameraPosition.w - X);
	vec3 H = normalize(V + L);
	// compute dot procuts
	float dotNL = max(dot(N, L), 0.0f);
	float dotNH = max(dot(N, H), 0.0f);
	float dotLH = max(dot(L, H), 0.0f);
	// decode specular power
	float spec = exp2(11.0f * ks.a + 1.0f);
	// emulate fresnel effect
	vec3 fresnel = ks.rgb + (vec3(1.0f) - ks.rgb) * pow(1.0f - dotLH, 5.0f);
	// specular factor
	float blinnPhong = pow(dotNH, spec);
	// energy conservation, aprox normalization factor
	blinnPhong *= spec * 0.0397f + 0.3183f;
	// specular term
	vec3 specular = ks.rgb * light.specular * blinnPhong * fresnel;
	// diffuse term
	vec3 diffuse = ka.rgb * light.diffuse;
	// return composition
	return (diffuse + specular) * dotNL;
}

vec3 CalculateDirectional(Light light, vec3 normal, vec3 position, vec3 albedo, vec4 specular)
{
	float visibility = 1.0f;

	if(light.shadowingMethod == 1)
	{
		visibility = Visibility(position);
	}
	else if(light.shadowingMethod == 2)
	{
		visibility = max(0.0f, TraceShadowCone(position, light.direction, coneShadowAperture, 1.0f));
	}
	else if(light.shadowingMethod == 3)
	{
	}

	if(visibility <= 0.0f) return vec3(0.0f);  

	return BRDF(light, normal, position, albedo, specular) * visibility;
}

vec3 CalculatePoint(Light light, vec3 normal, vec3 position, vec3 albedo, vec4 specular)
{
	light.direction = light.position - position;
	float d = length(light.direction);
	light.direction = normalize(light.direction);
	float falloff = 1.0f / (light.attenuation.constant + light.attenuation.linear * d
					+ light.attenuation.quadratic * d * d + 1.0f);

	if(falloff <= 0.0f) return vec3(0.0f);

	float visibility = 1.0f;

	if(light.shadowingMethod == 2)
	{
		visibility = max(0.0f, TraceShadowCone(position, light.direction, coneShadowAperture, d));
	}
	else if(light.shadowingMethod == 3)
	{
	} 

	if(visibility <= 0.0f) return vec3(0.0f);  

	return BRDF(light, normal, position, albedo, specular) * falloff * visibility;
}

vec3 CalculateSpot(Light light, vec3 normal, vec3 position, vec3 albedo, vec4 specular)
{
	vec3 spotDirection = light.direction;
	light.direction = normalize(light.position - position);
	float cosAngle = dot(-light.direction, spotDirection);

	// outside the cone
	if(cosAngle < light.angleOuterCone) { return vec3(0.0f); }

	// assuming they are passed as cos(angle)
	float innerMinusOuter = light.angleInnerCone - light.angleOuterCone;
	// spot light factor for smooth transition
	float spotMark = (cosAngle - light.angleOuterCone) / innerMinusOuter;
	float spotFalloff = smoothstep(0.0f, 1.0f, spotMark);

	if(spotFalloff <= 0.0f) return vec3(0.0f);

	float dst = distance(light.position, position);
	float falloff = 1.0f / (light.attenuation.constant + light.attenuation.linear * dst
					+ light.attenuation.quadratic * dst * dst + 1.0f);   

	if(falloff <= 0.0f) return vec3(0.0f);

	float visibility = 1.0f;

	if(light.shadowingMethod == 2)
	{
		visibility = max(0.0f, TraceShadowCone(position, light.direction, coneShadowAperture, dst));
	}
	else if(light.shadowingMethod == 3)
	{
	}

	if(visibility <= 0.0f) return vec3(0.0f); 

	return BRDF(light, normal, position, albedo, specular) * falloff * spotFalloff * visibility;
}

vec3 CalculateDirectLighting(vec3 position, vec3 normal, vec3 albedo, vec4 specular)
{
	// calculate directional lighting
	vec3 directLighting = vec3(0.0f);

	// calculate lighting for sun light
	{
		Light sunLight;
		sunLight.diffuse = vec3(1.0f);
		sunLight.ambient = vec3(0.001f);
		sunLight.specular = vec3(0.0f);
		sunLight.direction = -global.sunLightDirAndMaxPBRLod.xyz;
		sunLight.shadowingMethod = 3;
		directLighting = CalculateDirectional(sunLight, normal, position, albedo, specular);
		directLighting += Ambient(sunLight, albedo);
	}

#if 0
	// calculate lighting for directional lights
	for(int i = 0; i < lightTypeCount[0]; ++i)
	{
		directLighting += CalculateDirectional(directionalLight[i], normal, position, 
										 albedo, specular);
		directLighting += Ambient(directionalLight[i], albedo);
	}

	// calculate lighting for point lights
	for(int i = 0; i < lightTypeCount[1]; ++i)
	{
		directLighting += CalculatePoint(pointLight[i], normal, position, 
								   albedo, specular);
		directLighting += Ambient(pointLight[i], albedo);
	}

	// calculate lighting for spot lights
	for(int i = 0; i < lightTypeCount[2]; ++i) 
	{
		directLighting += CalculateSpot(spotLight[i], normal, position, 
								  albedo, specular);
		directLighting += Ambient(spotLight[i], albedo);
	}
#endif

	return directLighting;
}

vec4 CalculateIndirectLighting(vec3 position, vec3 normal, vec3 albedo, vec4 specular, bool ambientOcclusion, out float diffuseWeight)
{
	vec3 camPos = cameraPosition.xyz / cameraPosition.w;
	vec3 specularRadiance = vec3(0.0);

	if (any(greaterThan(specular.rgb, vec3(0.0))))
	{
		vec3 viewDirection = normalize(camPos - position);
		vec3 coneDirection = normalize(reflect(-viewDirection, normal));
		float aperture = clamp(tan(HALF_PI * (1.0 - specular.a)), 0.0174533, PI);
		specularRadiance = GI_BOUNCE_STRENGTH * GI_TraceCone(position, normal, coneDirection, aperture, camPos, false).rgb * specular.rgb;
	}

	int singleConeIndex = useInterleave ? int(BlockIndex(texCoord, blockSize, texSize)) : -1;
	vec4 diffuseResult = GI_EvaluateDiffuse(position, normal, albedo, camPos, ambientOcclusion, singleConeIndex, diffuseWeight);

	return vec4(diffuseResult.rgb + specularRadiance, diffuseResult.a);
}

void main()
{
	if (useInterleave)
		texCoord = InterleaveMappingWithSplit(texCoord, blockSize, splitSize, texSize);
	ivec2 coord = clamp(ivec2(texCoord * vec2(textureSize(gbuffer0, 0))), ivec2(0), textureSize(gbuffer0, 0) - 1);
	vec4 gbuffer0Data = texelFetch(gbuffer0, coord, 0);
	vec3 normal = DecodeNormal(gbuffer0Data);
	if (!ClipmapFinite(normal) || dot(normal, normal) < 1e-8)
	{
		fragColor = vec4(0.0);
		return;
	}
	vec3 position = DecodePosition(gbuffer0Data, texCoord);
	vec3 albedo = DecodeBaseColor(texelFetch(gbuffer2, coord, 0));
	if (!ClipmapFinite(position) || !ClipmapFinite(albedo))
	{
		fragColor = vec4(0.0);
		return;
	}
	float diffuseWeight;
	vec4 indirect = CalculateIndirectLighting(position, normalize(normal), albedo, vec4(0.0), false, diffuseWeight);
	fragColor = vec4(ClipmapFinite(indirect.rgb) ? max(indirect.rgb, vec3(0.0)) : vec3(0.0), diffuseWeight);
}