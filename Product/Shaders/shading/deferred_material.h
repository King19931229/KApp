// RT3.zw stores model / 255 and strength in both deferred paths.
// The incident directional radiance already includes visibility.
vec3 ApplyDeferredMaterial(vec3 final, vec2 modelData, vec3 albedo, vec3 emissive,
	float metallic, float roughness, vec3 N, vec3 V, vec3 L, vec3 sun, vec3 specularIBL)
{
	float NdotV = max(dot(N, V), 0.0);
	int model = int(round(modelData.x * 255.0));
	float weight = modelData.y;
	float nl = dot(N, L);
	vec3 halfVector = V + L;
	vec3 H = halfVector * inversesqrt(max(dot(halfVector, halfVector), 1e-6));
	float nh = max(dot(N, H), 0.0);
	if (model == 1) final = emissive;
	else if (model == 2) // thin foliage, back-lit transmission
		final += weight * albedo * sun * max(-nl, 0.0) * (0.5 + 0.5 * pow(max(dot(-L, V), 0.0), 4.0));
	else if (model == 3) // dielectric coat over the base lobe
	{
		float fresnel = 0.04 + 0.96 * pow(1.0 - clamp(dot(V, H), 0.0, 1.0), 5.0);
		float a2 = 0.01;
		float d = nh * nh * (a2 - 1.0) + 1.0;
		float coat = a2 * max(nl, 0.0) / (PI * d * d * max(4.0 * NdotV, 0.1));
		final += weight * fresnel * (sun * coat + specularIBL - (final - emissive));
	}
	else if (model == 4) // wrapped diffuse
	{
		float wrapped = clamp((nl + 0.5) / 1.5, 0.0, 1.0);
		final += weight * albedo * sun * max(0.0, wrapped - max(nl, 0.0)) / PI;
	}
	else if (model == 5 && nl > 0.0) // anisotropic GGX along the projected world axis
	{
		vec3 T = normalize(cross(abs(N.y) < 0.95 ? vec3(0,1,0) : vec3(1,0,0), N));
		vec3 B = cross(N, T);
		float alpha = max(0.03, roughness * roughness);
		float aspect = sqrt(1.0 - 0.9 * weight);
		vec3 h = vec3(dot(T, H) * aspect / alpha, dot(B, H) / (alpha * aspect), nh);
		float denom = max(dot(h, h), 1e-4);
		float distribution = 1.0 / (PI * alpha * alpha * denom * denom);
		float isotropic = DistributionGGX(N, H, alpha);
		float ratio = clamp(distribution / max(isotropic, 1e-5), 0.0, 8.0);
		vec3 F = FresnelSchlick(max(dot(V, H), 0.0), mix(vec3(0.04), albedo, metallic));
		float G = GeometrySmithGGXJoint(N, V, L, alpha);
		vec3 specularLight = sun * nl * isotropic * G * F / max(4.0 * NdotV * nl, 0.001);
		final += specularLight * (ratio - 1.0) * weight;
	}
	return final;
}
