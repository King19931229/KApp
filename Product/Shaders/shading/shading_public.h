#ifndef SHADING_PUBLIC_H
#define SHADING_PUBLIC_H

#define DRD_NONE 0u
#define DRD_ALBEDO 1u
#define DRD_NORMAL 2u
#define DRD_METAL 3u
#define DRD_ROUGHNESS 4u
#define DRD_AO 5u
#define DRD_EMISSIVE 6u
#define DRD_IBL_DIFFUSE 7u
#define DRD_IBL_SPECULAR 8u
#define DRD_IBL 9u
#define DRD_DIRECTLIGHT_DIFFUSE 10u
#define DRD_DIRECTLIGHT_SPECULAR 11u
#define DRD_DIRECTLIGHT 12u
#define DRD_NOV 13u
#define DRD_NOL 14u
#define DRD_VOH 15u
#define DRD_NDF 16u
#define DRD_G 17u
#define DRD_F 18u
#define DRD_KS 19u
#define DRD_KD 20u
#define DRD_DIRECT 21u
#define DRD_INDIRECT 22u
#define DRD_SCATTERING 23u
#define DRD_MOTION 24u
#define DRD_LIGHT_HEATMAP 25u

#define IBL_FACTOR 0.1

vec3 EvaluateLightHeatmapColor(uint count)
{
	if (count == 0u)
	{
		return vec3(0.03, 0.05, 0.14);
	}
	float t = clamp(float(count) / 32.0, 0.0, 1.0);
	vec3 c0 = vec3(0.05, 0.35, 0.95);
	vec3 c1 = vec3(0.05, 0.90, 0.40);
	vec3 c2 = vec3(1.00, 0.85, 0.05);
	vec3 c3 = vec3(1.00, 0.12, 0.05);
	vec3 col = (t < 0.33) ? mix(c0, c1, t * 3.0)
	         : (t < 0.66) ? mix(c1, c2, (t - 0.33) * 3.0)
	         : mix(c2, c3, (t - 0.66) * 3.0);
	if (count > 48u)
	{
		col = mix(col, vec3(1.0, 0.3, 1.0), clamp(float(count - 48u) / 48.0, 0.0, 1.0));
	}
	return col;
}

#endif