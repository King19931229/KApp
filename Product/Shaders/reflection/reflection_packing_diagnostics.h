// Included only by writers, with a pass-local binding. Layout matches C++ PackingDiagnostics.
layout(std430, binding = REFLECTION_PACKING_DIAGNOSTICS_BINDING) buffer ReflectionPackingDiagnosticsBuffer
{
	uint nonFiniteLi;
	uint negativeLi;
	uint saturatedLi;
	uint invalidHitNormals;
} packingDiagnostics;

void RecordReflectionPackingIssues(ReflectionSample s, bool enabled)
{
	if (!enabled) return;
	uint issues = ReflectionRadianceIssues(s.Li);
	if ((issues & 1u) != 0u) atomicAdd(packingDiagnostics.nonFiniteLi, 1u);
	if ((issues & 2u) != 0u) atomicAdd(packingDiagnostics.negativeLi, 1u);
	if ((issues & 4u) != 0u) atomicAdd(packingDiagnostics.saturatedLi, 1u);
	if (any(isnan(s.hitNormal)) || any(isinf(s.hitNormal))) atomicAdd(packingDiagnostics.invalidHitNormals, 1u);
}
