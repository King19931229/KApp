#include "KCameraMoveController.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
	int MapInputKeyToMoveIndex(InputKeyboard key)
	{
		switch (key)
		{
		case INPUT_KEY_W: return 0; // MOVE_KEY_W
		case INPUT_KEY_S: return 1; // MOVE_KEY_S
		case INPUT_KEY_A: return 2; // MOVE_KEY_A
		case INPUT_KEY_D: return 3; // MOVE_KEY_D
		case INPUT_KEY_E: return 4; // MOVE_KEY_E
		case INPUT_KEY_Q: return 5; // MOVE_KEY_Q
		default:          return -1;
		}
	}

#ifdef _WIN32
	bool IsPhysicalMoveKeyDown(int idx)
	{
		static constexpr int kVirtualKeys[6] = { 'W', 'S', 'A', 'D', 'E', 'Q' };
		return (idx >= 0 && idx < 6) && ((GetAsyncKeyState(kVirtualKeys[idx]) & 0x8000) != 0);
	}
#endif
}

KCameraMoveController::KCameraMoveController()
	: m_Camera(nullptr),
	m_Window(nullptr),
	m_Enable(true),
	m_MouseEnable(true),
	m_KeyboardEnable(true),
	m_GizmoTriggered(false),
	m_Speed(1.0f)
{
	ZeroData();
}

KCameraMoveController::~KCameraMoveController()
{
	ASSERT_RESULT(!m_Camera);
	ASSERT_RESULT(!m_Window);
}

void KCameraMoveController::ClearMoveKeys()
{
	for (int i = 0; i < MOVE_KEY_COUNT; ++i)
	{
		m_KeyDown[i].store(false, std::memory_order_release);
	}
}

void KCameraMoveController::ZeroData()
{
	ClearMoveKeys();
	ZERO_ARRAY_MEMORY(m_MouseDown);

	m_MousePos[0] = 0.0f;
	m_MousePos[1] = 0.0f;

	m_TouchAction = 0;
	m_LastTouchCount = 0;
	m_LastTouchDistance = 0;

	ZERO_ARRAY_MEMORY(m_Touch);

	for (int i = 0; i < ARRAY_SIZE(m_TouchPos); ++i)
	{
		m_TouchPos[i][0] = 0.0f;
		m_TouchPos[i][1] = 0.0f;
	}
}

void KCameraMoveController::SetEnable(bool enable)
{
	m_Enable.store(enable, std::memory_order_release);
	SetMouseEnable(enable);
	SetKeyboardEnable(enable);
}

void KCameraMoveController::SetMouseEnable(bool enable)
{
	m_MouseEnable.store(enable, std::memory_order_release);
}

void KCameraMoveController::SetKeyboardEnable(bool enable)
{
	const bool prev = m_KeyboardEnable.exchange(enable, std::memory_order_acq_rel);
	if (prev && !enable)
	{
		ClearMoveKeys();
	}
}

