#ifndef TAA_RESOLVE_CONFIG_H
#define TAA_RESOLVE_CONFIG_H
// Shared by the CPU dispatch and GLSL; 128 threads and ~12.5 KB of LDS (20x12 tile with 2-texel halo).
#define TAA_GROUP_X 16
#define TAA_GROUP_Y 8
#define TAA_TILE_HALO 2

#define TAA_DEBUG_FINAL 0
#define TAA_DEBUG_MOTION 1
#define TAA_DEBUG_HISTORY_UV 2
#define TAA_DEBUG_DEPTH_ERROR 3
#define TAA_DEBUG_HISTORY_REJECTION 4
#define TAA_DEBUG_REACTIVE 5
#define TAA_DEBUG_CURRENT_WEIGHT 6
#define TAA_DEBUG_HISTORY_LENGTH 7
#define TAA_DEBUG_COUNT 8
#endif
