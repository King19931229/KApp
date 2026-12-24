#ifndef VOXEL_HDR_H
#define VOXEL_HDR_H

// Shared Reinhard-style HDR emissive encoding for 8-bit voxel emission textures.
// Maps [0, +inf) -> [0, 254/255] with half-point at 4.0 and exact zero preservation.
const float VOXEL_EMISSIVE_HDR_MIDPOINT = 4.0;

vec3 EncodeVoxelEmissiveHDR(vec3 e)
{
	vec3 c = max(e, vec3(0.0));
	return clamp(c / (c + vec3(VOXEL_EMISSIVE_HDR_MIDPOINT)), vec3(0.0), vec3(254.0 / 255.0));
}

vec3 DecodeVoxelEmissiveHDR(vec3 enc)
{
	vec3 c = clamp(enc, vec3(0.0), vec3(254.0 / 255.0));
	return (VOXEL_EMISSIVE_HDR_MIDPOINT * c) / max(vec3(1.0) - c, vec3(1.0 / 255.0));
}

#endif
