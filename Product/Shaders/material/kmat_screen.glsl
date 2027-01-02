layout(location = 0) in vec2 screenUV;
layout(location = 0) out vec4 resultColor;
layout(binding = BINDING_TEXTURE30) uniform sampler2D sceneColor;
#ifdef KMAT_DEPTH
#include "shading/gbuffer.h"
layout(binding = BINDING_TEXTURE31) uniform sampler2D normalDepth;
#endif

void main()
{
	vec4 color = texture(sceneColor, screenUV);
	KScreenInput data = KScreenInput(screenUV, color, vec3(0), vec3(0), 1.0);
#ifdef KMAT_DEPTH
	vec4 nd = texture(normalDepth, screenUV);
	data.depth = nd.w;
	data.world_pos = DecodePosition(nd, screenUV);
	data.normal = DecodeNormal(nd);
#endif
#ifdef KMAT_VOLUME
	vec3 origin = camera.viewInv[3].xyz;
	vec3 ray = data.world_pos - origin;
	float stepLength = length(ray) / 32.0;
	vec3 radiance = vec3(0);
	float transmittance = 1.0;
	for (int i = 0; i < 32; ++i)
	{
		data.world_pos = origin + ray * ((float(i) + 0.5) / 32.0);
		KScreenOutput fog = EvaluateScreen(data);
		float sigma = max(fog.extinction, 0.0);
		float attenuation = exp(-sigma * stepLength);
		float weight = sigma > 1e-5 ? (1.0 - attenuation) / sigma : stepLength;
		radiance += transmittance * weight * (sigma * fog.albedo + fog.emissive);
		transmittance *= attenuation;
		if (transmittance < 0.001) break;
	}
	resultColor = vec4(radiance + transmittance * color.rgb, color.a);
#elif defined(KMAT_OVERLAY)
#ifdef KMAT_DEPTH
	if (data.depth >= 1.0 || dot(data.normal, data.normal) < 1e-6) { resultColor = color; return; }
#endif
	vec4 layer = EvaluateScreen(data).color;
	resultColor = vec4(mix(color.rgb, layer.rgb, clamp(layer.a, 0.0, 1.0)), color.a);
#else
	resultColor = EvaluateScreen(data).color;
#endif
}
