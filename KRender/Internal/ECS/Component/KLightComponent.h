#pragma once
#include "KBase/Interface/Component/IKLightComponent.h"

class KLightComponent : public IKLightComponent, public KReflectionObjectBase
{
	RTTR_ENABLE(IKLightComponent, KReflectionObjectBase)
	RTTR_REGISTRATION_FRIEND
protected:
	KLightDesc m_Desc;
	KLightDesc m_Desc_RenderThread;
	bool m_UnInitialized = false;

	void SyncToRenderThread();
public:
	KLightComponent();
	virtual ~KLightComponent();

	void UnInit() override;

	bool Save(IKXMLElementPtr element) override;
	bool Load(IKXMLElementPtr element) override;

	const KLightDesc& GetDesc_GameThread() const override;
	const KLightDesc& GetDesc_RenderThread() const override;
	void SetDesc(const KLightDesc& desc) override;

	int GetLightTypeInt() const override;
	void SetLightTypeInt(int type) override;
	LightType GetLightType() const override;
	void SetLightType(LightType type) override;

	bool IsEnabled() const override;
	void SetEnabled(bool enabled) override;

	const glm::vec3& GetColor() const override;
	void SetColor(const glm::vec3& color) override;

	float GetIntensity() const override;
	void SetIntensity(float intensity) override;

	float GetRange() const override;
	void SetRange(float range) override;

	float GetSourceRadius() const override;
	void SetSourceRadius(float radius) override;

	float GetInnerConeAngle() const override;
	void SetInnerConeAngle(float degrees) override;

	float GetOuterConeAngle() const override;
	void SetOuterConeAngle(float degrees) override;

	float GetAreaWidth() const override;
	void SetAreaWidth(float width) override;

	float GetAreaHeight() const override;
	void SetAreaHeight(float height) override;

	bool IsTwoSided() const override;
	void SetTwoSided(bool twoSided) override;

	bool GetCastShadow() const override;
	void SetCastShadow(bool castShadow) override;

	bool IsPrimarySun() const override;
	void SetPrimarySun(bool isPrimarySun) override;

	float GetShadowBias() const override;
	void SetShadowBias(float bias) override;

	float GetShadowNormalBias() const override;
	void SetShadowNormalBias(float normalBias) override;

	float GetVolumetricIntensity() const override;
	void SetVolumetricIntensity(float intensity) override;
};