bool KCameraMoveController::Init(KCamera* camera, IKRenderWindow* window, IKGizmoPtr gizmo)
{
	UnInit();

	if (camera && window && gizmo)
	{
		m_Camera = camera;
		m_Window = window;
		m_Gizmo = gizmo;

		ZeroData();

		m_KeyCallback = [this](InputKeyboard key, InputAction action)
		{
			const int idx = MapInputKeyToMoveIndex(key);
			if (idx < 0)
			{
				return;
			}

			// Always honor release regardless of IsKeyboardEnable() so key state can never underflow or stick.
			if (action == INPUT_ACTION_RELEASE)
			{
				m_KeyDown[idx].store(false, std::memory_order_release);
				return;
			}

			if (action == INPUT_ACTION_PRESS && IsKeyboardEnable())
			{
				m_KeyDown[idx].store(true, std::memory_order_release);
			}
		};

		m_MouseCallback = [this](InputMouseButton mouse, InputAction action, float xPos, float yPos)
		{
			if (action == INPUT_ACTION_PRESS)
			{
				if (!IsMouseEnable())
				{
					return;
				}
				m_MousePos[0] = xPos;
				m_MousePos[1] = yPos;
				m_MouseDown[mouse] = true;
			}
			if (action == INPUT_ACTION_RELEASE)
			{
				m_MouseDown[mouse] = false;
			}
			if (action == INPUT_ACTION_REPEAT)
			{
				// Never interrupt an active orbit/pan drag if the cursor brushes across UI mid-drag.
				const bool activeDrag = !m_GizmoTriggered.load(std::memory_order_acquire) &&
					(m_MouseDown[INPUT_MOUSE_BUTTON_RIGHT] || m_MouseDown[INPUT_MOUSE_BUTTON_LEFT]);
				if (IsMouseEnable() || activeDrag)
				{
					float deltaX = xPos - m_MousePos[0];
					float deltaY = yPos - m_MousePos[1];

					uint32_t width = 0;
					uint32_t height = 0;

					m_Window->GetInputSize(width, height);

					if (m_MouseDown[INPUT_MOUSE_BUTTON_RIGHT])
					{
						if (abs(deltaX) > 0.0001f)
						{
							m_Camera->Rotate(glm::vec3(0.0f, 1.0f, 0.0f), -glm::quarter_pi<float>() * deltaX / width);
						}
						if (abs(deltaY) > 0.0001f)
						{
							m_Camera->RotateRight(-glm::quarter_pi<float>() * deltaY / height);
						}
					}
					if (m_MouseDown[INPUT_MOUSE_BUTTON_LEFT])
					{
						const float fSpeed = 500.f * m_Speed;

						glm::vec3 forward = m_Camera->GetForward(); forward.y = 0.0f;
						if (glm::length(forward) > 0.001f)
						{
							forward = glm::normalize(forward);
							m_Camera->Move(deltaY * fSpeed * forward / (float)width);
						}

						glm::vec3 right = m_Camera->GetRight();
						right.y = 0.0f;
						if (glm::length(right) > 0.001f)
						{
							right = glm::normalize(right);
							m_Camera->Move(-deltaX * fSpeed * right / (float)height);
						}
					}
				}

				m_MousePos[0] = xPos;
				m_MousePos[1] = yPos;
			}
		};

		m_ScrollCallback = [this](float xOffset, float yOffset)
		{
			if (IsMouseEnable())
			{
				const float fSpeed = 15.0f * m_Speed;
				m_Camera->MoveForward(fSpeed * yOffset);
			}
		};

		m_TouchCallback = [this](const std::vector<std::tuple<float, float>>& touchPositions, InputAction action)
		{
			if (action == INPUT_ACTION_REPEAT)
			{
				if (touchPositions.size() >= (size_t)m_LastTouchCount && touchPositions.size() <= 2 && touchPositions.size() > 0)
				{
					m_TouchAction = (int)touchPositions.size();

					for (size_t i = 0; i < std::min((size_t)2, touchPositions.size()); ++i)
					{
						if (!m_Touch[i])
						{
							m_TouchPos[i][0] = std::get<0>(touchPositions[i]);
							m_TouchPos[i][1] = std::get<1>(touchPositions[i]);
						}
						m_Touch[i] = true;
					}
					m_LastTouchCount = (int)touchPositions.size();

					if (m_TouchAction != 2)
					{
						m_LastTouchDistance = 0;
					}
				}
				else
				{
					m_TouchAction = 0;
					m_LastTouchDistance = 0;
					for (int i = 0; i < ARRAY_SIZE(m_TouchPos); ++i)
					{
						m_TouchPos[i][0] = 0.0f;
						m_TouchPos[1][1] = 0.0f;
					}
					ZERO_ARRAY_MEMORY(m_Touch);
					m_LastTouchCount = 0;
				}
			}
			else
			{
				m_TouchAction = 0;
				m_LastTouchDistance = 0;
				for (int i = 0; i < ARRAY_SIZE(m_TouchPos); ++i)
				{
					m_TouchPos[i][0] = 0.0f;
					m_TouchPos[1][1] = 0.0f;
				}
				ZERO_ARRAY_MEMORY(m_Touch);
			}

			if (m_TouchAction == 1 && touchPositions.size() == 1)
			{
				if (IsMouseEnable())
				{
					float dx = std::get<0>(touchPositions[0]) - m_TouchPos[0][0];
					float dy = std::get<1>(touchPositions[0]) - m_TouchPos[0][1];

					uint32_t width = 0;
					uint32_t height = 0;
					m_Window->GetInputSize(width, height);

					if (abs(dx) > 0.0001f)
					{
						m_Camera->Rotate(glm::vec3(0.0f, 1.0f, 0.0f), 3.0f * -glm::quarter_pi<float>() * dx / width);
					}
					if (abs(dy) > 0.0001f)
					{
						m_Camera->RotateRight(2.0f * -glm::quarter_pi<float>() * dy / height);
					}
				}
			}
			else if (m_TouchAction == 2 && touchPositions.size() == 2)
			{
				float dx = std::get<0>(touchPositions[0]) - std::get<0>(touchPositions[1]);
				float dy = std::get<1>(touchPositions[0]) - std::get<1>(touchPositions[1]);
				const float fSpeed = 0.3f * m_Speed;

				float distance = sqrtf(dx * dx + dy * dy);

				if (m_LastTouchDistance > 0.0f)
				{
					if (IsMouseEnable())
					{
						m_Camera->MoveForward((distance - m_LastTouchDistance) * fSpeed);
					}
				}
				m_LastTouchDistance = distance;
			}

			if (m_TouchAction)
			{
				ZERO_ARRAY_MEMORY(m_Touch);
				for (size_t i = 0; i < std::min((size_t)2, touchPositions.size()); ++i)
				{
					m_TouchPos[i][0] = std::get<0>(touchPositions[i]);
					m_TouchPos[i][1] = std::get<1>(touchPositions[i]);
					m_Touch[i] = true;
				}
			}
		};

		m_FocusCallback = [this](bool gainFocus)
		{
			ZeroData();
		};

		m_GizmoTriggerCallback = [this](bool triggered)
		{
			if (triggered)
			{
				ClearMoveKeys();
				m_MouseDown[INPUT_MOUSE_BUTTON_LEFT] = false;
			}
			m_GizmoTriggered.store(triggered, std::memory_order_release);
		};

#if defined(_WIN32)
		m_Window->RegisterKeyboardCallback(&m_KeyCallback);
		m_Window->RegisterMouseCallback(&m_MouseCallback);
		m_Window->RegisterScrollCallback(&m_ScrollCallback);
		m_Window->RegisterFocusCallback(&m_FocusCallback);
#elif defined(__ANDROID__)
		m_Window->RegisterTouchCallback(&m_TouchCallback);
#endif
		m_Gizmo->RegisterTriggerCallback(&m_GizmoTriggerCallback);

		return true;
	}

	return false;
}

