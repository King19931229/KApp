#ifndef REFLECTION_LAYOUT_H
#define REFLECTION_LAYOUT_H

#ifdef __cplusplus
#define REFLECTION_PACKED_UINT unsigned int
#else
#define REFLECTION_PACKED_UINT uint
#endif

struct PackedReflectionRay
{
	REFLECTION_PACKED_UINT packedDirection;
	float pdf;
	REFLECTION_PACKED_UINT packedNg;
};

struct PackedReflectionSample
{
	REFLECTION_PACKED_UINT packedLiRG;
	REFLECTION_PACKED_UINT packedLiBState;
	REFLECTION_PACKED_UINT payload0;
	REFLECTION_PACKED_UINT payload1;
};

struct PackedRTIntersection
{
	REFLECTION_PACKED_UINT instanceCustomIndex;
	REFLECTION_PACKED_UINT geometryIndex;
	REFLECTION_PACKED_UINT primitiveID;
	REFLECTION_PACKED_UINT flags;
	REFLECTION_PACKED_UINT packedBarycentrics;
	float hitT;
};

#undef REFLECTION_PACKED_UINT

#endif
