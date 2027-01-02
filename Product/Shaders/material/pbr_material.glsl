// Geometric specular antialiasing for the raster PBR workflows.
// Compute/RT paths use EvaluatePBRMaterialCore without screen derivatives.
MaterialSurface EvaluateRasterPBR(MaterialEvalInput data, MaterialPBRParameters factors, MaterialTextureSamples samples)
{
	bool mirror = global.miscs[1] != 0u;
	MaterialSurface surface = EvaluatePBRMaterialCore(data, factors, samples, mirror);
	if (!mirror)
	{
		vec3 dx = dFdx(data.geometricNormal);
		vec3 dy = dFdy(data.geometricNormal);
		float variance = min(0.5 * (dot(dx, dx) + dot(dy, dy)), 0.18);
		float alpha = surface.roughness * surface.roughness;
		surface.roughness = sqrt(sqrt(min(alpha * alpha + variance, 1.0)));
	}
	return surface;
}
