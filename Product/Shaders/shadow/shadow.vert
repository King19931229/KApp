#include "public.h"

layout(location = POSITION) in vec3 position;
layout(location = NORMAL) in vec3 normal;
layout(location = TEXCOORD0) in vec2 texcoord0;

layout(binding = BINDING_OBJECT)
uniform Object_DYN_UNIFORM
{
	mat4 model;
}object;

#include "material_vertex_code.h"

void main()
{
	vec3 localPosition = position;
#ifdef KMAT_DISPLACEMENT
	localPosition = KMatDisplace(position, normal, texcoord0, camera.temporalParameters.z);
#endif
	gl_Position = shadow.light_proj * shadow.light_view * object.model * vec4(localPosition, 1.0);
}