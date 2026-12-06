#include "public.h"
#include "pbr.h"

layout(location = 0) in vec2 uv;
layout(location = 1) in vec3 uvw;
layout(location = 2) in float roughness;

layout(location = 0) out vec4 outColor;

layout(binding = BINDING_TEXTURE0) uniform samplerCube samplerEnvMap;

void main()
{
	vec3 N = normalize(uvw);

	// Preserve razor-sharp source cubemap at Mip 0 (avoid pbr.h ImportanceSampleGGX min-roughness blur).
	if (roughness <= 1e-4)
	{
		outColor = vec4(textureLod(samplerEnvMap, N, 0.0).rgb, 1.0);
		return;
	}

	vec3 R = N;
	vec3 V = R;

	const uint SAMPLE_COUNT = 64;
	float envRes = max(float(textureSize(samplerEnvMap, 0).x), 1.0);
	float saTexel = 4.0 * PI / (6.0 * envRes * envRes);
	float totalWeight = 0.0;   
	vec3 prefilteredColor = vec3(0.0);     
	for(uint i = 0u; i < SAMPLE_COUNT; ++i)
	{
		vec2 Xi = Hammersley(i, SAMPLE_COUNT);
		vec4 Hpdf = ImportanceSampleGGX(Xi, N, roughness);
		vec3 H  = Hpdf.xyz;
		vec3 L  = normalize(2.0 * dot(V, H) * H - V);

		float NdotL = max(dot(N, L), 0.0);
		if(NdotL > 0.0)
		{
			// Karis 2013 solid-angle explicit mip selection (V == N => HdotV == NdotH => pdfL = D / 4).
			float NdotH = max(dot(N, H), 1e-4);
			float pdfL = max(Hpdf.w / (4.0 * NdotH), 1e-5);
			float saSample = 1.0 / (float(SAMPLE_COUNT) * pdfL);
			float mipLevel = max(0.5 * log2(saSample / saTexel), 0.0);

			vec3 color = textureLod(samplerEnvMap, L, mipLevel).rgb;
			prefilteredColor += color * NdotL;
			totalWeight      += NdotL;
		}
	}
	prefilteredColor = prefilteredColor / max(totalWeight, 1e-5);

	outColor = vec4(prefilteredColor, 1.0);
}