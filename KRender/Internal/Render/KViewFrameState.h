#pragma once
#include "Internal/KConstantDefinition.h"
#include "Publish/KCamera.h"
#include <cmath>
#include <chrono>
#include <cstdint>

// A snapshot belongs to a submitted scene frame, never a swapchain image.
struct KViewFrameState
{
	KConstantDefinition::CAMERA camera;
	bool taaActive = false;
	bool historyValid = false;
	bool resetHistory = true;
	uint64_t frameNumber = 0;
	uint32_t sampleIndex = 0;
};

class KTemporalViewState
{
	KViewFrameState m_Submitted;
	const KCamera* m_Camera = nullptr;
	const void* m_Scene = nullptr;
	uint64_t m_Generation = 0;
	bool m_Valid = false;
public:
	static float Halton(uint32_t index, uint32_t base)
	{
		float result = 0.0f, fraction = 1.0f;
		while (index)
		{
			fraction /= float(base);
			result += fraction * float(index % base);
			index /= base;
		}
		return result;
	}

	static glm::mat4 JitterProjection(const glm::mat4& projection, const glm::vec2& jitterUV)
	{
		glm::mat4 shift(1.0f);
		shift[3][0] = 2.0f * jitterUV.x;
		shift[3][1] = 2.0f * jitterUV.y;
		return shift * projection;
	}

	void Invalidate() { m_Valid = false; }

	KViewFrameState Prepare(const KCamera& camera, const void* scene, uint64_t frameNumber,
		uint32_t width, uint32_t height, bool taaActive, uint64_t generation, bool cameraOutdate) const
	{
		KViewFrameState frame;
		frame.taaActive = taaActive && width && height;
		frame.frameNumber = frameNumber;
		auto& c = frame.camera;
		c.VIEW = camera.GetViewMatrix();
		c.VIEW_INV = glm::inverse(c.VIEW);
		c.UNJITTERED_PROJ = camera.GetProjectiveMatrix();
		c.UNJITTERED_VIEW_PROJ = c.UNJITTERED_PROJ * c.VIEW;
		c.PARAMETERS = glm::vec4(camera.GetNear(), camera.GetFar(), camera.GetFov(), camera.GetAspect());
		c.RENDER_SIZE = glm::vec4(float(width), float(height), width ? 1.0f / width : 0.0f, height ? 1.0f / height : 0.0f);
		bool valid = m_Valid && !cameraOutdate && m_Camera == &camera && m_Scene == scene &&
			m_Generation == generation && (frameNumber - m_Submitted.frameNumber) == 1 &&
			m_Submitted.taaActive == frame.taaActive &&
			m_Submitted.camera.RENDER_SIZE == c.RENDER_SIZE;
		for (uint32_t col = 0; col < 4; ++col)
			for (uint32_t row = 0; row < 4; ++row)
				valid = valid && m_Submitted.camera.UNJITTERED_PROJ[col][row] == c.UNJITTERED_PROJ[col][row];
		if (valid)
		{
			const glm::vec3 delta = glm::vec3(c.VIEW_INV[3] - m_Submitted.camera.VIEW_INV[3]);
			valid = glm::dot(delta, delta) <= 128.0f * 128.0f &&
				glm::dot(glm::vec3(c.VIEW_INV[2]), glm::vec3(m_Submitted.camera.VIEW_INV[2])) >= 0.707107f;
		}
		frame.historyValid = valid;
		frame.resetHistory = !valid;
		frame.sampleIndex = valid ? (m_Submitted.sampleIndex + 1) % 8 : 0;
		glm::vec2 jitter(0.0f);
		if (frame.taaActive)
			jitter = (glm::vec2(Halton(frame.sampleIndex + 1, 2), Halton(frame.sampleIndex + 1, 3)) - 0.5f) * glm::vec2(c.RENDER_SIZE.z, c.RENDER_SIZE.w);
		c.PROJ = JitterProjection(c.UNJITTERED_PROJ, jitter);
		c.PROJ_INV = glm::inverse(c.PROJ);
		c.VIEW_PROJ = c.PROJ * c.VIEW;
		c.PREV_VIEW = valid ? m_Submitted.camera.VIEW : c.VIEW;
		c.PREV_VIEW_PROJ = valid ? m_Submitted.camera.VIEW_PROJ : c.VIEW_PROJ;
		c.PREV_UNJITTERED_VIEW_PROJ = valid ? m_Submitted.camera.UNJITTERED_VIEW_PROJ : c.UNJITTERED_VIEW_PROJ;
		c.PREV_PARAMETERS = valid ? m_Submitted.camera.PARAMETERS : c.PARAMETERS;
		c.JITTER_UV = glm::vec4(jitter, valid ? glm::vec2(m_Submitted.camera.JITTER_UV) : jitter);
		using Clock = std::chrono::steady_clock;
		static const auto start = Clock::now();
		float seconds = std::chrono::duration<float>(Clock::now() - start).count();
		c.TEMPORAL_PARAMETERS = glm::vec4(frame.taaActive ? 1.0f : 0.0f, valid ? 1.0f : 0.0f, seconds, valid ? m_Submitted.camera.TEMPORAL_PARAMETERS.z : seconds);
		for (uint32_t i = 0; i < 6; ++i)
			c.FRUSTUM_PLANES[i] = camera.GetPlane((KCamera::FrustumPlane)i).GetVec4();
		return frame;
	}

	void Commit(const KViewFrameState& frame, const KCamera* camera, const void* scene, uint64_t generation)
	{
		m_Submitted = frame;
		m_Camera = camera;
		m_Scene = scene;
		m_Generation = generation;
		m_Valid = true;
	}
};
