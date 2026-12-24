#ifndef LIGHTING_EVALUATE_H
#define LIGHTING_EVALUATE_H

#ifndef PUBLIC_H
const float PI = 3.14159265f;
#endif

#ifndef CUBEMAP_UVW
#define CUBEMAP_UVW(uvw) vec3(-uvw.x, -uvw.y, -uvw.z)
#endif

#include "shading/shading_public.h"
#include "material/material_types.h"
#include "pbr.h"

struct LightingInputs
{
	vec3 sunDirection;          // Normalized direction toward the sun: normalize(-sunLightDir)
	vec3 sunRadiance;           // Incident directional light radiance (deferred.frag default: vec3(1.0))
	float sunVisibility;        // [0, 1] visibility of direct sunlight
	vec3 diffuseIrradiance;     // Pre-sampled diffuse irradiance along surface normal
	vec3 prefilteredRadiance;   // Pre-sampled specular environment radiance (or reflection-mixed radiance in Raster)
	vec2 integratedBRDF;        // Pre-sampled split-sum BRDF LUT at (NdotV, roughness)
	vec3 indirectGI;            // Optional indirect GI term (giMask in Raster, vec3(0.0) in RT MVP)
	float ao;                   // Combined ambient occlusion
	float iblDiffuseFactor;     // Diffuse IBL weight matching deferred.frag (default: IBL_FACTOR)
};

struct DirectLightEval
{
	vec3 diffuse;               // Diffuse BRDF term (before radiance * NdotL)
	vec3 specular;              // Specular BRDF term (before radiance * NdotL)
	vec3 unshadowedLo;          // (diffuse + specular) * radiance * NdotL
	vec3 shadowedLo;            // unshadowedLo * visibility
	float NdotL;
	float NdotV;
	float VdotH;
	float NDF;
	float G;
	vec3 F;
};

struct IBLEval
{
	vec3 diffuseIBL;            // diffuseIrradiance * baseColor
	vec3 specularIBL;           // prefilteredRadiance * (F * envBRDF.x + envBRDF.y)
	vec3 ambient;               // iblDiffuseFactor * kD * diffuseIBL + specularIBL
	vec3 kS;
	vec3 kD;
};

struct SurfaceLightingResult
{
	DirectLightEval direct;
	IBLEval ibl;
	vec3 ambientAO;             // ibl.ambient * ao
	vec3 indirectAO;            // indirectGI * ao
	vec3 totalRadiance;         // direct.shadowedLo + indirectAO + emissive + ambientAO
};

// Compute-safe version of TextureCubeFixed using explicit LOD (no implicit derivatives).
vec4 TextureCubeFixedLod(const in samplerCube tex, in vec3 P, float lod)
{
	vec3 absP = abs(P);
	vec3 mask = step(absP.xyz, max(absP.yzx, absP.zxy));
	vec2 cubeResolution = max(vec2(textureSize(tex, 0)), vec2(2.0));
	vec3 scale = vec3(cubeResolution.x / (cubeResolution.x - 1.0), cubeResolution.y / (cubeResolution.y - 1.0), 1.0);
	P *= mix(scale, vec3(1.0), mask);
	return textureLod(tex, P, lod);
}

DirectLightEval EvaluateDirectLightDetailed(
	MaterialSurface material,
	vec3 N,
	vec3 V,
	vec3 L,
	vec3 incidentRadiance,
	float visibility)
{
	DirectLightEval result;

	float NdotL = max(dot(N, L), 0.0);
	float NdotV = max(dot(N, V), 0.0);

	vec3 F0 = mix(vec3(0.04), material.baseColor, material.metallic);

	vec3 halfSum = V + L;
	float halfLenSq = dot(halfSum, halfSum);
	vec3 H = (halfLenSq > 1e-12) ? (halfSum * inversesqrt(halfLenSq)) : N;
	float VdotH = max(dot(V, H), 0.0);

	float alpha = material.roughness * material.roughness;
	float NDF = DistributionGGX(N, H, alpha);
	// GeometrySmithGGXJoint returns pure G1(V) * G1(L); denominator still divides by 4 * NdotV * NdotL.
	float G = GeometrySmithGGXJoint(N, V, L, alpha);
	vec3 F = FresnelSchlick(VdotH, F0);

	vec3 numerator = NDF * G * F;
	float denominator = 4.0 * NdotV * NdotL;
	vec3 diffuseLight = (vec3(1.0) - F) * (1.0 - material.metallic) * material.baseColor / PI;
	vec3 specularLight = numerator / max(denominator, 0.001);

	vec3 unshadowedLo = (diffuseLight + specularLight) * incidentRadiance * NdotL;

	result.diffuse = diffuseLight;
	result.specular = specularLight;
	result.unshadowedLo = unshadowedLo;
	result.shadowedLo = unshadowedLo * visibility;
	result.NdotL = NdotL;
	result.NdotV = NdotV;
	result.VdotH = VdotH;
	result.NDF = NDF;
	result.G = G;
	result.F = F;
	return result;
}

vec3 EvaluateDirectLight(
	MaterialSurface material,
	vec3 N,
	vec3 V,
	vec3 L,
	vec3 incidentRadiance,
	float visibility)
{
	return EvaluateDirectLightDetailed(material, N, V, L, incidentRadiance, visibility).shadowedLo;
}

