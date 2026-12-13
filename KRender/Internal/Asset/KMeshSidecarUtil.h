#pragma once
#include "KBase/Interface/IKAssetLoader.h"
#include "KBase/Interface/IKFileSystem.h"
#include "KBase/Interface/IKLog.h"
#include "KBase/Publish/KFileTool.h"
#include "KBase/Publish/KStringUtil.h"
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#undef near
#undef far
#else
#include <unistd.h>
#endif

namespace KMeshSidecar
{
	struct Fnv1a64
	{
		uint64_t value = 14695981039346656037ull;

		void Add(const void* data, size_t size)
		{
			const auto* bytes = static_cast<const unsigned char*>(data);
			for (size_t offset = 0; offset < size; ++offset)
			{
				value = (value ^ bytes[offset]) * 1099511628211ull;
			}
		}

		template <typename Value>
		void Add(const Value& scalar)
		{
			Add(&scalar, sizeof(scalar));
		}

		template <typename Value>
		void Add(const std::vector<Value>& values)
		{
			if (!values.empty())
			{
				Add(values.data(), values.size() * sizeof(Value));
			}
		}
	};

	inline FILE* OpenBinaryFile(const char* path, const char* mode)
	{
		FILE* stream = nullptr;
#if defined(_MSC_VER)
		if (fopen_s(&stream, path, mode) != 0)
		{
			return nullptr;
		}
#else
		stream = std::fopen(path, mode);
#endif
		return stream;
	}

	inline bool WriteAtomic(const std::string& path, const char* tempPrefix,
		const std::function<bool(const std::function<bool(const void*, size_t)>&)>& writeBody)
	{
		if (path.empty())
		{
			return false;
		}

		std::string temporary;
#if defined(_WIN32)
		char filename[MAX_PATH];
		const size_t slash = path.find_last_of("/\\");
		const std::string directory = (slash == std::string::npos) ? std::string(".") : path.substr(0, slash + 1);
		if (!GetTempFileNameA(directory.c_str(), tempPrefix ? tempPrefix : "tmp", 0, filename))
		{
			return false;
		}
		temporary = filename;
#else
		std::vector<char> filename(path.begin(), path.end());
		const char suffix[] = ".tmp.XXXXXX";
		filename.insert(filename.end(), suffix, suffix + sizeof(suffix));
		const int descriptor = mkstemp(filename.data());
		if (descriptor == -1)
		{
			return false;
		}
		close(descriptor);
		temporary = filename.data();
#endif

		FILE* stream = OpenBinaryFile(temporary.c_str(), "wb");
		if (!stream)
		{
			std::remove(temporary.c_str());
			return false;
		}

		auto write = [stream](const void* data, size_t size) -> bool
		{
			return !size || std::fwrite(data, 1, size, stream) == size;
		};
		bool success = writeBody(write);
		success = (std::fclose(stream) == 0) && success;
		if (success)
		{
#if defined(_WIN32)
			success = MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
			success = std::rename(temporary.c_str(), path.c_str()) == 0;
#endif
		}
		if (!success)
		{
			std::remove(temporary.c_str());
		}
		return success;
	}

	inline bool ResolveResourceFullPath(const std::string& resourcePath, std::string& outFullPath)
	{
		outFullPath.clear();
		if (resourcePath.empty() || !KFileSystem::Manager)
		{
			return false;
		}
		for (FileSystemDomain domain : { FSD_RESOURCE, FSD_BACKUP })
		{
			IKFileSystemPtr filesystem = KFileSystem::Manager->GetFileSystem(domain);
			if (!filesystem)
			{
				continue;
			}
			KFileSystemPtrList systems;
			if (filesystem->GetType() == FST_MULTI)
			{
				filesystem->GetAllSubFileSystem(systems);
			}
			else
			{
				systems.push_back(filesystem);
			}
			for (const auto& system : systems)
			{
				if (system && system->GetType() == FST_NATIVE && system->IsFileExist(resourcePath))
				{
					if (system->FullPath(resourcePath, outFullPath) && !outFullPath.empty())
					{
						return true;
					}
				}
			}
		}
		return false;
	}

	inline bool OpenResourceStream(const std::string& cachePath, IKDataStreamPtr& outStream)
	{
		outStream = nullptr;
		if (cachePath.empty() || !KFileSystem::Manager)
		{
			return false;
		}
		for (FileSystemDomain domain : { FSD_RESOURCE, FSD_BACKUP })
		{
			IKFileSystemPtr filesystem = KFileSystem::Manager->GetFileSystem(domain);
			if (!filesystem)
			{
				continue;
			}
			KFileSystemPtrList systems;
			if (filesystem->GetType() == FST_MULTI)
			{
				filesystem->GetAllSubFileSystem(systems);
			}
			else
			{
				systems.push_back(filesystem);
			}
			for (const auto& system : systems)
			{
				if (system && system->Open(cachePath, IT_FILEHANDLE, outStream))
				{
					return true;
				}
			}
		}
		return false;
	}

	inline bool ImportLocalAssetForBake(
		const std::string& path,
		const char* bakeLabel,
		const std::function<bool(const std::string&, KMeshRawData&)>& importFn,
		std::string& outAssetPath,
		KMeshRawData& outSource,
		std::string& error)
	{
		std::string stem, extension;
		KFileTool::SplitExt(path, stem, extension);
		KStringUtil::Lower(extension, extension);
		if (extension != ".gltf" && extension != ".glb" && extension != ".obj")
		{
			error = std::string(bakeLabel) + " requires a local glTF, GLB or OBJ asset";
			return false;
		}

		outAssetPath.clear();
#if defined(_WIN32)
		const DWORD length = GetFullPathNameA(path.c_str(), 0, nullptr, nullptr);
		outAssetPath.resize(length);
		const DWORD written = length ? GetFullPathNameA(path.c_str(), length, &outAssetPath[0], nullptr) : 0;
		if (!written || written >= length)
		{
			error = "Cannot resolve asset path: " + path;
			return false;
		}
		outAssetPath.resize(written);
#else
		if (!path.empty() && path.front() == '/')
		{
			outAssetPath = path;
		}
		else if (!KFileTool::AbsPath(path, outAssetPath))
		{
			error = "Cannot resolve asset path: " + path;
			return false;
		}
#endif
		const size_t filename = outAssetPath.find_last_of("/\\") + 1;
		KFileSystem::CreateFileManager();
		KLog::CreateLogger();
		KLog::Logger->Init(nullptr, true, false, ILM_UNIX);
		IKFileSystemPtr filesystem = KFileSystem::CreateFileSystem(FST_NATIVE);
		filesystem->SetRoot(outAssetPath.substr(0, filename));
		KFileSystem::Manager->SetFileSystem(FSD_RESOURCE, filesystem);
		const bool imported = importFn("./" + outAssetPath.substr(filename), outSource);
		KFileSystem::DestroyFileManager();
		KLog::Logger->UnInit();
		KLog::DestroyLogger();
		if (!imported)
		{
			error = "Cannot import asset: " + path;
			return false;
		}
		return true;
	}
}