bool KCameraMoveController::UnInit()
{
	if (m_Window)
	{
#if defined(_WIN32)
		m_Window->UnRegisterKeyboardCallback(&m_KeyCallback);
		m_Window->UnRegisterMouseCallback(&m_MouseCallback);
		m_Window->UnRegisterScrollCallback(&m_ScrollCallback);
		m_Window->UnRegisterFocusCallback(&m_FocusCallback);
#elif defined(__ANDROID__)
		m_Window->UnRegisterTouchCallback(&m_TouchCallback);
#endif
		
	}

	if (m_Gizmo)
	{
		m_Gizmo->UnRegisterTriggerCallback(&m_GizmoTriggerCallback);
	}

	m_Camera = nullptr;
	m_Window = nullptr;
	m_Gizmo = nullptr;

	return true;
}

bool KCameraMoveController::Update(float dt)
{
	if (m_Camera && m_Window)
	{
		if (IsKeyboardEnable())
		{
#ifdef _WIN32
			// Guard against any missed WM_KEYUP / IME / focus-transition release event on Windows
			// (skip for headless windows where input is synthetically injected).
			if (m_Window->GetType() != RENDER_WINDOW_HEADLESS)
			{
				for (int i = 0; i < MOVE_KEY_COUNT; ++i)
				{
					if (m_KeyDown[i].load(std::memory_order_acquire) && !IsPhysicalMoveKeyDown(i))
					{
						m_KeyDown[i].store(false, std::memory_order_release);
					}
				}
			}
#endif
			const int moveX = (m_KeyDown[MOVE_KEY_D].load(std::memory_order_acquire) ? 1 : 0)
			                - (m_KeyDown[MOVE_KEY_A].load(std::memory_order_acquire) ? 1 : 0);
			const int moveY = (m_KeyDown[MOVE_KEY_E].load(std::memory_order_acquire) ? 1 : 0)
			                - (m_KeyDown[MOVE_KEY_Q].load(std::memory_order_acquire) ? 1 : 0);
			const int moveZ = (m_KeyDown[MOVE_KEY_W].load(std::memory_order_acquire) ? 1 : 0)
			                - (m_KeyDown[MOVE_KEY_S].load(std::memory_order_acquire) ? 1 : 0);

			const float moveSpeed = 300.0f * m_Speed;

			if (moveX)
				m_Camera->MoveRight(dt * moveSpeed * moveX);
			if (moveY)
				m_Camera->Move(dt * moveSpeed * moveY * glm::vec3(0, 1, 0));
			if (moveZ)
				m_Camera->MoveForward(dt * moveSpeed * moveZ);
		}
		else
		{
			ClearMoveKeys();
		}

		uint32_t width = 0;
		uint32_t height = 0;
		m_Window->GetInputSize(width, height);
		m_Camera->SetAspect((width ? width : 1) / (float)(height ? height : 1));

		return true;
	}

	return false;
}
