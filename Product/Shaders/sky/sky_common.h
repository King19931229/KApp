#ifndef SKY_COMMON_H
#define SKY_COMMON_H

const float SKY_PI = 3.14159265358979323846;
const float SKY_TWO_PI = 6.28318530717958647692;
const float SKY_INV_PI = 0.31830988618379067154;
const float SKY_INV_TWO_PI = 0.15915494309189533577;

#ifndef CUBEMAP_UVW
#define CUBEMAP_UVW(uvw) vec3(-uvw.x, -uvw.y, -uvw.z)
#endif

// Matches Vulkan cubemap face order (+X, -X, +Y, -Y, +Z, -Z) and KPrefiterCubeMap basis.
vec3 CubeFaceUVToDir(uint face, vec2 uv)
{
	vec2 ndc = uv * 2.0 - 1.0;
	if (face == 0u) return normalize(vec3( 1.0,   -ndc.y, -ndc.x)); // +X
	if (face == 1u) return normalize(vec3(-1.0,   -ndc.y,  ndc.x)); // -X
	if (face == 2u) return normalize(vec3( ndc.x,  1.0,    ndc.y)); // +Y
	if (face == 3u) return normalize(vec3( ndc.x, -1.0,   -ndc.y)); // -Y
	if (face == 4u) return normalize(vec3( ndc.x, -ndc.y,  1.0));   // +Z
	return                 normalize(vec3(-ndc.x, -ndc.y, -1.0));   // -Z
}

// Engine samples cubemaps with CUBEMAP_UVW(worldDir) = -worldDir.
vec3 CubeDirToWorldDir(vec3 cubeDir)
{
	return -cubeDir;
}

vec3 RotateYaw(vec3 v, float yawRad)
{
	float c = cos(yawRad);
	float s = sin(yawRad);
	return vec3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

// World Y-up direction -> top-down equirectangular UV (v=0 zenith, v=1 nadir).
vec2 WorldDirToEquirectUV(vec3 dir)
{
	vec3 d = normalize(dir);
	float lon = (abs(d.x) + abs(d.z) > 1e-6) ? atan(d.z, d.x) : 0.0;
	float u = lon * SKY_INV_TWO_PI + 0.5;
	float v = acos(clamp(d.y, -1.0, 1.0)) * SKY_INV_PI;
	return vec2(u, v);
}

// Map world Y-up direction to 6-face index (0:+X, 1:-X, 2:+Y, 3:-Y, 4:+Z, 5:-Z) and top-down UV.
void WorldDirToSixFaceUV(vec3 dir, out uint face, out vec2 uv)
{
	vec3 ad = abs(dir);
	float ma;
	vec2 sc;
	if (ad.x >= ad.y && ad.x >= ad.z)
	{
		ma = max(ad.x, 1e-6);
		if (dir.x >= 0.0)
		{
			face = 0u;
			sc = vec2(-dir.z, -dir.y);
		}
		else
		{
			face = 1u;
			sc = vec2(dir.z, -dir.y);
		}
	}
	else if (ad.y >= ad.x && ad.y >= ad.z)
	{
		ma = max(ad.y, 1e-6);
		if (dir.y >= 0.0)
		{
			face = 2u;
			sc = vec2(dir.x, dir.z);
		}
		else
		{
			face = 3u;
			sc = vec2(dir.x, -dir.z);
		}
	}
	else
	{
		ma = max(ad.z, 1e-6);
		if (dir.z >= 0.0)
		{
			face = 4u;
			sc = vec2(dir.x, -dir.y);
		}
		else
		{
			face = 5u;
			sc = vec2(-dir.x, -dir.y);
		}
	}
	uv = clamp(0.5 * (sc / ma + 1.0), vec2(0.0), vec2(1.0));
}

vec3 SanitizeSkyColor(vec3 c)
{
	bvec3 bad = bvec3(isnan(c.x) || isinf(c.x), isnan(c.y) || isinf(c.y), isnan(c.z) || isinf(c.z));
	c = mix(c, vec3(0.0), bad);
	return clamp(c, vec3(0.0), vec3(65000.0));
}

// Soft-knee HDR firefly compression for IBL/GI environment cubemaps (matches atmo_capture_cube's capped solar highlight):
// preserves exact linear radiance up to kKnee (4.0) while smoothly compressing extreme HDR spikes toward kCeil (12.0).
vec3 CompressEnvFireflies(vec3 c)
{
	c = SanitizeSkyColor(c);
	float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
	const float kKnee = 4.0;
	const float kCeil = 12.0;
	if (lum > kKnee)
	{
		float excess = lum - kKnee;
		float range = kCeil - kKnee;
		float mappedLum = kKnee + range * (excess / (excess + range));
		c *= (mappedLum / lum);
	}
	return c;
}

// Approximate sRGB -> linear when loading LDR 8-bit images if needed.
vec3 SkySRGBToLinear(vec3 srgb)
{
	vec3 lo = srgb / 12.92;
	vec3 hi = pow(max((srgb + 0.055) / 1.055, vec3(0.0)), vec3(2.4));
	return mix(lo, hi, step(vec3(0.04045), srgb));
}

#endif
