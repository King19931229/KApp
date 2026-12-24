#pragma once
#include "IKComponentBase.h"
#include "glm/glm.hpp"
#include <cstdint>

enum LightType : int32_t
{
	LT_DIRECTIONAL = 0,
	LT_POINT = 1,
	LT_SPOT = 2,
	LT_RECT_AREA = 3,

	LT_COUNT
};

struct KLightDesc
{
	LightType type = LT_POINT;
	bool enabled = true;
	glm::vec3 color = glm::vec3(1.0f, 1.0f, 1.0f);
	float intensity = 1.0f;
	float range = 200.0f;
	float sourceRadius = 0.0f;
	float innerConeAngle = 20.0f; // degrees
	float outerConeAngle = 35.0f; // degrees
	float areaWidth = 40.0f;
	float areaHeight = 40.0f;
	bool twoSided = false;
	bool castShadow = false;
	bool isPrimarySun = false;
	float shadowBias = 0.0005f;
	float shadowNormalBias = 0.05f;
	float volumetricIntensity = 1.0f;

	bool operator==(const KLightDesc& rhs) const
	{
		return type == rhs.type
			&& enabled == rhs.enabled
			&& color == rhs.color
			&& intensity == rhs.intensity
			&& range == rhs.range
			&& sourceRadius == rhs.sourceRadius
			&& innerConeAngle == rhs.innerConeAngle
			&& outerConeAngle == rhs.outerConeAngle
			&& areaWidth == rhs.areaWidth
			&& areaHeight == rhs.areaHeight
			&& twoSided == rhs.twoSided
			&& castShadow == rhs.castShadow
			&& isPrimarySun == rhs.isPrimarySun
			&& shadowBias == rhs.shadowBias
			&& shadowNormalBias == rhs.shadowNormalBias
			&& volumetricIntensity == rhs.volumetricIntensity;
	}

	bool operator!=(const KLightDesc& rhs) const
	{
		return !(*this == rhs);
	}
};

struct IKLightComponent : public IKComponentBase
{
	RTTR_ENABLE(IKComponentBase)
	RTTR_REGISTRATION_FRIEND
public:
	IKLightComponent()
		: IKComponentBase(CT_LIGHT)
	{
	}
	virtual ~IKLightComponent() {}

	virtual void UnInit() = 0;

	virtual const KLightDesc& GetDesc_GameThread() const = 0;
	virtual const KLightDesc& GetDesc_RenderThread() const = 0;
	virtual void SetDesc(const KLightDesc& desc) = 0;

	virtual int GetLightTypeInt() const = 0;
	virtual void SetLightTypeInt(int type) = 0;
	virtual LightType GetLightType() const = 0;
	virtual void SetLightType(LightType type) = 0;

	virtual bool IsEnabled() const = 0;
	virtual void SetEnabled(bool enabled) = 0;

	virtual const glm::vec3& GetColor() const = 0;
	virtual void SetColor(const glm::vec3& color) = 0;

	virtual float GetIntensity() const = 0;
	virtual void SetIntensity(float intensity) = 0;

	virtual float GetRange() const = 0;
	virtual void SetRange(float range) = 0;

	virtual float GetSourceRadius() const = 0;
	virtual void SetSourceRadius(float radius) = 0;

	virtual float GetInnerConeAngle() const = 0;
	virtual void SetInnerConeAngle(float degrees) = 0;

	virtual float GetOuterConeAngle() const = 0;
	virtual void SetOuterConeAngle(float degrees) = 0;

	virtual float GetAreaWidth() const = 0;
	virtual void SetAreaWidth(float width) = 0;

	virtual float GetAreaHeight() const = 0;
	virtual void SetAreaHeight(float height) = 0;

	virtual bool IsTwoSided() const = 0;
	virtual void SetTwoSided(bool twoSided) = 0;

	virtual bool GetCastShadow() const = 0;
	virtual void SetCastShadow(bool castShadow) = 0;

	virtual bool IsPrimarySun() const = 0;
	virtual void SetPrimarySun(bool isPrimarySun) = 0;

	virtual float GetShadowBias() const = 0;
	virtual void SetShadowBias(float bias) = 0;

	virtual float GetShadowNormalBias() const = 0;
	virtual void SetShadowNormalBias(float normalBias) = 0;

	virtual float GetVolumetricIntensity() const = 0;
	virtual void SetVolumetricIntensity(float intensity) = 0;
};
