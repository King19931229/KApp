#include "KEEntityCommand.h"
#include "Entity/KEEntityManipulator.h"
#include "KEditorGlobal.h"
#include "KBase/Interface/Component/IKTransformComponent.h"
#include "KBase/Interface/Component/IKLightComponent.h"

static void RestoreEntity(KEEntityPtr entity)
{
	entity->createInfo.allocatedName = entity->soul->GetName();
	entity->soul->SetName(entity->createInfo.name);
	entity->soul->SetTransform(entity->createInfo.transform);
	IKTransformComponent* transform = nullptr;
	if (entity->soul->GetComponent(CT_TRANSFORM, &transform)) transform->SetStatic(entity->createInfo.isStatic);
}

static bool ReinitEntity(KEEntityPtr entity)
{
	if (!entity->createInfo.path.empty())
	{
		if (!KEditorGlobal::ResourcePorter.InitEntity(entity->createInfo.path, entity->soul))
		{
			return false;
		}
	}
	else
	{
		entity->soul->RegisterComponent(CT_TRANSFORM);
		std::string allocName = KEditorGlobal::EntityNamePool.AllocName(entity->createInfo.hasLight ? "Light" : "Entity");
		entity->soul->SetName(allocName);
	}
	if (entity->createInfo.hasLight)
	{
		IKLightComponent* light = nullptr;
		if (entity->soul->RegisterComponent(CT_LIGHT, &light) && light)
		{
			light->SetDesc(entity->createInfo.lightDesc);
		}
	}
	RestoreEntity(entity);
	return true;
}

KEEntitySceneJoinCommand::KEEntitySceneJoinCommand(KEEntityPtr entity, IKScene* scene, KEEntityManipulator* manipulator)
	: KEEntityGroupCommandBase(entity, scene),
	m_Manipulator(manipulator)
{
}

KEEntitySceneJoinCommand::KEEntitySceneJoinCommand(std::initializer_list<KEEntityPtr> entites, IKScene* scene, KEEntityManipulator* manipulator)
	: KEEntityGroupCommandBase(entites, scene),
	m_Manipulator(manipulator)
{
}

KEEntitySceneJoinCommand::KEEntitySceneJoinCommand(IKScene* scene, KEEntityManipulator* manipulator)
	: KEEntityGroupCommandBase(scene),
	m_Manipulator(manipulator)
{
}

KEEntitySceneJoinCommand::~KEEntitySceneJoinCommand()
{
}

void KEEntitySceneJoinCommand::Execute()
{
	ForwardExecute([this](KEEntityPtr entity)
	{
		if (ReinitEntity(entity))
		{
			m_Manipulator->AddEditorEntity(entity);
		}
	});
}

void KEEntitySceneJoinCommand::Undo()
{
	BackwardExecute([this](KEEntityPtr entity)
	{
		m_Manipulator->RemoveEditorEntity(entity->soul->GetID());
	});
}

KEEntitySceneEraseCommand::KEEntitySceneEraseCommand(KEEntityPtr entity, IKScene* scene, KEEntityManipulator* manipulator)
	: KEEntityGroupCommandBase(entity, scene),
	m_Manipulator(manipulator)
{
}

KEEntitySceneEraseCommand::KEEntitySceneEraseCommand(std::initializer_list<KEEntityPtr> entites, IKScene* scene, KEEntityManipulator* manipulator)
	: KEEntityGroupCommandBase(entites, scene),
	m_Manipulator(manipulator)
{
}

KEEntitySceneEraseCommand::KEEntitySceneEraseCommand(IKScene* scene, KEEntityManipulator* manipulator)
	: KEEntityGroupCommandBase(scene),
	m_Manipulator(manipulator)
{
}

KEEntitySceneEraseCommand::~KEEntitySceneEraseCommand()
{
}

void KEEntitySceneEraseCommand::Execute()
{
	ForwardExecute([this](KEEntityPtr entity)
	{
		m_Manipulator->RemoveEditorEntity(entity->soul->GetID());
	});
}

void KEEntitySceneEraseCommand::Undo()
{
	BackwardExecute([this](KEEntityPtr entity)
	{
		if (ReinitEntity(entity))
		{
			m_Manipulator->AddEditorEntity(entity);
		}
	});
}

KEEntitySceneTransformCommand::KEEntitySceneTransformCommand(IKScene* scene,
	KEEntityManipulator* manipulator)
	: m_Manipulator(manipulator),
	m_Scene(scene)
{
}

KEEntitySceneTransformCommand::~KEEntitySceneTransformCommand()
{
}

void KEEntitySceneTransformCommand::Append(KEEntityPtr entity, const glm::mat4& previous, const glm::mat4 current)
{
	m_Entites.push_back(
	{
		entity,
		previous,
		current
	});
}

void KEEntitySceneTransformCommand::Execute()
{
	for (auto it = m_Entites.begin(), itEnd = m_Entites.end();
		it != itEnd; ++it)
	{
		KEEntityInfo& info = *it;
		info.entity->createInfo.transform = info.currentTransform;
		info.entity->soul->SetTransform(info.currentTransform);

		m_Scene->Transform(info.entity->soul);
		// 更新一下Gizmo的位置
		m_Manipulator->UpdateGizmoTransform();
	}
}

void KEEntitySceneTransformCommand::Undo()
{
	for (auto it = m_Entites.rbegin(), itEnd = m_Entites.rend();
		it != itEnd; ++it)
	{
		KEEntityInfo& info = *it;
		info.entity->createInfo.transform = info.previousTransform;
		info.entity->soul->SetTransform(info.previousTransform);

		m_Scene->Transform(info.entity->soul);
		// 更新一下Gizmo的位置
		m_Manipulator->UpdateGizmoTransform();
	}
}