// Algebraic-cancelled per-pixel PBR invariants (matches EvaluateDirectLightDetailed):
// 4*NdotV*NdotL in Cook-Torrance cancels (2*NdotV)*(2*NdotL) in Smith-GGX -> 3 divisions collapsed to 1.
struct SurfacePBRPrecomp
{
	vec3  F0;
	vec3  oneMinusF0;
	vec3  diffuseScale;  // (1.0 - metallic) * baseColor / PI
	float nv;
	float a2;
	float a2Minus1;
	float oneMinusA2;
	float specPrefactor; // (a2 / PI) / (nv + sqrt(nv*nv*(1-a2) + a2))
};

SurfacePBRPrecomp BuildSurfacePBRPrecomp(vec3 baseColor, float metallic, float roughness, float NdotV)
{
	SurfacePBRPrecomp pre;
	pre.F0 = mix(vec3(0.04), baseColor, metallic);
	pre.oneMinusF0 = vec3(1.0) - pre.F0;
	pre.diffuseScale = (1.0 - metallic) * baseColor * (1.0 / PI);
	float alpha = roughness * roughness;
	pre.a2 = max(alpha * alpha, MEDIUMP_FLT_MIN);
	pre.a2Minus1 = pre.a2 - 1.0;
	pre.oneMinusA2 = 1.0 - pre.a2;
	pre.nv = max(NdotV, MEDIUMP_FLT_MIN);
	float visV = pre.nv + sqrt(pre.nv * pre.nv * pre.oneMinusA2 + pre.a2);
	pre.specPrefactor = (pre.a2 * (1.0 / PI)) / visV;
	return pre;
}

vec3 EvaluateDirectLightFast(const in SurfacePBRPrecomp pre, vec3 N, vec3 V, vec3 L, float NdotL, vec3 radiance)
{
	vec3 halfSum = V + L;
	float halfLenSq = dot(halfSum, halfSum);
	vec3 H = (halfLenSq > 1e-12) ? (halfSum * inversesqrt(halfLenSq)) : N;

	float NdotH = max(dot(N, H), MEDIUMP_FLT_MIN);
	float VdotH = max(dot(V, H), 0.0);

	float nl = max(NdotL, MEDIUMP_FLT_MIN);
	float dDenom = NdotH * NdotH * pre.a2Minus1 + 1.0;
	float visL = nl + sqrt(nl * nl * pre.oneMinusA2 + pre.a2);
	float grazingScale = min(4000.0 * pre.nv * nl, 1.0);
	float specScale = (pre.specPrefactor * grazingScale) / max(dDenom * dDenom * visL, 1e-20);

	float om = max(1.0 - VdotH, 0.0);
	float om2 = om * om;
	float om5 = om2 * om2 * om;
	vec3 F = pre.F0 + pre.oneMinusF0 * om5;

	return ((vec3(1.0) - F) * pre.diffuseScale + F * specScale) * (radiance * NdotL);
}

IBLEval EvaluateIBLDetailed(
	MaterialSurface material,
	vec3 N,
	vec3 V,
	vec3 diffuseIrradiance,
	vec3 prefilteredRadiance,
	vec2 integratedBRDF,
	float iblDiffuseFactor)
{
	IBLEval result;

	float NdotV = max(dot(N, V), 0.0);
	vec3 F0 = mix(vec3(0.04), material.baseColor, material.metallic);
	vec3 F = FresnelSchlickRoughness(NdotV, F0, material.roughness);

	vec3 kS = F;
	vec3 kD = (vec3(1.0) - kS) * (1.0 - material.metallic);

	vec3 diffuseIBL = diffuseIrradiance * material.baseColor;
	vec3 specularIBL = prefilteredRadiance * (F * integratedBRDF.x + integratedBRDF.y);
	vec3 ambient = iblDiffuseFactor * kD * diffuseIBL + specularIBL;

	result.diffuseIBL = diffuseIBL;
	result.specularIBL = specularIBL;
	result.ambient = ambient;
	result.kS = kS;
	result.kD = kD;
	return result;
}

vec3 EvaluateIBL(
	MaterialSurface material,
	vec3 N,
	vec3 V,
	vec3 diffuseIrradiance,
	vec3 prefilteredRadiance,
	vec2 integratedBRDF)
{
	return EvaluateIBLDetailed(
		material, N, V, diffuseIrradiance, prefilteredRadiance, integratedBRDF,
		IBL_FACTOR).ambient;
}

SurfaceLightingResult EvaluateSurfaceLightingDetailed(
	MaterialSurface material,
	vec3 viewDir,
	LightingInputs lighting)
{
	SurfaceLightingResult result;

	vec3 N = normalize(material.normal);
	vec3 V = normalize(viewDir);
	vec3 L = normalize(lighting.sunDirection);

	result.ibl = EvaluateIBLDetailed(
		material,
		N,
		V,
		lighting.diffuseIrradiance,
		lighting.prefilteredRadiance,
		lighting.integratedBRDF,
		lighting.iblDiffuseFactor);

	result.direct = EvaluateDirectLightDetailed(
		material,
		N,
		V,
		L,
		lighting.sunRadiance,
		lighting.sunVisibility);

	result.ambientAO = result.ibl.ambient * lighting.ao;
	result.indirectAO = lighting.indirectGI * (1.0 - material.metallic) * lighting.ao;
	result.totalRadiance = result.direct.shadowedLo + result.indirectAO + material.emissive + result.ambientAO;
	return result;
}

vec3 EvaluateSurfaceLighting(
	MaterialSurface material,
	vec3 viewDir,
	LightingInputs lighting)
{
	return EvaluateSurfaceLightingDetailed(material, viewDir, lighting).totalRadiance;
}

#endif
