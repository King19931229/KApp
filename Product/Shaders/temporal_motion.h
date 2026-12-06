#ifndef TEMPORAL_MOTION_H
#define TEMPORAL_MOTION_H

// XY maps current raster UV to previous raster UV. Z uses previous near/far.
// W: 0 sky/clear, 1 geometry with invalid previous data, 2 valid geometry.
vec4 EncodeTemporalMotion(vec2 motion, vec3 previousWorldPosition)
{
	float previousZ = -(camera.prevView * vec4(previousWorldPosition, 1.0)).z;
	float range = camera.prevParameters.y - camera.prevParameters.x;
	float depth = (previousZ - camera.prevParameters.x) / max(range, 1e-6);
	bool valid = camera.temporalParameters.y > 0.5 && range > 0.0 && depth >= 0.0 && depth <= 1.0 &&
		!isnan(depth) && !isinf(depth) && !any(isnan(motion)) && !any(isinf(motion));
#if BLEND_WEIGHT_INPUT
	// The current vertex path has no previous deformed pose stream yet.
	valid = false;
#endif
	return valid ? vec4(motion, depth, 2.0) : vec4(0.0, 0.0, 0.0, 1.0);
}

vec2 DecodeUnjitteredMotion(vec4 motion)
{
	return motion.xy + camera.jitterUV.xy - camera.jitterUV.zw;
}

#endif
