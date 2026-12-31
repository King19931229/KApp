#ifndef CLOUD_SHADOW_COMMON_H
#define CLOUD_SHADOW_COMMON_H

// Matches KVolumetricCloudShadowGPU byte-for-byte (80 bytes, 5 x vec4).
struct VolumetricCloudShadowParams
{
	vec4 shadowOriginAndInvDiam; // xyz = texel-snapped center (km), w = 1 / (2 * radiusKm)
	vec4 shadowRightAndWu;       // xyz = ortho right axis, w = worldUnitsPerKm
	vec4 shadowUpAndCamAlt;      // xyz = ortho up axis, w = cameraAltitudeKm
	vec4 shadowLightDirAndStr;   // xyz = clamped dir TO primary light, w = effectiveStrength (0 = bypass)
	vec4 shadowParams;           // x = softness, y = contrast, z = minFloor, w = marchSteps
};

// Shared world-space cloud shadow receiver evaluation (used by CSM static/dynamic masks & VolumetricFog).
// Zero-cost uniform bypass when clouds or cloud shadows are disabled (shadowLightDirAndStr.w == 0).
float SampleCloudShadowMap(sampler2D cloudShadowTex, VolumetricCloudShadowParams cs, vec3 worldPos)
{
	float strength = cs.shadowLightDirAndStr.w;
	if (strength <= 1e-4)
	{
		return 1.0;
	}

	float wu = max(cs.shadowRightAndWu.w, 1.0);
	vec3 pKm = vec3(worldPos.x / wu, cs.shadowUpAndCamAlt.w + max(worldPos.y, 0.0) / wu, worldPos.z / wu);
	vec3 rel = pKm - cs.shadowOriginAndInvDiam.xyz;

	float u = dot(rel, cs.shadowRightAndWu.xyz) * cs.shadowOriginAndInvDiam.w + 0.5;
	float v = dot(rel, cs.shadowUpAndCamAlt.xyz) * cs.shadowOriginAndInvDiam.w + 0.5;
	if (u <= 0.0 || u >= 1.0 || v <= 0.0 || v >= 1.0)
	{
		return 1.0;
	}

	vec2 sampleRG = textureLod(cloudShadowTex, vec2(u, v), 0.0).rg;
	float trans = clamp(sampleRG.r, 0.0, 1.0);
	float cloudMeanAlongLight = sampleRG.g;
	float receiverAlongLight = dot(rel, cs.shadowLightDirAndStr.xyz);

	// High mountain peaks / aircraft sitting above the cloud column along the sun ray receive no cloud shadow
	float heightFade = smoothstep(cloudMeanAlongLight + 0.15, cloudMeanAlongLight - 0.35, receiverAlongLight);

	// Soft 10% border fade avoids rectangular shadow map cutoff on distant terrain
	float edge = min(min(u, 1.0 - u), min(v, 1.0 - v));
	float edgeFade = smoothstep(0.0, 0.10, edge);

	float shadowFloor = clamp(cs.shadowParams.z, 0.0, 0.95);
	float contrast = max(cs.shadowParams.y, 0.1);
	float shapedTrans = mix(shadowFloor, 1.0, (trans > 0.0) ? pow(trans, contrast) : 0.0);
	return mix(1.0, shapedTrans, strength * heightFade * edgeFade);
}

#endif
