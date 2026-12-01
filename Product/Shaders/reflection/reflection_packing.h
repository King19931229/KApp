#ifndef REFLECTION_PACKING_H
#define REFLECTION_PACKING_H

const uint REFLECTION_ZERO_VECTOR = 0x80008000u;
const float REFLECTION_HALF_MAX = 65504.0;

vec2 ReflectionSignNotZero(vec2 v)
{
	return mix(vec2(-1.0), vec2(1.0), greaterThanEqual(v, vec2(0.0)));
}

uint PackReflectionUnitVector(vec3 n)
{
	float lenSq = dot(n, n);
	if (any(isnan(n)) || any(isinf(n)) || !(lenSq > 1e-20) || isinf(lenSq))
	{
		return REFLECTION_ZERO_VECTOR;
	}
	n /= abs(n.x) + abs(n.y) + abs(n.z);
	vec2 e = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * ReflectionSignNotZero(n.xy);
	return packSnorm2x16(e);
}

vec3 UnpackReflectionUnitVector(uint p)
{
	if (p == REFLECTION_ZERO_VECTOR) return vec3(0.0);
	vec2 e = unpackSnorm2x16(p);
	vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
	if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * ReflectionSignNotZero(n.xy);
	return normalize(n);
}

struct PackedReflectionRay
{
	uint packedDirection;
	float pdf;
	uint packedNg;
};

PackedReflectionRay EncodeReflectionRay(ReflectionRay r)
{
	PackedReflectionRay p;
	p.packedNg = PackReflectionUnitVector(r.geometricNormal);
	p.pdf = r.pdf;
	p.packedDirection = (r.flags & REFLECTION_RAY_FLAG_VALID) != 0u ? PackReflectionUnitVector(r.direction) : REFLECTION_ZERO_VECTOR;
	return p;
}

// Metadata only. Production consumers replay source coordinates with DecodeSourceReflectionRay.
ReflectionRay DecodeReflectionRay(PackedReflectionRay p, vec2 rayRange)
{
	ReflectionRay r;
	r.origin = vec3(0.0);
	r.geometricNormal = UnpackReflectionUnitVector(p.packedNg);
	r.pdf = p.pdf;
	r.direction = UnpackReflectionUnitVector(p.packedDirection);
	r.coneSpreadAngle = 0.0;
	r.pixelIndex = 0u;
	bool valid = p.packedDirection != REFLECTION_ZERO_VECTOR;
	r.flags = valid ? REFLECTION_RAY_FLAG_VALID : 0u;
	r.tMin = valid ? rayRange.x : 0.0;
	r.tMax = valid ? rayRange.y : 0.0;
	return r;
}

struct PackedReflectionSample
{
	uint packedLiRG;
	uint packedLiBState;
	uint payload0;
	uint payload1;
};

uint ReflectionSamplePackedState(uint packedLiBState)
{
	return packedLiBState >> 16u;
}

float ComputeReflectionSSRConfidence(vec2 hitUV, ivec2 depthSize)
{
	vec2 size = vec2(depthSize);
	vec2 fov = 0.05 * vec2(size.y / size.x, 1.0);
	vec2 border = smoothstep(vec2(0.0), fov, hitUV) * (vec2(1.0) - smoothstep(vec2(1.0) - fov, vec2(1.0), hitUV));
	return border.x * border.y;
}

// Bits describe the unmodified input; validation counters run before encoding.
uint ReflectionRadianceIssues(vec3 c)
{
	uint issues = any(isnan(c)) || any(isinf(c)) ? 1u : 0u;
	if (any(lessThan(c, vec3(0.0)))) issues |= 2u;
	if ((!isnan(c.x) && !isinf(c.x) && c.x > REFLECTION_HALF_MAX) ||
		(!isnan(c.y) && !isinf(c.y) && c.y > REFLECTION_HALF_MAX) ||
		(!isnan(c.z) && !isinf(c.z) && c.z > REFLECTION_HALF_MAX)) issues |= 4u;
	return issues;
}

float ReflectionFiniteHalf(float v)
{
	return isnan(v) || isinf(v) ? 0.0 : clamp(v, 0.0, REFLECTION_HALF_MAX);
}

