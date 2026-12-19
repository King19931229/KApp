#ifndef TEMPORAL_MOTION_H
#define TEMPORAL_MOTION_H

// XY maps current raster UV to previous raster UV. Z uses previous near/far.
// W: 0 sky/clear, 1 geometry with invalid previous data, 2 valid geometry.
vec4 EncodeTemporalMotion(vec2 motion, vec3 previousWorldPosition)
{
	float previousZ = -(camera.prevView * vec4(previousWorldPosition, 1.0)).z;
	float range = camera.prevParameters.y - camera.prevParameters.x;
	float depth = (previousZ - camera.prevParameters.x) / max(range, 1e-6);
	bool finiteMotion = !any(isnan(motion)) && !any(isinf(motion));
	bool valid = camera.temporalParameters.y > 0.5 && range > 0.0 && depth >= 0.0 && depth <= 1.0 &&
		!isnan(depth) && !isinf(depth) && finiteMotion;
#if BLEND_WEIGHT_INPUT
	// The current vertex path has no previous deformed pose stream yet.
	valid = false;
#endif
	// AO/reflection still consume XY even when TAA cannot reuse the previous pose.
	return vec4(finiteMotion ? motion : vec2(0.0), valid ? depth : 0.0, valid ? 2.0 : 1.0);
}

#endif
