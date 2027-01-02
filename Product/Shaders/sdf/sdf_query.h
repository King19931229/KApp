#ifndef KAPP_SDF_QUERY_H
#define KAPP_SDF_QUERY_H

#include "sdf/sdf_common.h"

#ifndef SDF_CLIPMAP_LEVEL_COUNT
#define SDF_CLIPMAP_LEVEL_COUNT 4
#endif

#ifndef SDF_QUERY_SAMPLER_BINDING
#define SDF_QUERY_SAMPLER_BINDING 0
#endif

#ifndef SDF_QUERY_UBO_BINDING
#define SDF_QUERY_UBO_BINDING 1
#endif

#define SDF_TRACE_MISS             0u
#define SDF_TRACE_HIT              1u
#define SDF_TRACE_OUT_OF_COVERAGE  2u
#define SDF_TRACE_STEP_LIMIT       3u
#define SDF_TRACE_UNKNOWN_OCCLUDED 4u

layout(binding = SDF_QUERY_SAMPLER_BINDING) uniform sampler3D SDF_GlobalVolumes[SDF_CLIPMAP_LEVEL_COUNT];

layout(std140, binding = SDF_QUERY_UBO_BINDING) uniform SDF_GlobalQueryUBO
{
	vec4 levelMinAndVoxelSize[SDF_MAX_CLIPMAP_LEVELS]; // xyz = worldMin, w = voxelSize
	vec4 levelMaxAndExtent[SDF_MAX_CLIPMAP_LEVELS];    // xyz = worldMax, w = worldExtent (N * voxelSize)
	uvec4 gridParams;                                  // x = dimension, y = levelCount, z = maxSteps, w = flags
	vec4 traceParams;                                  // x = truncVoxels, y = hitEpsScale, z = stepScale, w = minStepScale
	vec4 sceneBoundsMin;                               // xyz = padded scene world AABB min, w = 1 if valid
	vec4 sceneBoundsMax;                               // xyz = padded scene world AABB max, w = 0
} sdfQuery;

struct SDFTraceResult
{
	uint status;
	vec3 hitPos;
	float hitT;
	int hitLevel;
	uint steps;
};

