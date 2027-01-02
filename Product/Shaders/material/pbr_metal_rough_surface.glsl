MaterialPBRParameters factors = MaterialPBRParameters(
	param.baseColorFactor, param.emissiveFactor, vec4(1.0),
	param.metallicFactor, param.roughnessFactor, param.alphaMask, param.alphaMaskCutoff, false);
MaterialTextureSamples samples = MaterialTextureSamples(
	sample_base_color(in.uv), sample_normal(in.uv), sample_metal_roughness(in.uv),
	sample_emissive(in.uv), sample_ao(in.uv),
	true, true, (param._kmatFlags & KMAT_HAS_NORMAL) != 0u, true, true, true, true, true);
return EvaluateRasterPBR(evalInput, factors, samples);
