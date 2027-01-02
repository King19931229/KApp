#include "shading/vertexinput.h"

layout(location = 0) out vec2 out_texCoord;
layout(location = 1) out vec3 out_worldPos;
layout(location = 2) out vec3 out_prevWorldPos;
layout(location = 3) out vec3 out_worldNormal;
#if TANGENT_BINORMAL_INPUT
layout(location = 4) out vec3 out_tangent;
layout(location = 5) out vec3 out_binormal;
#endif

#include "material_vertex_code.h"

void main()
{
	vec4 worldNormal = normalize(worldMatrix * vec4(normal, 0.0));

#if TANGENT_BINORMAL_INPUT
	vec3 worldTangent = TransformTangentDirection(tangent);
	vec3 worldBinormal = TransformTangentDirection(binormal);
#endif

#ifdef KMAT_DISPLACEMENT
	vec4 worldPos = worldMatrix * vec4(KMatDisplace(position, normal, texcoord0, camera.temporalParameters.z), 1.0);
	vec4 prevWorldPos = prevWorldMatrix * vec4(KMatDisplace(position, normal, texcoord0, camera.temporalParameters.w), 1.0);
#else
	vec4 worldPos = worldMatrix * vec4(position, 1.0);
	vec4 prevWorldPos = prevWorldMatrix * vec4(position, 1.0);
#endif

	out_texCoord = texcoord0;
	out_worldPos = worldPos.xyz;
	out_prevWorldPos = prevWorldPos.xyz;
	out_worldNormal = worldNormal.xyz;
#if TANGENT_BINORMAL_INPUT
	out_tangent = worldTangent;
	out_binormal = worldBinormal;
#endif

	gl_Position = camera.viewProj * worldPos;
}