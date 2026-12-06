#ifndef TAA_RESOLVE_CONFIG_H
#define TAA_RESOLVE_CONFIG_H
// Shared by the CPU dispatch and GLSL; 128 threads and 9600 bytes of LDS.
#define TAA_GROUP_X 16
#define TAA_GROUP_Y 8
#define TAA_TILE_HALO 2
#endif
