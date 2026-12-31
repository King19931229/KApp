#include "public.h"
#include "cloud/cloud_common.h"

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(binding = BINDING_TEXTURE0) uniform sampler2D historyColor;
layout(binding = BINDING_TEXTURE1) uniform sampler2D historyDepth;
layout(binding = BINDING_TEXTURE2) uniform sampler2D hiZMinBuffer;
layout(binding = BINDING_TEXTURE3) uniform sampler2D hiZMaxBuffer;
layout(binding = BINDING_TEXTURE4) uniform sampler2D weather2D;
layout(binding = BINDING_TEXTURE5) uniform sampler2D cloudShadowMap;

layout(binding = BINDING_OBJECT)
uniform CloudFrame_DYN_UNIFORM
{
	VolumetricCloudFrameData frame;
};

void main()
{
	VolumetricCloudParams cloud = frame.cloud;
	int debugView = int(cloud.debugAndMisc.x + 0.5);

	// Weather map diagnostic overlay (alpha = 0 overwrites SceneColor via premultiplied blend)
	if (debugView == 3)
	{
		vec4 w = textureLod(weather2D, inUV, 0.0);
		outColor = vec4(w.r, w.g, w.a, 0.0);
		return;
	}
	// Cloud shadow map diagnostic overlay with camera-center crosshair
	if (debugView == 4)
	{
		vec2 s = textureLod(cloudShadowMap, inUV, 0.0).rg;
		vec3 col = vec3(s.r);
		vec2 d = abs(inUV - vec2(0.5));
		if ((d.x < 0.002 && d.y < 0.02) || (d.y < 0.002 && d.x < 0.02))
		{
			col = vec3(1.0, 0.25, 0.15);
		}
		outColor = vec4(col, 0.0);
		return;
	}

	float dPixel = textureLod(hiZMinBuffer, inUV, 0.0).r;
	// Check BOTH HiZMin and HiZMax across the half-res + Catmull-Rom + jitter footprint so EVERY sky-side silhouette triggers bilateral!
	float edgeMip = min(cloud.fullScreenAndMip.w + 1.0, 6.0);
	float dBlockMin = textureLod(hiZMinBuffer, inUV, edgeMip).r;
	float dBlockMax = textureLod(hiZMaxBuffer, inUV, edgeMip).r;
	bool fullIsSky = (dPixel >= 0.9999);

	// Fast zero-bandwidth discard for foreground geometry safely below cloud base (saves 4K SceneColor RMW!)
	if (debugView == 0 && !fullIsSky)
	{
		// Match cloud_raymarch.comp camera altitude (includes camera world Y above planet ground)
		float camAltKm = GetCameraPlanetHeightKm(frame.atmo) - cloud.layerParams.w;
		float clearanceKm = cloud.layerParams.x - camAltKm - 0.15;
		if (clearanceKm > 0.05)
		{
			vec2 ndc = inUV * 2.0 - 1.0;
			vec4 viewH = camera.projInv * vec4(ndc, dPixel, 1.0);
			vec3 viewP = viewH.xyz / max(abs(viewH.w), 1e-6);
			float sceneDistKm = length(viewP) / max(cloud.debugAndMisc.y, 1.0);
			if (sceneDistKm < clearanceKm)
			{
				discard;
			}
		}
	}

	// HistoryColor is accumulated in UNJITTERED UV space, whereas DRS_STATE_SKY renders into TAA-JITTERED SceneColor
	// where rasterUV = outputUV + camera.jitterUV.xy. Subtracting jitterUV aligns clouds 1:1 with TAA unjittering!
	vec2 histSize = max(cloud.screenParams.xy, vec2(1.0));
	vec2 cloudUV = clamp(inUV - camera.jitterUV.xy, 0.5 / histSize, 1.0 - 0.5 / histSize);

	vec4 cloudSample;
	if (fullIsSky && dBlockMin >= 0.9999)
	{
		// Pure sky block (zero foreground anywhere in footprint): C1-smooth Catmull-Rom removes Halton bilinear kink!
		cloudSample = SampleCloudCatmullRom(historyColor, cloudUV, histSize);
	}
	else if (!fullIsSky && dBlockMax < 0.9999 && abs(dBlockMax - dBlockMin) < 0.005)
	{
		cloudSample = textureLod(historyColor, cloudUV, 0.0);
	}
	else
	{
		// 4-tap depth-aware bilateral upsample on ALL sky-side & foreground-side silhouette edges -> ZERO halo/flicker!
		vec2 texelPos = cloudUV * histSize - 0.5;
		ivec2 baseCoord = ivec2(floor(texelPos));
		vec2 f = fract(texelPos);
		ivec2 maxCoord = ivec2(histSize) - ivec2(1);

		float bWeights[4] = float[4](
			(1.0 - f.x) * (1.0 - f.y),
			f.x * (1.0 - f.y),
			(1.0 - f.x) * f.y,
			f.x * f.y
		);
		ivec2 offsets[4] = ivec2[4](
			ivec2(0, 0),
			ivec2(1, 0),
			ivec2(0, 1),
			ivec2(1, 1)
		);

		vec4 accum = vec4(0.0);
		float weightSum = 0.0;
		for (int i = 0; i < 4; ++i)
		{
			ivec2 c = clamp(baseCoord + offsets[i], ivec2(0), maxCoord);
			vec4 col = texelFetch(historyColor, c, 0);
			float tapHiZ = texelFetch(historyDepth, c, 0).g;
			bool tapIsSky = (tapHiZ >= 0.9999);

			// Strongly prefer neighbors on the same side of the sky/geometry silhouette
			float depthW = (tapIsSky == fullIsSky) ? 1.0 : exp(-abs(dPixel - tapHiZ) * 80.0);
			float w = bWeights[i] * max(depthW, 1e-4);
			accum += col * w;
			weightSum += w;
		}
		cloudSample = (weightSum > 1e-5) ? (accum / weightSum) : textureLod(historyColor, cloudUV, 0.0);
	}

	vec3 inscatter = SanitizeSkyColor(cloudSample.rgb);
	float transmittance = clamp(cloudSample.a, 0.0, 1.0);

	if (debugView == 1)
	{
		outColor = vec4(inscatter, 0.0);
		return;
	}
	if (debugView == 2)
	{
		outColor = vec4(vec3(transmittance), 0.0);
		return;
	}

	if (transmittance > 0.9995 && dot(inscatter, inscatter) < 1e-10)
	{
		discard;
	}

	// Hardware blend: dstRGB = inscatter * 1.0 + dstRGB * transmittance
	outColor = vec4(inscatter, transmittance);
}
