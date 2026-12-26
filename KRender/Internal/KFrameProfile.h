#pragma once
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <string>

// Opt-in per-process trace. Never touch the filesystem or read clocks in normal rendering.
namespace KFrameProfile
{
	using Clock = std::chrono::steady_clock;

	inline std::ofstream& Output()
	{
		static std::ofstream stream = [] {
			std::ofstream out;
#ifdef _WIN32
			char* path = nullptr;
			size_t length = 0;
			_dupenv_s(&path, &length, "KAPP_FRAME_PROFILE");
#else
			const char* path = std::getenv("KAPP_FRAME_PROFILE");
#endif
			if (path && *path)
			{
				out.open(path);
				if (out) out << "frame,domain,pass,depth,ms\n";
			}
#ifdef _WIN32
			std::free(path);
#endif
			return out;
		}();
		return stream;
	}

	inline bool Enabled()
	{
		static const bool enabled = Output().is_open();
		return enabled;
	}

	inline void Record(uint64_t frame, const char* domain, const std::string& name, size_t depth, double ms)
	{
		static std::mutex mutex;
		std::lock_guard<std::mutex> lock(mutex);
		auto& out = Output();
		out << frame << ',' << domain << ",\"";
		for (char c : name)
		{
			if (c == '"') out << '"';
			out << c;
		}
		out << "\"," << depth << ',' << ms << '\n';
	}

	class Scope
	{
		const char* m_Name;
		uint64_t m_Frame;
		Clock::time_point m_Start;
	public:
		Scope(const char* name, uint64_t frame) : m_Name(Enabled() ? name : nullptr), m_Frame(frame)
		{
			if (m_Name) m_Start = Clock::now();
		}
		~Scope() { Finish(); }
		void Finish()
		{
			if (m_Name) Record(m_Frame, "CPU", m_Name, 0, std::chrono::duration<double, std::milli>(Clock::now() - m_Start).count());
			m_Name = nullptr;
		}
	};
}
