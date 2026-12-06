#include "public.h"

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outReactive;

layout(binding = BINDING_TEXTURE0) uniform sampler2D texSampler;

void main()
{
	vec4 result = texture(texSampler, uv);
	outColor = vec4(result.rgb * result.a, result.a);
#ifdef UNDERBLEND_OPAQUE
	outReactive = vec4(0.0);
#else
	outReactive = vec4(sqrt(clamp(result.a, 0.0, 1.0)));
#endif
}
