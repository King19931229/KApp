#ifndef MATERIAL_TYPES_H
#define MATERIAL_TYPES_H

#define MATERIAL_SAMPLE_MODE_GRADIENT     0u
#define MATERIAL_SAMPLE_MODE_EXPLICIT_LOD 1u

#define MATERIAL_MANUAL_SRGB 1
#define MATERIAL_SRGB_FAST_APPROXIMATION 1

const float MATERIAL_MIN_ROUGHNESS   = 0.03;
const float MATERIAL_MIN_REFLECTANCE = 0.04;
const float MATERIAL_EPSILON         = 1e-6;

struct MaterialEvalInput
{
	vec3 worldPos;
	vec3 geometricNormal;
	vec3 shadingNormal;
	vec3 tangent;
	vec3 bitangent;
	vec2 uv;
	bool frontFacing;
	bool hasTangentBasis;
	uint materialID;
};

struct MaterialSampleContext
{
	vec2 uvDx;
	vec2 uvDy;
	float explicitLod;
	uint samplingMode;
};

struct MaterialSurface
{
	vec3 baseColor;
	vec3 normal;
	vec3 emissive;
	float metallic;
	float roughness;
	float ao;
	float opacity;
};

struct MaterialPBRParameters
{
	vec4 baseColorFactor;
	vec4 emissiveFactor;
	vec4 specularFactor;
	float metallicFactor;
	float roughnessFactor;
	float alphaMask;
	float alphaMaskCutoff;
	bool isSpecularGlossiness;
};

struct MaterialTextureSamples
{
	vec4 diffuseSample;
	vec4 normalSample;
	vec4 metalRoughnessOrSpecGlossSample;
	vec4 emissiveSample;
	vec4 aoSample;
	bool hasDiffuse;
	bool diffuseAlreadyLinear;
	bool hasNormal;
	bool hasMetalRoughnessOrSpecGloss;
	bool specGlossAlreadyLinear;
	bool hasEmissive;
	bool emissiveAlreadyLinear;
	bool hasAO;
};

// KMaterialNormalEncoding. All normal samplers return tangent-space XYZ
// stored in [0,1]. Preserve the filtered length of native XYZ for specular AA.
vec4 MaterialDecodeNormalTexture(vec4 texel, uint encoding)
{
	if (encoding == 0u) return texel;
	vec2 xy = encoding == 1u ? texel.ra : texel.rg;
	if (encoding != 3u) xy = xy * 2.0 - 1.0;
	float len2 = dot(xy, xy);
	// Compression can place a grazing normal slightly outside the unit disk.
	xy *= inversesqrt(max(1.0, len2));
	float z = sqrt(max(0.0, 1.0 - len2));
	return vec4(vec3(xy, z) * 0.5 + 0.5, 1.0);
}

float MaterialConvertMetallic(vec3 diffuse, vec3 specular, float maxSpecular)
{
	float perceivedDiffuse = sqrt(0.299 * diffuse.r * diffuse.r + 0.587 * diffuse.g * diffuse.g + 0.114 * diffuse.b * diffuse.b);
	float perceivedSpecular = sqrt(0.299 * specular.r * specular.r + 0.587 * specular.g * specular.g + 0.114 * specular.b * specular.b);
	if (perceivedSpecular < MATERIAL_MIN_REFLECTANCE)
	{
		return 0.0;
	}
	float a = MATERIAL_MIN_REFLECTANCE;
	float b = perceivedDiffuse * (1.0 - maxSpecular) / (1.0 - MATERIAL_MIN_REFLECTANCE) + perceivedSpecular - 2.0 * MATERIAL_MIN_REFLECTANCE;
	float c = MATERIAL_MIN_REFLECTANCE - perceivedSpecular;
	float D = max(b * b - 4.0 * a * c, 0.0);
	return clamp((-b + sqrt(D)) / (2.0 * a), 0.0, 1.0);
}

vec4 MaterialSRGBToLinear(vec4 srgbIn, bool alreadyDecoded)
{
#if MATERIAL_MANUAL_SRGB
	if (alreadyDecoded)
	{
		return srgbIn;
	}
#ifdef MATERIAL_SRGB_FAST_APPROXIMATION
	vec3 linOut = pow(srgbIn.xyz, vec3(2.2));
#else
	vec3 bLess = step(vec3(0.04045), srgbIn.xyz);
	vec3 linOut = mix(srgbIn.xyz / vec3(12.92), pow((srgbIn.xyz + vec3(0.055)) / vec3(1.055), vec3(2.4)), bLess);
#endif
	return vec4(linOut, srgbIn.w);
#else
	return srgbIn;
#endif
}

MaterialSampleContext MakeExplicitLodSampleContext(float lod)
{
	MaterialSampleContext ctx;
	ctx.uvDx = vec2(0.0);
	ctx.uvDy = vec2(0.0);
	ctx.explicitLod = lod;
	ctx.samplingMode = MATERIAL_SAMPLE_MODE_EXPLICIT_LOD;
	return ctx;
}

MaterialSampleContext MakeGradientSampleContext(vec2 uvDx, vec2 uvDy)
{
	MaterialSampleContext ctx;
	ctx.uvDx = uvDx;
	ctx.uvDy = uvDy;
	ctx.explicitLod = 0.0;
	ctx.samplingMode = MATERIAL_SAMPLE_MODE_GRADIENT;
	return ctx;
}

#endif
