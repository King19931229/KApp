MaterialPBRParameters factors = MaterialPBRParameters(
	param.diffuseFactor, param.emissiveFactor, param.specularFactor,
	param.metallicFactor, param.roughnessFactor, param.alphaMask, param.alphaMaskCutoff, true);
MaterialTextureSamples samples = MaterialTextureSamples(
	sample_diffuse(in.uv), sample_normal(in.uv), sample_spec_gloss(in.uv),
	sample_emissive(in.uv), sample_ao(in.uv),
	true, true, (param._kmatFlags & KMAT_HAS_NORMAL) != 0u, true, true, true, true, true);
return EvaluateRasterPBR(evalInput, factors, samples);
