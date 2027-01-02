#pragma once
#include <cstdint>

// Invalid values never wrap into a valid cache key. Reserve UINT32_MAX for errors.
class KShaderKeyBuilder
{
public:
	static constexpr uint32_t Invalid = UINT32_MAX;

	void AddBits(uint32_t value, uint32_t bits)
	{
		if (!bits || bits > 31 - m_Offset || value >= (1u << bits))
		{
			m_Key = Invalid;
			return;
		}
		m_Key |= value << m_Offset;
		m_Offset += bits;
	}

	void AddBool(bool value) { AddBits(value, 1); }
	uint32_t GetKey() const { return m_Key; }

private:
	uint32_t m_Key = 0;
	uint32_t m_Offset = 0;
};
