#ifndef VG_TEMPORAL_CULLING_H
#define VG_TEMPORAL_CULLING_H
#include "culling.h"

FrustumCullData CullTemporalBox(vec3 center, vec3 extent, mat4 localToWorld)
{
	// Expanded physical frustum, raster-aligned rectangle/depth for current HiZ.
	FrustumCullData cull = BoxCullFrustumGeneral(center, extent, localToWorld, worldToClip, true, true);
	FrustumCullData frustum = BoxCullFrustumGeneral(center, extent, localToWorld, cullWorldToClip, true, false);
	cull.bIsVisible = cull.bIsVisible && frustum.bIsVisible;
	cull.bFrustumSideCulled = frustum.bFrustumSideCulled;
	return cull;
}

bool TemporalHZBVisible(vec3 center, vec3 extent, mat4 localToWorld, mat4 previousLocalToWorld)
{
#if INSTANCE_CULL_MODE == INSTANCE_CULL_MAIN || INSTANCE_CULL_MODE == INSTANCE_CULL_POST
#if INSTANCE_CULL_MODE == INSTANCE_CULL_MAIN
	// A secondary view, cut or resize may have replaced the shared previous HiZ.
	if (misc.w < 0.5) return true;
	FrustumCullData cull = BoxCullFrustumGeneral(center, extent, previousLocalToWorld, prevWorldToClip, true, false);
#else
	FrustumCullData cull = BoxCullFrustumGeneral(center, extent, localToWorld, worldToClip, true, false);
#endif
	if (!cull.bIsVisible || cull.bCrossesNearPlane) return true;
	ivec2 size = textureSize(hiZTex, 0);
	ScreenRect rect = GetScreenRect(ivec4(0, 0, size * 2), cull, 4);
	return IsVisibleHZB(rect, size, true);
#else
	return true;
#endif
}
#endif
