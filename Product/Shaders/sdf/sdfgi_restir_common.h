#ifndef KAPP_SDFGI_RESTIR_COMMON_H
#define KAPP_SDFGI_RESTIR_COMMON_H

#include "sdf/sdfgi_common.h"

// Compact 32-byte GI Reservoir (2x 16-byte cache lines per low-res trace pixel).
struct SDFGIReservoir
{
	vec3 hitPos;       // World-space hit position, OR unit rayDir when SDFGI_RES_FLAG_SKY is set
	uint packedNormal; // Octahedral snorm2x16 hit normal (unused for sky hits)
	uint packedLoRG;   // packHalf2x16(Lo.rg)
	uint packedLoBFlg; // [0..15] = half(Lo.b), [16..19] = flags, [20..31] = M (0..4095)
	float W;           // Unbiased contribution weight (E/pi = Lo * cosTheta * W)
	float skyVis;      // Unbiased auxiliary sky visibility [0..1] (never luminance-biased)
};

#define SDFGI_RES_FLAG_VALID  (1u << 0u)
#define SDFGI_RES_FLAG_SKY    (1u << 1u)
#define SDFGI_RES_FLAG_SS     (1u << 2u)
#define SDFGI_RES_FLAG_CACHED (1u << 3u)

#define SDFGI_RES_HALF_MAX   65504.0

struct UnpackedGIReservoir
{
	vec3 hitPos;
	vec3 hitNormal;
	vec3 Lo;
	uint flags;
	float M;
	float W;
	float skyVis;
};

vec2 SDFGI_SignNotZero(vec2 v)
{
	return mix(vec2(-1.0), vec2(1.0), greaterThanEqual(v, vec2(0.0)));
}

uint SDFGI_PackOctNormal(vec3 n)
{
	float lenSq = dot(n, n);
	if (!SDFGI_IsFinite3(n) || lenSq < 1e-12)
	{
		return 0u;
	}
	n *= inversesqrt(lenSq);
	n /= (abs(n.x) + abs(n.y) + abs(n.z));
	vec2 e = (n.z >= 0.0) ? n.xy : ((1.0 - abs(n.yx)) * SDFGI_SignNotZero(n.xy));
	return packSnorm2x16(clamp(e, vec2(-1.0), vec2(1.0)));
}

vec3 SDFGI_UnpackOctNormal(uint p)
{
	vec2 e = unpackSnorm2x16(p);
	vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
	if (n.z < 0.0)
	{
		n.xy = (1.0 - abs(n.yx)) * SDFGI_SignNotZero(n.xy);
	}
	float lenSq = dot(n, n);
	return (lenSq > 1e-12) ? (n * inversesqrt(lenSq)) : vec3(0.0, 1.0, 0.0);
}

SDFGIReservoir SDFGI_PackReservoir(UnpackedGIReservoir r)
{
	SDFGIReservoir p;
	p.hitPos = SDFGI_IsFinite3(r.hitPos) ? r.hitPos : vec3(0.0);
	p.packedNormal = ((r.flags & SDFGI_RES_FLAG_SKY) != 0u) ? 0u : SDFGI_PackOctNormal(r.hitNormal);
	vec3 lo = SDFGI_IsFinite3(r.Lo) ? clamp(r.Lo, vec3(0.0), vec3(SDFGI_RES_HALF_MAX)) : vec3(0.0);
	p.packedLoRG = packHalf2x16(lo.rg);
	uint loB = packHalf2x16(vec2(lo.b, 0.0)) & 0xFFFFu;
	uint mInt = uint(clamp(round(r.M), 0.0, 4095.0));
	p.packedLoBFlg = loB | ((r.flags & 0xFu) << 16u) | ((mInt & 0xFFFu) << 20u);
	p.W = (isnan(r.W) || isinf(r.W) || r.W < 0.0) ? 0.0 : min(r.W, 100.0);
	p.skyVis = clamp(r.skyVis, 0.0, 1.0);
	return p;
}

UnpackedGIReservoir SDFGI_UnpackReservoir(SDFGIReservoir p)
{
	UnpackedGIReservoir r;
	r.hitPos = p.hitPos;
	r.flags = (p.packedLoBFlg >> 16u) & 0xFu;
	r.hitNormal = ((r.flags & SDFGI_RES_FLAG_SKY) != 0u) ? vec3(0.0) : SDFGI_UnpackOctNormal(p.packedNormal);
	r.Lo = vec3(unpackHalf2x16(p.packedLoRG), unpackHalf2x16(p.packedLoBFlg & 0xFFFFu).x);
	r.M = float((p.packedLoBFlg >> 20u) & 0xFFFu);
	r.W = (isnan(p.W) || isinf(p.W) || p.W < 0.0) ? 0.0 : p.W;
	r.skyVis = clamp(p.skyVis, 0.0, 1.0);
	return r;
}

