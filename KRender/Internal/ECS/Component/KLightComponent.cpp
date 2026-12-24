#include "KLightComponent.h"
#include "Internal/KRenderThread.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Publish/KMath.h"
#include "KBase/Publish/KStringParser.h"
#include <algorithm>
#include <cstdio>

RTTR_REGISTRATION
{
#define KRTTR_REG_CLASS_NAME KLightComponent
#define KRTTR_REG_CLASS_NAME_STR "LightComponent"

	KRTTR_REG_CLASS_BEGIN()
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(type, GetLightTypeInt, SetLightTypeInt, MDT_INT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(enabled, IsEnabled, SetEnabled, MDT_BOOL, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(color, GetColor, SetColor, MDT_COLOR3, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(intensity, GetIntensity, SetIntensity, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(range, GetRange, SetRange, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(sourceRadius, GetSourceRadius, SetSourceRadius, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(innerConeAngle, GetInnerConeAngle, SetInnerConeAngle, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(outerConeAngle, GetOuterConeAngle, SetOuterConeAngle, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(areaWidth, GetAreaWidth, SetAreaWidth, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(areaHeight, GetAreaHeight, SetAreaHeight, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(twoSided, IsTwoSided, SetTwoSided, MDT_BOOL, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(castShadow, GetCastShadow, SetCastShadow, MDT_BOOL, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(primarySun, IsPrimarySun, SetPrimarySun, MDT_BOOL, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(shadowBias, GetShadowBias, SetShadowBias, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(shadowNormalBias, GetShadowNormalBias, SetShadowNormalBias, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_PROPERTY_GET_SET_NOTIFY(volumetricIntensity, GetVolumetricIntensity, SetVolumetricIntensity, MDT_FLOAT, MDN_EDITOR)
	KRTTR_REG_CLASS_END()

#undef KRTTR_REG_CLASS_NAME_STR
#undef KRTTR_REG_CLASS_NAME
}

namespace
{
	const char* const kXmlType = "light_type";
	const char* const kXmlEnabled = "enabled";
	const char* const kXmlColor = "color";
	const char* const kXmlIntensity = "intensity";
	const char* const kXmlRange = "range";
	const char* const kXmlSourceRadius = "source_radius";
	const char* const kXmlInnerConeAngle = "inner_cone_angle";
	const char* const kXmlOuterConeAngle = "outer_cone_angle";
	const char* const kXmlAreaWidth = "area_width";
	const char* const kXmlAreaHeight = "area_height";
	const char* const kXmlTwoSided = "two_sided";
	const char* const kXmlCastShadow = "cast_shadow";
	const char* const kXmlIsPrimarySun = "primary_sun";
	const char* const kXmlShadowBias = "shadow_bias";
	const char* const kXmlShadowNormalBias = "shadow_normal_bias";
	const char* const kXmlVolumetricIntensity = "volumetric_intensity";

	template<typename T>
	inline T ClampVal(T v, T lo, T hi)
	{
		return v < lo ? lo : (v > hi ? hi : v);
	}

	void WriteFloatElement(IKXMLElementPtr parent, const char* key, float value)
	{
		char buf[64] = {};
		std::snprintf(buf, sizeof(buf), "%.6g", value);
		IKXMLElementPtr ele = parent->NewElement(key);
		ele->SetText(buf);
	}

	void ReadFloatElement(IKXMLElementPtr parent, const char* key, float& outValue)
	{
		IKXMLElementPtr ele = parent->FirstChildElement(key);
		if (ele && !ele->IsEmpty())
		{
			float parsed = outValue;
			if (KStringParser::ParseToFLOAT(ele->GetText().c_str(), &parsed, 1))
			{
				outValue = parsed;
			}
		}
	}

	void ReadIntElement(IKXMLElementPtr parent, const char* key, int& outValue)
	{
		IKXMLElementPtr ele = parent->FirstChildElement(key);
		if (ele && !ele->IsEmpty())
		{
			int parsed = outValue;
			if (KStringParser::ParseToINT(ele->GetText().c_str(), &parsed, 1))
			{
				outValue = parsed;
			}
		}
	}

	void ReadBoolElement(IKXMLElementPtr parent, const char* key, bool& outValue)
	{
		IKXMLElementPtr ele = parent->FirstChildElement(key);
		if (ele && !ele->IsEmpty())
		{
			bool parsed = outValue;
			if (KStringParser::ParseToBOOL(ele->GetText().c_str(), &parsed, 1))
			{
				outValue = parsed;
			}
		}
	}
}

KLightComponent::KLightComponent()
{
}

KLightComponent::~KLightComponent()
{
	UnInit();
}

void KLightComponent::UnInit()
{
	if (m_UnInitialized)
	{
		return;
	}
	m_UnInitialized = true;

	IKEntity* entity = GetEntityHandle();
	if (!entity)
	{
		return;
	}

	ENQUEUE_RENDER_COMMAND(KLightComponent_UnInit)([entity]()
	{
		KRenderGlobal::LightManager.UnregisterLight(entity);
	});
	FLUSH_RENDER_COMMAND();
}

void KLightComponent::SyncToRenderThread()
{
	KLightDesc descCopy = m_Desc;
	ENQUEUE_RENDER_COMMAND(KLightComponent_SyncDesc)([this, descCopy]()
	{
		m_Desc_RenderThread = descCopy;
		KRenderGlobal::LightManager.MarkDirty(true);
	});
}

bool KLightComponent::Save(IKXMLElementPtr element)
{
	if (!element)
	{
		return false;
	}

	IKXMLElementPtr typeEle = element->NewElement(kXmlType);
	typeEle->SetText(static_cast<int>(m_Desc.type));

	IKXMLElementPtr enabledEle = element->NewElement(kXmlEnabled);
	enabledEle->SetText(m_Desc.enabled);

	std::string colorStr;
	if (KMath::ToString(m_Desc.color, colorStr))
	{
		IKXMLElementPtr colorEle = element->NewElement(kXmlColor);
		colorEle->SetText(colorStr.c_str());
	}

	WriteFloatElement(element, kXmlIntensity, m_Desc.intensity);
	WriteFloatElement(element, kXmlRange, m_Desc.range);
	WriteFloatElement(element, kXmlSourceRadius, m_Desc.sourceRadius);
	WriteFloatElement(element, kXmlInnerConeAngle, m_Desc.innerConeAngle);
	WriteFloatElement(element, kXmlOuterConeAngle, m_Desc.outerConeAngle);
	WriteFloatElement(element, kXmlAreaWidth, m_Desc.areaWidth);
	WriteFloatElement(element, kXmlAreaHeight, m_Desc.areaHeight);

	IKXMLElementPtr twoSidedEle = element->NewElement(kXmlTwoSided);
	twoSidedEle->SetText(m_Desc.twoSided);

	IKXMLElementPtr castShadowEle = element->NewElement(kXmlCastShadow);
	castShadowEle->SetText(m_Desc.castShadow);

	IKXMLElementPtr primarySunEle = element->NewElement(kXmlIsPrimarySun);
	primarySunEle->SetText(m_Desc.isPrimarySun);

	WriteFloatElement(element, kXmlShadowBias, m_Desc.shadowBias);
	WriteFloatElement(element, kXmlShadowNormalBias, m_Desc.shadowNormalBias);
	WriteFloatElement(element, kXmlVolumetricIntensity, m_Desc.volumetricIntensity);

	return true;
}

bool KLightComponent::Load(IKXMLElementPtr element)
{
	if (!element)
	{
		return false;
	}

	KLightDesc loaded;

	int typeInt = static_cast<int>(loaded.type);
	ReadIntElement(element, kXmlType, typeInt);
	typeInt = ClampVal(typeInt, 0, static_cast<int>(LT_COUNT) - 1);
	loaded.type = static_cast<LightType>(typeInt);

	ReadBoolElement(element, kXmlEnabled, loaded.enabled);

	IKXMLElementPtr colorEle = element->FirstChildElement(kXmlColor);
	if (colorEle && !colorEle->IsEmpty())
	{
		glm::vec3 parsedColor = loaded.color;
		if (KMath::FromString(colorEle->GetText(), parsedColor))
		{
			loaded.color = parsedColor;
		}
	}

	ReadFloatElement(element, kXmlIntensity, loaded.intensity);
	ReadFloatElement(element, kXmlRange, loaded.range);
	ReadFloatElement(element, kXmlSourceRadius, loaded.sourceRadius);
	ReadFloatElement(element, kXmlInnerConeAngle, loaded.innerConeAngle);
	ReadFloatElement(element, kXmlOuterConeAngle, loaded.outerConeAngle);
	ReadFloatElement(element, kXmlAreaWidth, loaded.areaWidth);
	ReadFloatElement(element, kXmlAreaHeight, loaded.areaHeight);
	ReadBoolElement(element, kXmlTwoSided, loaded.twoSided);
	ReadBoolElement(element, kXmlCastShadow, loaded.castShadow);
	ReadBoolElement(element, kXmlIsPrimarySun, loaded.isPrimarySun);
	ReadFloatElement(element, kXmlShadowBias, loaded.shadowBias);
	ReadFloatElement(element, kXmlShadowNormalBias, loaded.shadowNormalBias);
	ReadFloatElement(element, kXmlVolumetricIntensity, loaded.volumetricIntensity);

	SetDesc(loaded);
	return true;
}

const KLightDesc& KLightComponent::GetDesc_GameThread() const
{
	return m_Desc;
}

const KLightDesc& KLightComponent::GetDesc_RenderThread() const
{
	return m_Desc_RenderThread;
}

void KLightComponent::SetDesc(const KLightDesc& desc)
{
	KLightDesc clamped = desc;
	clamped.type = static_cast<LightType>(ClampVal(static_cast<int>(clamped.type), 0, static_cast<int>(LT_COUNT) - 1));
	clamped.color = glm::max(clamped.color, glm::vec3(0.0f));
	clamped.intensity = std::max(0.0f, clamped.intensity);
	clamped.range = std::max(0.01f, clamped.range);
	clamped.sourceRadius = std::max(0.0f, clamped.sourceRadius);
	clamped.outerConeAngle = ClampVal(clamped.outerConeAngle, 1.0f, 89.0f);
	clamped.innerConeAngle = ClampVal(clamped.innerConeAngle, 0.0f, clamped.outerConeAngle);
	clamped.areaWidth = std::max(0.01f, clamped.areaWidth);
	clamped.areaHeight = std::max(0.01f, clamped.areaHeight);
	clamped.shadowBias = std::max(0.0f, clamped.shadowBias);
	clamped.shadowNormalBias = std::max(0.0f, clamped.shadowNormalBias);
	clamped.volumetricIntensity = std::max(0.0f, clamped.volumetricIntensity);

	if (m_Desc != clamped)
	{
		m_Desc = clamped;
		SyncToRenderThread();
	}
}

int KLightComponent::GetLightTypeInt() const
{
	return static_cast<int>(m_Desc.type);
}

void KLightComponent::SetLightTypeInt(int type)
{
	SetLightType(static_cast<LightType>(ClampVal(type, 0, static_cast<int>(LT_COUNT) - 1)));
}

LightType KLightComponent::GetLightType() const
{
	return m_Desc.type;
}

void KLightComponent::SetLightType(LightType type)
{
	LightType clamped = static_cast<LightType>(ClampVal(static_cast<int>(type), 0, static_cast<int>(LT_COUNT) - 1));
	if (m_Desc.type != clamped)
	{
		m_Desc.type = clamped;
		SyncToRenderThread();
	}
}

bool KLightComponent::IsEnabled() const
{
	return m_Desc.enabled;
}

void KLightComponent::SetEnabled(bool enabled)
{
	if (m_Desc.enabled != enabled)
	{
		m_Desc.enabled = enabled;
		SyncToRenderThread();
	}
}

const glm::vec3& KLightComponent::GetColor() const
{
	return m_Desc.color;
}

void KLightComponent::SetColor(const glm::vec3& color)
{
	glm::vec3 clamped = glm::max(color, glm::vec3(0.0f));
	if (m_Desc.color != clamped)
	{
		m_Desc.color = clamped;
		SyncToRenderThread();
	}
}

float KLightComponent::GetIntensity() const
{
	return m_Desc.intensity;
}

void KLightComponent::SetIntensity(float intensity)
{
	float clamped = std::max(0.0f, intensity);
	if (m_Desc.intensity != clamped)
	{
		m_Desc.intensity = clamped;
		SyncToRenderThread();
	}
}

float KLightComponent::GetRange() const
{
	return m_Desc.range;
}

void KLightComponent::SetRange(float range)
{
	float clamped = std::max(0.01f, range);
	if (m_Desc.range != clamped)
	{
		m_Desc.range = clamped;
		SyncToRenderThread();
	}
}

float KLightComponent::GetSourceRadius() const
{
	return m_Desc.sourceRadius;
}

void KLightComponent::SetSourceRadius(float radius)
{
	float clamped = std::max(0.0f, radius);
	if (m_Desc.sourceRadius != clamped)
	{
		m_Desc.sourceRadius = clamped;
		SyncToRenderThread();
	}
}

float KLightComponent::GetInnerConeAngle() const
{
	return m_Desc.innerConeAngle;
}

void KLightComponent::SetInnerConeAngle(float degrees)
{
	float clamped = ClampVal(degrees, 0.0f, m_Desc.outerConeAngle);
	if (m_Desc.innerConeAngle != clamped)
	{
		m_Desc.innerConeAngle = clamped;
		SyncToRenderThread();
	}
}

float KLightComponent::GetOuterConeAngle() const
{
	return m_Desc.outerConeAngle;
}

void KLightComponent::SetOuterConeAngle(float degrees)
{
	float clamped = ClampVal(degrees, 1.0f, 89.0f);
	float newInner = std::min(m_Desc.innerConeAngle, clamped);
	if (m_Desc.outerConeAngle != clamped || m_Desc.innerConeAngle != newInner)
	{
		m_Desc.outerConeAngle = clamped;
		m_Desc.innerConeAngle = newInner;
		SyncToRenderThread();
	}
}

float KLightComponent::GetAreaWidth() const
{
	return m_Desc.areaWidth;
}

void KLightComponent::SetAreaWidth(float width)
{
	float clamped = std::max(0.01f, width);
	if (m_Desc.areaWidth != clamped)
	{
		m_Desc.areaWidth = clamped;
		SyncToRenderThread();
	}
}

float KLightComponent::GetAreaHeight() const
{
	return m_Desc.areaHeight;
}

void KLightComponent::SetAreaHeight(float height)
{
	float clamped = std::max(0.01f, height);
	if (m_Desc.areaHeight != clamped)
	{
		m_Desc.areaHeight = clamped;
		SyncToRenderThread();
	}
}

bool KLightComponent::IsTwoSided() const
{
	return m_Desc.twoSided;
}

void KLightComponent::SetTwoSided(bool twoSided)
{
	if (m_Desc.twoSided != twoSided)
	{
		m_Desc.twoSided = twoSided;
		SyncToRenderThread();
	}
}

bool KLightComponent::GetCastShadow() const
{
	return m_Desc.castShadow;
}

void KLightComponent::SetCastShadow(bool castShadow)
{
	if (m_Desc.castShadow != castShadow)
	{
		m_Desc.castShadow = castShadow;
		SyncToRenderThread();
	}
}

bool KLightComponent::IsPrimarySun() const
{
	return m_Desc.isPrimarySun;
}

void KLightComponent::SetPrimarySun(bool isPrimarySun)
{
	if (m_Desc.isPrimarySun != isPrimarySun)
	{
		m_Desc.isPrimarySun = isPrimarySun;
		SyncToRenderThread();
	}
}

float KLightComponent::GetShadowBias() const
{
	return m_Desc.shadowBias;
}

void KLightComponent::SetShadowBias(float bias)
{
	const float clamped = std::max(0.0f, bias);
	if (m_Desc.shadowBias != clamped)
	{
		m_Desc.shadowBias = clamped;
		SyncToRenderThread();
	}
}

float KLightComponent::GetShadowNormalBias() const
{
	return m_Desc.shadowNormalBias;
}

void KLightComponent::SetShadowNormalBias(float normalBias)
{
	const float clamped = std::max(0.0f, normalBias);
	if (m_Desc.shadowNormalBias != clamped)
	{
		m_Desc.shadowNormalBias = clamped;
		SyncToRenderThread();
	}
}

float KLightComponent::GetVolumetricIntensity() const
{
	return m_Desc.volumetricIntensity;
}

void KLightComponent::SetVolumetricIntensity(float intensity)
{
	float clamped = std::max(0.0f, intensity);
	if (m_Desc.volumetricIntensity != clamped)
	{
		m_Desc.volumetricIntensity = clamped;
		SyncToRenderThread();
	}
}
