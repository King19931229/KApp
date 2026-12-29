#pragma once
#include "KVulkanConfig.h"
#include <vector>
#include <string>
#include <cstring>
#ifdef _WIN32
#pragma push_macro("APIENTRY")
#undef APIENTRY
#pragma push_macro("CreateSemaphore")
#include <windows.h>
#pragma pop_macro("CreateSemaphore")
#pragma pop_macro("APIENTRY")
#endif

// Disk I/O is optional. Never pass truncated or incompatible data to the driver.
namespace KVulkanPipelineCache
{
	constexpr size_t MaxBytes = 64 * 1024 * 1024;
	struct FileHeader
	{
		uint32_t magic;
		uint32_t driver;
		uint32_t length;
		uint32_t checksum;
	};

	inline uint32_t Checksum(const std::vector<uint8_t>& bytes)
	{
		uint32_t hash = 2166136261u;
		for (uint8_t byte : bytes)
		{
			hash = (hash ^ byte) * 16777619u;
		}
		return hash;
	}

	inline bool Compatible(const std::vector<uint8_t>& bytes, const VkPhysicalDeviceProperties& gpu)
	{
		// Vulkan pipeline cache header version one has a fixed 32-byte layout.
		uint32_t fields[4];
		if (bytes.size() < sizeof(fields) + VK_UUID_SIZE || bytes.size() > MaxBytes) return false;
		std::memcpy(fields, bytes.data(), sizeof(fields));
		return fields[0] == sizeof(fields) + VK_UUID_SIZE &&
			fields[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
			fields[2] == gpu.vendorID && fields[3] == gpu.deviceID &&
			std::memcmp(bytes.data() + sizeof(fields), gpu.pipelineCacheUUID, VK_UUID_SIZE) == 0;
	}

#ifdef _WIN32
	inline std::wstring Path(const VkPhysicalDeviceProperties& gpu)
	{
		wchar_t base[MAX_PATH] = {};
		DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
		if (!count || count >= MAX_PATH) return {};
		std::wstring folder = std::wstring(base) + L"\\KApp";
		if (!CreateDirectoryW(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
		std::wstring path = folder + L"\\vk-" + std::to_wstring(sizeof(void*) * 8) + L"-" + std::to_wstring(gpu.vendorID) + L"-" +
			std::to_wstring(gpu.deviceID) + L"-" + std::to_wstring(gpu.driverVersion) + L"-";
		for (uint8_t byte : gpu.pipelineCacheUUID)
		{
			const wchar_t* hex = L"0123456789abcdef";
			path += hex[byte >> 4];
			path += hex[byte & 15];
		}
		return path + L".bin";
	}

	inline std::vector<uint8_t> Load(const VkPhysicalDeviceProperties& gpu)
	{
		const auto path = Path(gpu);
		FILE* file = nullptr;
		if (path.empty() || _wfopen_s(&file, path.c_str(), L"rb") != 0) return {};
		FileHeader header = {};
		std::vector<uint8_t> bytes;
		if (fread(&header, sizeof(header), 1, file) == 1 && header.magic == 0x3143504b &&
			header.driver == gpu.driverVersion && header.length >= 32 && header.length <= MaxBytes)
		{
			bytes.resize(header.length);
			if (fread(bytes.data(), 1, bytes.size(), file) != bytes.size() || fgetc(file) != EOF ||
				!Compatible(bytes, gpu) || Checksum(bytes) != header.checksum)
			{
				bytes.clear();
			}
		}
		fclose(file);
		return bytes;
	}

	inline bool Save(VkDevice device, VkPipelineCache cache, const VkPhysicalDeviceProperties& gpu)
	{
		const auto path = Path(gpu);
		size_t size = 0;
		if (path.empty() || vkGetPipelineCacheData(device, cache, &size, nullptr) != VK_SUCCESS ||
			size < 32 || size > MaxBytes) return false;
		std::vector<uint8_t> bytes(size);
		if (vkGetPipelineCacheData(device, cache, &size, bytes.data()) != VK_SUCCESS) return false;
		bytes.resize(size);
		if (!Compatible(bytes, gpu)) return false;

		const FileHeader header = { 0x3143504b, gpu.driverVersion, uint32_t(size), Checksum(bytes) };
		const auto temp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
		FILE* file = nullptr;
		if (_wfopen_s(&file, temp.c_str(), L"wb") != 0) return false;
		const bool written = fwrite(&header, sizeof(header), 1, file) == 1 &&
			fwrite(bytes.data(), 1, size, file) == size;
		if (fclose(file) == 0 && written &&
			MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
		DeleteFileW(temp.c_str());
		return false;
	}
#endif
}
