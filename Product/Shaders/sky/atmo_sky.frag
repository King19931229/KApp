#include "public.h"
#include "sky/atmosphere_common.h"

layout(location = 0) in vec3 uvw;
layout(location = 0) out vec4 outColor;

layout(binding = BINDING_TEXTURE0) uniform sampler2D skyViewLUT;
layout(binding = BINDING_TEXTURE1) uniform sampler2D transmittanceLUT;

layout(binding = BINDING_OBJECT)
uniform Atmosphere_DYN_UNIFORM
{
	AtmosphereParams atmo;
};

void main()
{
	vec3 worldDir = normalize(uvw);
	vec3 sunDir = normalize(atmo.sunDirAndIlluminance.xyz);
	float viewHeight = GetCameraPlanetHeightKm(atmo);

	float skyViewH = float(textureSize(skyViewLUT, 0).y);
	vec2 skyUV = WorldDirToSkyViewUV(worldDir, sunDir, skyViewH, viewHeight, atmo.planetRadiiAndAlt.x);
	vec3 radiance = textureLod(skyViewLUT, skyUV, 0.0).rgb;

	// Analytical Sun Disk with physical solar limb darkening & smooth planet-horizon occlusion.
	// Evaluate fwidth() in uniform control flow (GLSL/SPIR-V spec requirement).
	float cosSun = dot(worldDir, sunDir);
	float cosRadius = atmo.sunColorAndDisk.w;
	float angDelta = max(fwidth(cosSun) * 1.25, max((1.0 - cosRadius) * 0.12, 1e-6));
	float horizonVis = PlanetShadowSoft(viewHeight, atmo.planetRadiiAndAlt.x, worldDir.y);

	if (horizonVis > 1e-4 && cosSun > cosRadius - angDelta)
	{
		float sunEdge = smoothstep(cosRadius - angDelta, cosRadius + angDelta * 0.35, cosSun);
		if (sunEdge > 1e-5)
		{
			// Solar limb darkening: mu = sqrt(1 - (r/R)^2) across solar disk
			float sinR2 = max(1.0 - cosRadius * cosRadius, 1e-7);
			float sinTheta2 = max(1.0 - cosSun * cosSun, 0.0);
			float r2 = clamp(sinTheta2 / sinR2, 0.0, 1.0);
			float mu = sqrt(max(1.0 - r2, 0.0));
			float limb = 0.30 + 0.93 * mu - 0.23 * mu * mu;

			vec3 trans = SampleTransmittanceLUT(transmittanceLUT, atmo, viewHeight, worldDir.y);
			vec3 sunCol = trans * atmo.sunColorAndDisk.rgb * (atmo.sunDiskAndAerial.x * limb);
			radiance += sunCol * (sunEdge * horizonVis);
		}
	}

	// Night sky gradient + procedural multi-scale starfield + Milky Way + shaded moon disk
	float skyLum = dot(radiance, vec3(0.2126, 0.7152, 0.0722));
	radiance += EvaluateNightSky(worldDir, atmo, true, skyLum);

	outColor = vec4(SanitizeSkyColor(radiance), 1.0);
}
