#pragma once
#include "Interface/IKRenderWindow.h"
#include "Interface/IKGizmo.h"
#include "Interface/IKCameraController.h"
#include "Publish/KCamera.h"
#include <atomic>

class KCameraMoveController : public IKCameraMoveController
{
protected:
	enum MoveKeyIndex : int
	{
		MOVE_KEY_W = 0,
		MOVE_KEY_S,
		MOVE_KEY_A,
		MOVE_KEY_D,
		MOVE_KEY_E,
		MOVE_KEY_Q,
		MOVE_KEY_COUNT
	};

	KCamera* m_Camera;
	IKRenderWindow* m_Window;
	IKGizmoPtr m_Gizmo;

	KKeyboardCallbackType m_KeyCallback;
	KMouseCallbackType m_MouseCallback;
	KScrollCallbackType m_ScrollCallback;
	KTouchCallbackType m_TouchCallback;
	KFocusCallbackType m_FocusCallback;
	KGizmoTriggerCallback m_GizmoTriggerCallback;

	std::atomic<bool> m_KeyDown[MOVE_KEY_COUNT];

	bool m_MouseDown[INPUT_MOUSE_BUTTON_COUNT];
	float m_MousePos[2];

	int m_TouchAction;
	int m_LastTouchCount;
	float m_LastTouchDistance;
	bool m_Touch[2];
	float m_TouchPos[2][2];

	std::atomic<bool> m_Enable;
	std::atomic<bool> m_MouseEnable;
	std::atomic<bool> m_KeyboardEnable;
	std::atomic<bool> m_GizmoTriggered;

	float m_Speed;

	void ClearMoveKeys();
	void ZeroData();
	inline bool IsMouseEnable() const { return m_MouseEnable.load(std::memory_order_acquire) && !m_GizmoTriggered.load(std::memory_order_acquire); }
	inline bool IsKeyboardEnable() const { return m_KeyboardEnable.load(std::memory_order_acquire) && !m_GizmoTriggered.load(std::memory_order_acquire); }
public:
	KCameraMoveController();
	~KCameraMoveController();

	void SetEnable(bool enable) override;
	void SetMouseEnable(bool enable);
	void SetKeyboardEnable(bool enable);
	void SetSpeed(float speed) override  { m_Speed = (speed > 0.0f) ? speed : m_Speed; }
	bool Init(KCamera* camera, IKRenderWindow* window, IKGizmoPtr gizmo) override;
	bool UnInit() override;

	bool Update(float dt);
};