float SDF_SampleVolumeRaw(uint level, vec3 uvw)
{
	if (level == 0u) return textureLod(SDF_GlobalVolumes[0], uvw, 0.0).r;
#if SDF_CLIPMAP_LEVEL_COUNT > 1
	if (level == 1u) return textureLod(SDF_GlobalVolumes[1], uvw, 0.0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 2
	if (level == 2u) return textureLod(SDF_GlobalVolumes[2], uvw, 0.0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 3
	if (level == 3u) return textureLod(SDF_GlobalVolumes[3], uvw, 0.0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 4
	if (level == 4u) return textureLod(SDF_GlobalVolumes[4], uvw, 0.0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 5
	if (level == 5u) return textureLod(SDF_GlobalVolumes[5], uvw, 0.0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 6
	if (level == 6u) return textureLod(SDF_GlobalVolumes[6], uvw, 0.0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 7
	if (level == 7u) return textureLod(SDF_GlobalVolumes[7], uvw, 0.0).r;
#endif
	return textureLod(SDF_GlobalVolumes[0], uvw, 0.0).r;
}

float SDF_FetchVolumeRaw(uint level, ivec3 phys)
{
	if (level == 0u) return texelFetch(SDF_GlobalVolumes[0], phys, 0).r;
#if SDF_CLIPMAP_LEVEL_COUNT > 1
	if (level == 1u) return texelFetch(SDF_GlobalVolumes[1], phys, 0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 2
	if (level == 2u) return texelFetch(SDF_GlobalVolumes[2], phys, 0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 3
	if (level == 3u) return texelFetch(SDF_GlobalVolumes[3], phys, 0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 4
	if (level == 4u) return texelFetch(SDF_GlobalVolumes[4], phys, 0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 5
	if (level == 5u) return texelFetch(SDF_GlobalVolumes[5], phys, 0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 6
	if (level == 6u) return texelFetch(SDF_GlobalVolumes[6], phys, 0).r;
#endif
#if SDF_CLIPMAP_LEVEL_COUNT > 7
	if (level == 7u) return texelFetch(SDF_GlobalVolumes[7], phys, 0).r;
#endif
	return texelFetch(SDF_GlobalVolumes[0], phys, 0).r;
}

float SDF_FetchNearestLevelVoxels(vec3 posW, uint level)
{
	float voxelSize = sdfQuery.levelMinAndVoxelSize[level].w;
	int dimMask = max(int(sdfQuery.gridParams.x) - 1, 0);
	ivec3 phys = SDF_PositiveModPow2(ivec3(floor(posW / max(voxelSize, 1e-6))), dimMask);
	return SDF_FetchVolumeRaw(level, phys);
}

bool SDF_ContainsLevel(vec3 posW, uint level, float marginVoxels)
{
	float margin = marginVoxels * sdfQuery.levelMinAndVoxelSize[level].w;
	vec3 bmin = sdfQuery.levelMinAndVoxelSize[level].xyz + vec3(margin);
	vec3 bmax = sdfQuery.levelMaxAndExtent[level].xyz - vec3(margin);
	return all(greaterThanEqual(posW, bmin)) && all(lessThan(posW, bmax));
}

float SDF_SampleLevelWorld(vec3 posW, uint level)
{
	float voxelSize = sdfQuery.levelMinAndVoxelSize[level].w;
	float invExtent = 1.0 / max(sdfQuery.levelMaxAndExtent[level].w, 1e-5);
	vec3 uvw = fract(posW * invExtent);
	return SDF_SampleVolumeRaw(level, uvw) * voxelSize;
}

float SDF_SampleGlobal(vec3 posW, uint minLevel, out int outLevel)
{
	uint levelCount = min(sdfQuery.gridParams.y, uint(SDF_CLIPMAP_LEVEL_COUNT));
#if defined(SDF_USE_TRACE_BOUNDS) && SDF_CLIPMAP_LEVEL_COUNT == 4
	// Keep sampler and UBO indices constant in the hot traversal loop.
	// Preserve finest-first selection, including the one-voxel seam margin.
	if (minLevel == 0u && levelCount > 0u && SDF_ContainsLevel(posW, 0u, 1.0))
	{
		outLevel = 0;
		return SDF_SampleLevelWorld(posW, 0u);
	}
	if (minLevel <= 1u && levelCount > 1u && SDF_ContainsLevel(posW, 1u, 1.0))
	{
		outLevel = 1;
		return SDF_SampleLevelWorld(posW, 1u);
	}
	if (minLevel <= 2u && levelCount > 2u && SDF_ContainsLevel(posW, 2u, 1.0))
	{
		outLevel = 2;
		return SDF_SampleLevelWorld(posW, 2u);
	}
	if (minLevel <= 3u && levelCount > 3u && SDF_ContainsLevel(posW, 3u, 1.0))
	{
		outLevel = 3;
		return SDF_SampleLevelWorld(posW, 3u);
	}
#else
	for (uint level = minLevel; level < levelCount; ++level)
	{
		if (SDF_ContainsLevel(posW, level, 1.0))
		{
			outLevel = int(level);
			return SDF_SampleLevelWorld(posW, level);
		}
	}
#endif
	outLevel = -1;
	return 1e30;
}

bool SDF_IntersectBox(vec3 ro, vec3 rd, vec3 bmin, vec3 bmax, out float tEnter, out float tExit)
{
	vec3 invDir = vec3(
		abs(rd.x) > 1e-8 ? (1.0 / rd.x) : (rd.x < 0.0 ? -1e30 : 1e30),
		abs(rd.y) > 1e-8 ? (1.0 / rd.y) : (rd.y < 0.0 ? -1e30 : 1e30),
		abs(rd.z) > 1e-8 ? (1.0 / rd.z) : (rd.z < 0.0 ? -1e30 : 1e30));
	vec3 t0 = (bmin - ro) * invDir;
	vec3 t1 = (bmax - ro) * invDir;
	vec3 tMin = min(t0, t1);
	vec3 tMax = max(t0, t1);
	tEnter = max(max(tMin.x, tMin.y), tMin.z);
	tExit = min(min(tMax.x, tMax.y), tMax.z);
	return tExit >= max(tEnter, 0.0);
}

SDFTraceResult SDF_TraceRay(vec3 ro, vec3 rd, float tMin, float tMax, uint maxSteps
#ifdef SDF_USE_TRACE_BOUNDS
	, bool useBounds, uint minLevel
#endif
)
{
	SDFTraceResult res;
	res.status = SDF_TRACE_OUT_OF_COVERAGE;
	res.hitPos = ro;
	res.hitT = tMax;
	res.hitLevel = -1;
	res.steps = 0u;

	uint levelCount = min(sdfQuery.gridParams.y, uint(SDF_CLIPMAP_LEVEL_COUNT));
	if (levelCount == 0u || maxSteps == 0u)
	{
		return res;
	}

	uint outerLevel = levelCount - 1u;
	float outerMargin = sdfQuery.levelMinAndVoxelSize[outerLevel].w;
	vec3 outerMin = sdfQuery.levelMinAndVoxelSize[outerLevel].xyz + vec3(outerMargin);
	vec3 outerMax = sdfQuery.levelMaxAndExtent[outerLevel].xyz - vec3(outerMargin);

	bool isUnsignedFlood = ((sdfQuery.gridParams.w & 1u) != 0u);
	bool isConservativeFlood = ((sdfQuery.gridParams.w & 3u) == 3u);
	bool isHybrid = ((sdfQuery.gridParams.w & 4u) != 0u);

	// Exact ray-AABB scene acceleration for non-conservative backends (MeshSDF & Hybrid):
	// fold padded scene AABB into outerMin/outerMax with zero extra registers or intersection calls!
	if (!isConservativeFlood && sdfQuery.sceneBoundsMin.w > 0.5)
	{
		outerMin = max(outerMin, sdfQuery.sceneBoundsMin.xyz);
		outerMax = min(outerMax, sdfQuery.sceneBoundsMax.xyz);
	}

	float tEnter = 0.0;
	float tExit = 0.0;
	if (!SDF_IntersectBox(ro, rd, outerMin, outerMax, tEnter, tExit))
	{
		return res;
	}

	float tStart = max(tMin, tEnter + 1e-3);
	float tEnd = min(tMax, tExit - 1e-3);
	if (tStart > tEnd)
	{
		return res;
	}

#ifdef SDF_USE_TRACE_BOUNDS
	// Keep the original end point for hit refinement. Only truncate a zero-sky ray
	// after it has left every possible hit region, including the thin-surface test.
	float lastCandidate = tEnd;
	if (useBounds)
	{
		lastCandidate = -1.0;
		for (uint l = 0u; l < levelCount; ++l)
		{
			if (bounds.lo[l].x == 0xffffffffu) continue;
			vec4 grid = sdfQuery.levelMinAndVoxelSize[l];
			vec3 lo = grid.xyz + (vec3(bounds.lo[l].xyz) - 1.0) * grid.w;
			vec3 hi = grid.xyz + (vec3(bounds.hi[l].xyz) + 2.0) * grid.w;
			float a, b;
			if (SDF_IntersectBox(ro, rd, lo, hi, a, b)) lastCandidate = max(lastCandidate, b);
		}
	}
#endif
	float truncVoxels = sdfQuery.traceParams.x;
	float hitEpsScale = sdfQuery.traceParams.y;
	float stepScale = sdfQuery.traceParams.z;
	float minStepScale = sdfQuery.traceParams.w;
	float hitEpsMult = isUnsignedFlood ? max(hitEpsScale, 0.36) : hitEpsScale;
	float valleyMaxMult = isUnsignedFlood ? 0.65 : 0.55;
	float minApproach = isUnsignedFlood ? -0.18 : -0.32;
	float minExit = isUnsignedFlood ? 0.18 : 0.28;
	float minDelta = isUnsignedFlood ? 0.45 : 0.80;

	float t = tStart;
	float prevT = tStart;
	float prevD = 1e30;
	float lastStepLen = 0.0;
	float lastVoxelSize = sdfQuery.levelMinAndVoxelSize[0].w;
	int lastLevel = 0;
	// Valley tracker for thin / single-sided unsigned surfaces (handles both 3-point V and 4-point straddled minima).
	float valleyD = 1e30;
	float valleyT = tStart;
	float valleyVoxel = sdfQuery.levelMinAndVoxelSize[0].w;
	int valleyLevel = 0;
	float valleyApproachSlope = 0.0;
#ifdef SDF_USE_TRACE_BOUNDS
	uint baseMinLevel = min(minLevel, outerLevel);
#else
	uint baseMinLevel = 0u;
#endif
	uint curMinLevel = baseMinLevel;
	uint emptyStreak = 0u;
	float baseVoxelSize = sdfQuery.levelMinAndVoxelSize[baseMinLevel].w;
	float coneNearDist = 16.0 * sdfQuery.levelMinAndVoxelSize[0].w;
	float allowL0Dist = 2.5 * baseVoxelSize;

	for (uint stepIdx = 0u; stepIdx < maxSteps; ++stepIdx)
	{
		if (t > tEnd)
		{
			res.status = SDF_TRACE_MISS;
			res.hitT = tEnd;
			res.hitPos = ro + rd * tEnd;
			res.steps = stepIdx;
			return res;
		}

#ifdef SDF_USE_TRACE_BOUNDS
		if (t > lastCandidate && valleyD > 0.55 * valleyVoxel)
		{
			return res;
		}
#endif
		vec3 p = ro + rd * t;
		int level = -1;
		float d = SDF_SampleGlobal(p, curMinLevel, level);
		if (level < 0)
		{
			res.status = SDF_TRACE_MISS;
			res.hitT = t;
			res.hitPos = p;
			res.steps = stepIdx;
			return res;
		}

		float voxelSize = sdfQuery.levelMinAndVoxelSize[level].w;
		lastVoxelSize = voxelSize;
		lastLevel = level;
		float hitEps = hitEpsMult * voxelSize;
		if (d <= hitEps)
		{
			// Refine near-field coarse-level hits into finer clipmap levels (down to L0) before stopping.
			// Beyond coneNearDist, diffuse cone spread already exceeds finer cascades so stay at the cone-matched level.
			if (isUnsignedFlood && uint(level) > 0u && (!isHybrid || t < coneNearDist) && SDF_ContainsLevel(p, uint(level) - 1u, 1.0))
			{
				curMinLevel = uint(level) - 1u;
				continue;
			}
			if (isConservativeFlood)
			{
				// Exact 3-point texel classification:
				// - A real visible wall has at least one SEED texel ([0, 0.85]) bracketing the hit (even when UNKNOWN -1.0 lies right behind the 1-voxel wall!).
				// - An unbuilt frontier (EMPTY >= 1.0 -> UNKNOWN -1.0) has NO SEED texel anywhere on the crossing -> SDF_TRACE_UNKNOWN_OCCLUDED.
				float rawC = SDF_FetchNearestLevelVoxels(p, uint(level));
				float rawB = SDF_FetchNearestLevelVoxels(p - rd * (0.55 * voxelSize), uint(level));
				float rawF = SDF_FetchNearestLevelVoxels(p + rd * (0.55 * voxelSize), uint(level));
				bool hasSeed =
					(rawC >= 0.0 && rawC <= 0.85) ||
					(rawB >= 0.0 && rawB <= 0.85) ||
					(rawF >= 0.0 && rawF <= 0.85);
				if (!hasSeed && (rawC < 0.0 || rawF < 0.0 || rawB < 0.0))
				{
					res.status = SDF_TRACE_UNKNOWN_OCCLUDED;
					res.hitPos = p;
					res.hitT = t;
					res.hitLevel = level;
					res.steps = stepIdx + 1u;
					return res;
				}
			}
			// In signed MeshSDF and Hybrid modes, coarse clipmap trilinear resampling can shift the zero-isosurface slightly
			// past normalBias on far surfaces (L1+). If step 0 starts inside that shell while strictly moving out
			// into open air (dAhead > d), escape the surface shell instead of self-intersecting on step 0.
			if (stepIdx == 0u && (!isUnsignedFlood || isHybrid) && d > -0.35 * voxelSize)
			{
				float escapeStep = max(0.65 * voxelSize, minStepScale * voxelSize);
				float dAhead = SDF_SampleLevelWorld(p + rd * escapeStep, uint(level));
				if (dAhead > d + 0.15 * voxelSize)
				{
					prevT = t;
					prevD = d;
					lastStepLen = escapeStep;
					t += escapeStep;
					continue;
				}
			}
			if (stepIdx > 0u)
			{
				if (d < 0.0 && prevD > 0.0)
				{
					// Exact linear secant interpolation onto the d == 0 isosurface.
					float alpha = clamp(prevD / max(prevD - d, 1e-6), 0.0, 1.0);
					t = mix(prevT, t, alpha);
				}
				else if (d < 0.0)
				{
					t = max(tStart, t + d);
				}
				else if (d > 0.0)
				{
					// Project forward onto the surface to remove front-side hitEps bloat.
					t = min(tEnd, t + d);
				}
				p = ro + rd * t;
			}
			res.status = SDF_TRACE_HIT;
			res.hitPos = p;
			res.hitT = t;
			res.hitLevel = level;
			res.steps = stepIdx + 1u;
			return res;
		}

		// Skip valley division and state updates on open-air steps (~90% of march steps!)
		// and beyond coneNearDist in signed Hybrid mode where off-screen MeshSDF crosses d <= 0 directly.
		if (stepIdx > 0u && lastStepLen > 1e-5 && (!isHybrid || t < coneNearDist))
		{
			if (d <= 1.8 * voxelSize || valleyD <= valleyMaxMult * valleyVoxel)
			{
				float currSlope = (d - prevD) / lastStepLen;
				if (level != valleyLevel || d > 1.8 * voxelSize)
				{
					valleyD = d;
					valleyT = t;
					valleyVoxel = voxelSize;
					valleyLevel = level;
					valleyApproachSlope = (d <= 1.8 * voxelSize && currSlope < 0.0) ? currSlope : 0.0;
				}
				else if (d <= valleyD)
				{
					valleyD = d;
					valleyT = t;
					valleyVoxel = voxelSize;
					valleyLevel = level;
					if (currSlope < -0.05)
					{
						valleyApproachSlope = min(valleyApproachSlope, currSlope);
					}
				}
				else
				{
					float valleyMaxD = valleyMaxMult * valleyVoxel;
					if (valleyD <= valleyMaxD &&
						valleyApproachSlope < minApproach &&
						currSlope > minExit &&
						(currSlope - valleyApproachSlope) > minDelta)
					{
						float denom = max(currSlope - valleyApproachSlope, 1e-4);
						float refineOffset = clamp(-valleyApproachSlope / denom - 0.5, -0.5, 0.5) * lastStepLen;
						float refinedT = clamp(valleyT + refineOffset, tStart, tEnd);
						res.status = SDF_TRACE_HIT;
						res.hitT = refinedT;
						res.hitPos = ro + rd * refinedT;
						res.hitLevel = valleyLevel;
						res.steps = stepIdx + 1u;
						return res;
					}
					if (d > 1.25 * valleyVoxel)
					{
						valleyD = 1e30;
						valleyApproachSlope = 0.0;
					}
				}
			}
			else
			{
				valleyD = 1e30;
				valleyApproachSlope = 0.0;
			}
		}

		float truncWorld = truncVoxels * voxelSize;
		bool inOpenAir = (d >= 0.88 * truncWorld);
		// Exact 1-Lipschitz sphere-tracing step (Hart 1996) in open air and mid-field Hybrid SDF.
		float effectiveScale = (inOpenAir || (isHybrid && d > 1.5 * voxelSize)) ? 1.0 : stepScale;
		float stepLen = max(d * effectiveScale, minStepScale * voxelSize);

		// Cone-aware clipmap level escalation: open-sky and long-distance rays monotonically graduate
		// into coarser clipmaps matching diffuse cone spread (r_cone ~= 0.55 * t), preventing grazing L0 warp stalls!
		if (inOpenAir || (t > 8.0 * voxelSize && d > 0.50 * truncWorld) || (isHybrid && t > 12.0 * voxelSize && d > 1.5 * voxelSize))
		{
			emptyStreak += 1u;
			if ((emptyStreak >= 2u || d >= 0.94 * truncWorld || t > 8.0 * voxelSize) && curMinLevel < outerLevel)
			{
				curMinLevel = max(curMinLevel + 1u, uint(level) + 1u);
				curMinLevel = min(curMinLevel, outerLevel);
				emptyStreak = 0u;
			}
		}
		else if (d < 0.80 * truncWorld)
		{
			// Allow rays originating in L1+ to enter high-res L0 when flying into a nearer sunlit courtyard/room,
			// while keeping long-distance cone escalation monotonic so grazing rays never ping-pong L0<->L1.
			uint coneFloorLevel = (t > 24.0 * baseVoxelSize) ? min(baseMinLevel + 2u, outerLevel)
				: ((t > 10.0 * baseVoxelSize) ? min(baseMinLevel + 1u, outerLevel) : ((t >= allowL0Dist) ? 0u : baseMinLevel));
			if (t < coneNearDist)
			{
				curMinLevel = coneFloorLevel;
			}
			else if (curMinLevel > coneFloorLevel)
			{
				curMinLevel = max(coneFloorLevel, curMinLevel - 1u);
			}
			emptyStreak = 0u;
		}

		prevT = t;
		prevD = d;
		lastStepLen = stepLen;
		t += stepLen;
	}

	// Only treat step-limit as open sky when the ray remained strictly in confirmed EMPTY air far from
	// both surfaces and UNKNOWN frontiers (prevents killing visible sky in large L3 worlds without leaking).
	bool confirmedOpenAir = (prevD >= 2.5 * lastVoxelSize) &&
		(!isConservativeFlood || SDF_FetchNearestLevelVoxels(ro + rd * prevT, uint(lastLevel)) >= 2.0);
	res.status = confirmedOpenAir ? SDF_TRACE_MISS : SDF_TRACE_STEP_LIMIT;
	res.hitT = t;
	res.hitPos = ro + rd * t;
	res.steps = maxSteps;
	return res;
}

// Ultra-lightweight binary occlusion raymarch (zero valley/secant/bounds registers) for secondary sun & sky probes.
bool SDF_TraceOcclusionFast(vec3 ro, vec3 rd, float tStart, float tMax, uint maxSteps, uint startLevel)
{
	uint levelCount = min(sdfQuery.gridParams.y, uint(SDF_CLIPMAP_LEVEL_COUNT));
	if (levelCount == 0u || maxSteps == 0u)
	{
		return false;
	}
	uint outerLevel = levelCount - 1u;
	uint baseLvl = min(startLevel, outerLevel);
	uint curLvl = baseLvl;
	float truncVoxels = sdfQuery.traceParams.x;
	bool isUnsignedFlood = ((sdfQuery.gridParams.w & 1u) != 0u);
	bool isConservativeFlood = ((sdfQuery.gridParams.w & 3u) == 3u);
	bool isHybrid = ((sdfQuery.gridParams.w & 4u) != 0u);
	float hitEpsMult = isUnsignedFlood ? max(sdfQuery.traceParams.y, 0.36) : sdfQuery.traceParams.y;
	float t = tStart;
	float lastD = 0.0;
	float lastVox = 1.0;
	int lastLvl = int(baseLvl);
	vec3 lastP = ro + rd * tStart;
	for (uint s = 0u; s < maxSteps; ++s)
	{
		if (t > tMax)
		{
			return false;
		}
		vec3 p = ro + rd * t;
		int lvl = -1;
		float d = SDF_SampleGlobal(p, curLvl, lvl);
		if (lvl < 0)
		{
			return false;
		}
		float vox = sdfQuery.levelMinAndVoxelSize[lvl].w;
		float truncWorld = truncVoxels * vox;
		lastD = d;
		lastVox = vox;
		lastLvl = lvl;
		lastP = p;
		if (d <= hitEpsMult * vox)
		{
			// Refine coarse-level hits against finer coverage before falsely occluding narrow doorways/frames.
			if (uint(lvl) > 0u && SDF_ContainsLevel(p, uint(lvl) - 1u, 1.0))
			{
				curLvl = uint(lvl) - 1u;
				continue;
			}
			// Match SDF_TraceRay's step-0 outward-gradient escape in signed MeshSDF and Hybrid modes.
			if (s == 0u && (!isUnsignedFlood || isHybrid) && d > -0.35 * vox)
			{
				float escapeStep = 0.65 * vox;
				float dAhead = SDF_SampleLevelWorld(p + rd * escapeStep, uint(lvl));
				if (dAhead > d + 0.15 * vox)
				{
					t += escapeStep;
					continue;
				}
			}
			return true;
		}
		if (d >= 0.90 * truncWorld && curLvl < outerLevel)
		{
			curLvl = min(max(curLvl + 1u, uint(lvl) + 1u), outerLevel);
		}
		else if (d < 0.72 * truncWorld && curLvl > baseLvl)
		{
			curLvl = max(baseLvl, curLvl - 1u);
		}
		t += max(d, 0.50 * vox);
	}
	// Treat step-limit as clear strictly when the ray stayed in confirmed EMPTY open air far from walls & UNKNOWN.
	bool confirmedOpen = (lastD >= 2.5 * lastVox) &&
		(!isConservativeFlood || SDF_FetchNearestLevelVoxels(lastP, uint(lastLvl)) >= 2.0);
	return !confirmedOpen;
}

vec3 SDF_EstimateNormal(vec3 posW, int preferredLevel)
{
	uint levelCount = min(sdfQuery.gridParams.y, uint(SDF_CLIPMAP_LEVEL_COUNT));
	uint level = uint(clamp(preferredLevel, 0, int(levelCount) - 1));
	while (level + 1u < levelCount && !SDF_ContainsLevel(posW, level, 1.0))
	{
		++level;
	}

	float h = 0.5 * sdfQuery.levelMinAndVoxelSize[level].w;
	const vec3 k0 = vec3( 1.0, -1.0, -1.0);
	const vec3 k1 = vec3(-1.0, -1.0,  1.0);
	const vec3 k2 = vec3(-1.0,  1.0, -1.0);
	const vec3 k3 = vec3( 1.0,  1.0,  1.0);

	vec3 grad =
		k0 * SDF_SampleLevelWorld(posW + k0 * h, level) +
		k1 * SDF_SampleLevelWorld(posW + k1 * h, level) +
		k2 * SDF_SampleLevelWorld(posW + k2 * h, level) +
		k3 * SDF_SampleLevelWorld(posW + k3 * h, level);

	float lenSq = dot(grad, grad);
	return (lenSq > 1e-12) ? (grad * inversesqrt(lenSq)) : vec3(0.0, 1.0, 0.0);
}

vec3 SDF_EstimateHitNormal(vec3 hitPosW, vec3 rayDir, int preferredLevel)
{
	uint levelCount = min(sdfQuery.gridParams.y, uint(SDF_CLIPMAP_LEVEL_COUNT));
	uint level = uint(clamp(preferredLevel, 0, int(levelCount) - 1));
	float voxelSize = sdfQuery.levelMinAndVoxelSize[level].w;
	// Bias slightly onto the incoming ray side so unsigned thin walls yield clean front-facing gradients.
	float frontBias = ((sdfQuery.gridParams.w & 1u) != 0u) ? 0.55 : 0.35;
	vec3 samplePos = hitPosW - rayDir * (frontBias * voxelSize);
	return SDF_EstimateNormal(samplePos, int(level));
}

#endif
