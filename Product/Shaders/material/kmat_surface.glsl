MaterialPixelParameters ComputeMaterialPixelParameters(
	vec3 position, vec3 previous, vec3 normal, vec2 uv
#if TANGENT_BINORMAL_INPUT
	, vec3 tangent, vec3 bitangent
#endif
)
{
#if defined(GPU_SCENE)
	KMatLoadParameters();
#endif
	vec3 n = dot(normal, normal) > 1e-12 ? normalize(normal) : vec3(0, 0, 1);
	MaterialEvalInput data = MaterialEvalInput(position, n, n, vec3(0), vec3(0), uv, gl_FrontFacing, false, 0u);
#if TANGENT_BINORMAL_INPUT
	data.hasTangentBasis = dot(tangent, tangent) > 1e-12 && dot(bitangent, bitangent) > 1e-12;
	if (data.hasTangentBasis)
	{
		data.tangent = normalize(tangent);
		data.bitangent = normalize(bitangent);
	}
#endif
#if defined(GPU_SCENE)
	data.materialID = MaterialIndex[darwIndex];
#endif
	MaterialPixelParameters result;
#if defined(PRE_PASS) || defined(SHADOW_PASS) || defined(CASCADED_SHADOW_PASS)
	result.opacity = EvaluateMaterialAlphaOnly(data);
#else
	MaterialSurface s = EvaluateMaterialSurface(data);
	result.position = position;
	result.normal = dot(s.normal, s.normal) > 1e-12 ? normalize(s.normal) : n;
	result.baseColor = s.baseColor;
	result.emissive = s.emissive;
	result.metal = s.metallic;
	result.roughness = s.roughness;
	result.ao = s.ao;
	result.opacity = s.opacity;
	vec4 prev = camera.prevViewProj * vec4(previous, 1.0);
	vec4 curr = camera.viewProj * vec4(position, 1.0);
	result.motion = 0.5 * (prev.xy / prev.w - curr.xy / curr.w);
#endif
#if KMAT_MASKED
	if (result.opacity < KMAT_CUTOFF) discard;
#elif KMAT_DYNAMIC_MASK
	if (param.alphaMask > 0.0 && result.opacity < KMAT_CUTOFF) discard;
#endif
	return result;
}
