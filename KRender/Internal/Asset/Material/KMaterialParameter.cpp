#include "KMaterialParameter.h"
#include "KBase/Publish/KHash.h"
#include <algorithm>

KMaterialParameter::KMaterialParameter()
{
}

KMaterialParameter::~KMaterialParameter()
{
}

bool KMaterialParameter::HasValue(const std::string& name) const
{
	size_t hash = KHash::BKDR(name.c_str(), name.length());
	Key ref = Key(name, hash, 0);
	auto it = std::lower_bound(m_ParameterKey.begin(), m_ParameterKey.end(), ref, [](const Key& lhs, const Key& rhs) { return lhs.hash != rhs.hash ? lhs.hash < rhs.hash : lhs.name < rhs.name; });
	if (it != m_ParameterKey.end() && it->hash == hash && it->name == name)
	{
		return true;
	}
	return false;
}

IKMaterialValuePtr KMaterialParameter::GetValue(const std::string& name) const
{
	size_t hash = KHash::BKDR(name.c_str(), name.length());
	Key ref = Key(name, hash, 0);
	auto it = std::lower_bound(m_ParameterKey.begin(), m_ParameterKey.end(), ref, [](const Key& lhs, const Key& rhs) { return lhs.hash != rhs.hash ? lhs.hash < rhs.hash : lhs.name < rhs.name; });
	if (it != m_ParameterKey.end() && it->hash == hash && it->name == name)
	{
		return m_ParameterValue[it->index];
	}
	return nullptr;
}

const std::vector<IKMaterialValuePtr>& KMaterialParameter::GetAllValues() const
{
	return m_ParameterValue;
}

IKMaterialValuePtr KMaterialParameter::MakeValue(const std::string& name, MaterialValueType type, uint8_t dimension)
{
	switch (type)
	{
	case MaterialValueType::BOOL:
		if (dimension == 1)
		{
			return IKMaterialValuePtr(KNEW KMaterialBoolValue(name));
		}
		break;
	case MaterialValueType::INT:
		if (dimension == 1)
		{
			return IKMaterialValuePtr(KNEW KMaterialIntValue(name));
		}
		if (dimension == 2)
		{
			return IKMaterialValuePtr(KNEW KMaterialInt2Value(name));
		}
		if (dimension == 3)
		{
			return IKMaterialValuePtr(KNEW KMaterialInt3Value(name));
		}
		if (dimension == 4)
		{
			return IKMaterialValuePtr(KNEW KMaterialInt4Value(name));
		}
		break;
	case MaterialValueType::FLOAT:
		if (dimension == 1)
		{
			return IKMaterialValuePtr(KNEW KMaterialFloatValue(name));
		}
		if (dimension == 2)
		{
			return IKMaterialValuePtr(KNEW KMaterialFloat2Value(name));
		}
		if (dimension == 3)
		{
			return IKMaterialValuePtr(KNEW KMaterialFloat3Value(name));
		}
		if (dimension == 4)
		{
			return IKMaterialValuePtr(KNEW KMaterialFloat4Value(name));
		}
		break;
	default:
		break;
	}

	ASSERT_RESULT(false && "not support");
	return nullptr;
}

bool KMaterialParameter::CreateValue(const std::string& name, MaterialValueType type, uint8_t vecSize, const void* initData)
{
	if (m_ParameterKey.size() >= UINT32_MAX) return false;
	size_t hash = KHash::BKDR(name.c_str(), name.length());
	Key ref = Key(name, hash, 0);

	auto it = std::lower_bound(m_ParameterKey.begin(), m_ParameterKey.end(), ref, [](const Key& lhs, const Key& rhs) { return lhs.hash != rhs.hash ? lhs.hash < rhs.hash : lhs.name < rhs.name; });
	if (it == m_ParameterKey.end() || it->hash != hash || it->name != name)
	{
		Value value = MakeValue(name, type, vecSize);
		if (!value) return false;
		if (initData) value->SetData(initData);

		for (auto itMod = it, itEnd = m_ParameterKey.end(); itMod != itEnd; ++itMod)
		{
			++itMod->index;
		}

		if (it == m_ParameterKey.end())
		{
			ref.index = static_cast<uint32_t>(m_ParameterKey.size());
			m_ParameterValue.push_back(value);
		}
		else
		{
			ref.index = it->index - 1;
			m_ParameterValue.insert(m_ParameterValue.begin() + ref.index, value);
		}
		m_ParameterKey.insert(it, ref);

		ASSERT_RESULT(m_ParameterKey.size() == m_ParameterValue.size());
		KRenderGlobal::NotifyMaterialChanged();
		return true;
	}

	return false;
}

bool KMaterialParameter::SetValue(const std::string& name, MaterialValueType type, uint8_t vecSize, const void* data)
{
	size_t hash = KHash::BKDR(name.c_str(), name.length());
	Key ref = Key(name, hash, 0);

	auto it = std::lower_bound(m_ParameterKey.begin(), m_ParameterKey.end(), ref, [](const Key& lhs, const Key& rhs) { return lhs.hash != rhs.hash ? lhs.hash < rhs.hash : lhs.name < rhs.name; });
	if (it != m_ParameterKey.end() && it->hash == hash && it->name == name)
	{
		Value value = m_ParameterValue[it->index];
		if (value->GetType() != type || value->GetVecSize() != vecSize) return false;
		value->SetData(data);
		return true;
	}

	return false;
}

bool KMaterialParameter::RemoveValue(const std::string& name)
{
	size_t hash = KHash::BKDR(name.c_str(), name.length());
	Key ref = Key(name, hash, 0);

	auto it = std::lower_bound(m_ParameterKey.begin(), m_ParameterKey.end(), ref, [](const Key& lhs, const Key& rhs) { return lhs.hash != rhs.hash ? lhs.hash < rhs.hash : lhs.name < rhs.name; });
	if (it != m_ParameterKey.end() && it->hash == hash && it->name == name)
	{
		for (auto itMod = it + 1, itEnd = m_ParameterKey.end(); itMod != itEnd; ++itMod)
		{
			--itMod->index;
		}

		m_ParameterValue.erase(m_ParameterValue.begin() + it->index);
		m_ParameterKey.erase(it);

		ASSERT_RESULT(m_ParameterKey.size() == m_ParameterValue.size());
		KRenderGlobal::NotifyMaterialChanged();
		return true;
	}

	return false;
}

bool KMaterialParameter::RemoveAllValues()
{
	if (m_ParameterValue.empty()) return true;
	m_ParameterKey.clear();
	m_ParameterValue.clear();
	KRenderGlobal::NotifyMaterialChanged();
	return true;
}

bool KMaterialParameter::Duplicate(IKMaterialParameterPtr& parameter)
{
	auto copy = std::make_shared<KMaterialParameter>();
	for (const auto& value : m_ParameterValue)
		if (!copy->CreateValue(value->GetName(), value->GetType(), value->GetVecSize(), value->GetData())) return false;
	parameter = copy;
	return true;
}

bool KMaterialParameter::Paste(const IKMaterialParameterPtr& parameter)
{
	if (!parameter) return false;
	// Validate the complete layout before writing. Preserve the destination
	// value objects so packed-block update callbacks remain attached.
	const auto& values = parameter->GetAllValues();
	if (values.size() != m_ParameterValue.size()) return false;
	for (const auto& value : values)
	{
		auto dst = GetValue(value->GetName());
		if (!dst || dst->GetType() != value->GetType() || dst->GetVecSize() != value->GetVecSize()) return false;
	}
	for (const auto& value : values) GetValue(value->GetName())->SetData(value->GetData());
	return true;
}
