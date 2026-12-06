#ifndef TAA_COMMON_H
#define TAA_COMMON_H
bool TaaFinite(float v) { return !isnan(v) && !isinf(v); }
bool TaaFinite(vec2 v) { return !any(isnan(v)) && !any(isinf(v)); }
bool TaaFinite(vec3 v) { return !any(isnan(v)) && !any(isinf(v)); }
bool TaaFinite(vec4 v) { return !any(isnan(v)) && !any(isinf(v)); }
vec3 TaaSafeColor(vec3 v) { return TaaFinite(v) ? clamp(v, vec3(0.0), vec3(65504.0)) : vec3(0.0); }
float TaaLuma(vec3 v) { return dot(v, vec3(0.2126, 0.7152, 0.0722)); }
float TaaMax3(vec3 v) { return max(v.r, max(v.g, v.b)); }
vec3 TaaTonemap(vec3 c)
{
	vec3 pos = max(c, vec3(0.0));
	return pos / (1.0 + TaaMax3(pos));
}
vec3 TaaInvTonemap(vec3 c)
{
	vec3 pos = max(c, vec3(0.0));
	return pos / max(1.0 - TaaMax3(pos), 1e-5);
}
vec3 TaaRGBToYCoCg(vec3 c)
{
	return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
vec3 TaaYCoCgToRGB(vec3 c) { return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
vec3 TaaClipHistory(vec3 history, vec3 lower, vec3 upper)
{
	vec3 center = 0.5 * (lower + upper);
	vec3 extent = max(0.5 * (upper - lower), vec3(1e-5));
	vec3 delta = history - center;
	vec3 normalized = abs(delta) / extent;
	float scale = max(max(normalized.x, normalized.y), normalized.z);
	return center + delta / max(scale, 1.0);
}
#endif
