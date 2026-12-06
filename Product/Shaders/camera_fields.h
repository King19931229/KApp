// Shared std140 CameraInfo members. Keep in sync with KConstantDefinition::CAMERA.
// No include guard: included inside each camera uniform declaration.
mat4 view;
mat4 proj;
mat4 viewInv;
mat4 projInv;
mat4 viewProj;
mat4 prevViewProj;
vec4 parameters;
vec4 frustumPlanes[6];
mat4 prevView;
mat4 unjitteredProj;
mat4 unjitteredViewProj;
mat4 prevUnjitteredViewProj;
vec4 jitterUV;
vec4 prevParameters;
vec4 renderSize;
vec4 temporalParameters;