UnpackedGIReservoir SDFGI_EmptyReservoir(float skyVis)
{
	UnpackedGIReservoir r;
	r.hitPos = vec3(0.0);
	r.hitNormal = vec3(0.0, 1.0, 0.0);
	r.Lo = vec3(0.0);
	r.flags = 0u;
	r.M = 0.0;
	r.W = 0.0;
	r.skyVis = skyVis;
	return r;
}

// Cosine-measure target scalar PDF: since initial candidates are drawn from p0(w) = cosTheta / pi,
// working in cosine-hemisphere measure d_mu = (cosTheta / pi) dw cancels 1/cosTheta identically!
// This guarantees W = 1.0 exactly in a white furnace (zero grazing 1/cosTheta fireflies or clamp energy loss).
float SDFGI_ReSTIRTargetPdf(vec3 Lo, vec3 N, vec3 dirToSample)
{
	float cosTheta = dot(N, dirToSample);
	if (cosTheta <= 1e-4)
	{
		return 0.0;
	}
	return max(SDFGI_Luminance(Lo), 0.0);
}

// Compute direction from shading point x to sample y (surface hit or sky direction).
bool SDFGI_ReSTIRSampleDir(vec3 shadePos, UnpackedGIReservoir res, out vec3 dirToSample, out float distToSample)
{
	if ((res.flags & SDFGI_RES_FLAG_VALID) == 0u)
	{
		dirToSample = vec3(0.0, 1.0, 0.0);
		distToSample = 0.0;
		return false;
	}
	if ((res.flags & SDFGI_RES_FLAG_SKY) != 0u)
	{
		float lSq = dot(res.hitPos, res.hitPos);
		if (lSq < 1e-8)
		{
			dirToSample = vec3(0.0, 1.0, 0.0);
			distToSample = 0.0;
			return false;
		}
		dirToSample = res.hitPos * inversesqrt(lSq);
		distToSample = 1e6;
		return true;
	}
	vec3 delta = res.hitPos - shadePos;
	float distSq = dot(delta, delta);
	if (distSq < 1e-6)
	{
		dirToSample = vec3(0.0, 1.0, 0.0);
		distToSample = 0.0;
		return false;
	}
	distToSample = sqrt(distSq);
	dirToSample = delta / distToSample;
	return true;
}

// Exact reciprocal cosine-measure shift Jacobian J_cos(src -> dst):
// - Sky samples: J = cosTheta_dst / cosTheta_src
// - True-normal hits (Stage A screen-space / Stage C SDF): J = (cosTheta_dst / cosTheta_src) * (|cosPhi_dst| / |cosPhi_src|) * (r_src^2 / r_dst^2)
// - Coarse radiance-cache surfels (SDFGI_RES_FLAG_CACHED, where hitNormal stores -rayDir): J = (cosTheta_dst / cosTheta_src) * (r_src^2 / r_dst^2)
// Symmetric acceptance [0.4, 2.5] with NO inner clamp guarantees exact reciprocity J(c->n) * J(n->c) == 1.0 for Bitterli 2022 Pairwise MIS!
bool SDFGI_ReSTIRJacobianCos(
	vec3 srcN, vec3 dstN,
	vec3 dirSrc, float distSrc,
	vec3 dirDst, float distDst,
	UnpackedGIReservoir sampleRes, float minDist, out float outJacobian)
{
	float cosSrc = dot(srcN, dirSrc);
	float cosDst = dot(dstN, dirDst);
	if (cosSrc <= 0.05 || cosDst <= 0.05)
	{
		outJacobian = 0.0;
		return false;
	}
	if ((sampleRes.flags & SDFGI_RES_FLAG_SKY) != 0u)
	{
		float J = cosDst / cosSrc;
		if (J < 0.4 || J > 2.5)
		{
			outJacobian = 0.0;
			return false;
		}
		outJacobian = J;
		return true;
	}
	if (distSrc < minDist || distDst < minDist)
	{
		outJacobian = 0.0;
		return false;
	}
	float cosPhiSrc = dot(sampleRes.hitNormal, -dirSrc);
	float cosPhiDst = dot(sampleRes.hitNormal, -dirDst);
	float rRatio = distSrc / distDst;
	float J;
	if ((sampleRes.flags & SDFGI_RES_FLAG_CACHED) == 0u)
	{
		if (cosPhiSrc <= 0.05 || cosPhiDst <= 0.05)
		{
			outJacobian = 0.0;
			return false;
		}
		J = (cosDst / cosSrc) * (cosPhiDst / cosPhiSrc) * (rRatio * rRatio);
	}
	else
	{
		if (cosPhiSrc < -0.15 || cosPhiDst < -0.15)
		{
			outJacobian = 0.0;
			return false;
		}
		J = (cosDst / cosSrc) * (rRatio * rRatio);
	}
	if (J < 0.4 || J > 2.5)
	{
		outJacobian = 0.0;
		return false;
	}
	outJacobian = J;
	return true;
}

float SDFGI_RandFloat(inout uint rngState)
{
	rngState = SDFGI_WangHash(rngState);
	return float(rngState & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

#endif