PackedReflectionSample EncodeReflectionSample(ReflectionSample s)
{
	PackedReflectionSample p;
	vec3 c = vec3(ReflectionFiniteHalf(s.Li.r), ReflectionFiniteHalf(s.Li.g), ReflectionFiniteHalf(s.Li.b));
	p.packedLiRG = packHalf2x16(c.rg);
	p.packedLiBState = (packHalf2x16(vec2(c.b, 0.0)) & 0xFFFFu) | ((s.state & 0xFFFFu) << 16u);
	p.payload0 = 0u;
	p.payload1 = 0u;
	if (UnpackReflectionSampleState(s.state) == REFLECTION_STATE_SURFACE_HIT)
	{
		if (UnpackReflectionBackend(s.state) == REFLECTION_BACKEND_SSR)
		{
			p.payload0 = floatBitsToUint(s.hitUV.x);
			p.payload1 = floatBitsToUint(s.hitUV.y);
		}
		else if (UnpackReflectionBackend(s.state) == REFLECTION_BACKEND_RT)
		{
			p.payload0 = floatBitsToUint(s.hitT);
			p.payload1 = PackReflectionUnitVector(s.hitNormal);
		}
	}
	return p;
}

// Metadata only; positions and hit normals are reconstructed after candidate rejection.
ReflectionSample DecodeReflectionSample(PackedReflectionSample p)
{
	ReflectionSample s;
	s.Li = vec3(unpackHalf2x16(p.packedLiRG), unpackHalf2x16(p.packedLiBState & 0xFFFFu).x);
	s.state = ReflectionSamplePackedState(p.packedLiBState);
	uint state = UnpackReflectionSampleState(s.state);
	uint backend = UnpackReflectionBackend(s.state);
	bool surface = state == REFLECTION_STATE_SURFACE_HIT;
	s.confidence = (surface && (backend == REFLECTION_BACKEND_SSR || backend == REFLECTION_BACKEND_RT)) || (state == REFLECTION_STATE_ENVIRONMENT_HIT && backend == REFLECTION_BACKEND_RT) ? 1.0 : 0.0;
	s.hitUV = surface && backend == REFLECTION_BACKEND_SSR ? uintBitsToFloat(uvec2(p.payload0, p.payload1)) : vec2(0.0);
	s.hitT = surface && backend == REFLECTION_BACKEND_RT ? uintBitsToFloat(p.payload0) : 0.0;
	s.hitPosition = vec3(0.0);
	s.hitNormal = vec3(0.0);
	return s;
}

struct PackedRTIntersection
{
	uint instanceCustomIndex;
	uint geometryIndex;
	uint primitiveID;
	uint flags;
	uint packedBarycentrics;
	float hitT;
};

PackedRTIntersection EncodeRTIntersection(RTIntersection h)
{
	PackedRTIntersection p;
	p.instanceCustomIndex = h.instanceCustomIndex;
	p.geometryIndex = h.geometryIndex;
	p.primitiveID = h.primitiveID;
	p.flags = h.flags;
	p.packedBarycentrics = packUnorm2x16(clamp(h.barycentrics, 0.0, 1.0));
	p.hitT = h.hitT;
	return p;
}

RTIntersection DecodeRTIntersection(PackedRTIntersection p)
{
	RTIntersection h;
	h.instanceCustomIndex = p.instanceCustomIndex;
	h.geometryIndex = p.geometryIndex;
	h.primitiveID = p.primitiveID;
	h.flags = p.flags;
	h.barycentrics = unpackUnorm2x16(p.packedBarycentrics);
	float sum = h.barycentrics.x + h.barycentrics.y;
	if (sum > 1.0) h.barycentrics /= sum;
	h.hitT = p.hitT;
	h.padding = 0u;
	return h;
}

float ReflectionSurfaceHitT(float hitT)
{
	return !isnan(hitT) && !isinf(hitT) && hitT > 0.0 ? hitT : 0.0;
}

#if defined(REFLECTION_HIT_INFO_RGBA16F)
#define REFLECTION_HIT_INFO_FORMAT rgba16f
#define REFLECTION_HIT_INFO_IMAGE image2D
#define REFLECTION_HIT_INFO_VALUE vec4
vec4 EncodeResolvedHitT(float t) { return vec4(ReflectionFiniteHalf(t), 0.0, 0.0, 0.0); }
float DecodeResolvedHitT(vec4 v) { return v.x; }
#elif defined(REFLECTION_HIT_INFO_R32UI)
#define REFLECTION_HIT_INFO_FORMAT r32ui
#define REFLECTION_HIT_INFO_IMAGE uimage2D
#define REFLECTION_HIT_INFO_VALUE uvec4
uvec4 EncodeResolvedHitT(float t) { return uvec4(floatBitsToUint(ReflectionSurfaceHitT(t)), 0u, 0u, 0u); }
float DecodeResolvedHitT(uvec4 v) { return uintBitsToFloat(v.x); }
#else
#define REFLECTION_HIT_INFO_FORMAT r32f
#define REFLECTION_HIT_INFO_IMAGE image2D
#define REFLECTION_HIT_INFO_VALUE vec4
vec4 EncodeResolvedHitT(float t) { return vec4(ReflectionSurfaceHitT(t), 0.0, 0.0, 0.0); }
float DecodeResolvedHitT(vec4 v) { return v.x; }
#endif

#endif
