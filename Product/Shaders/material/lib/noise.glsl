float kmatNoise(vec2 p)
{
	vec3 q = fract(floor(p).xyx * vec3(0.1031, 0.1030, 0.0973));
	q += dot(q, q.yzx + 33.33);
	return fract((q.x + q.y) * q.z);
}
