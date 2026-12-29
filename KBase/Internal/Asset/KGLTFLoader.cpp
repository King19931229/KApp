#include "KGLTFLoader.h"
#include "Interface/IKLog.h"
#include "Interface/IKFileSystem.h"
#include "Publish/KFileTool.h"
#include "glm/gtc/type_ptr.inl"
#include "glm/gtc/matrix_transform.hpp"
#include <algorithm>
#include <set>

#define TINYGLTF_IMPLEMENTATION

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION

#include "tiny_gltf.h"

/*
* Core code come from:
* https://github.com/SaschaWillems/Vulkan-glTF-PBR
* Copyright (c) 2018 Sascha Willems
*/

#define GLTF_LOADER_CALCULATE_TANGENT_BY_UV 1
#define GLTF_LOADER_DO_YUP_TO_ZUP 0
#define GLTF_LOADER_BUILD_INDEX_IF_NONE 1
#define GLTF_LOADER_ELIMINATE_COINCIDE_VERTEX 1

static bool CanShareVertices(const tinygltf::Primitive& primitive)
{
	// 生成的法线和切线取决于当前子网格的三角形。
	return primitive.indices >= 0 && primitive.targets.empty() &&
		primitive.attributes.count("NORMAL") && primitive.attributes.count("TANGENT");
}

bool KGLTFLoader::Init()
{
	return true;
}

bool KGLTFLoader::UnInit()
{
	return true;
}

KGLTFLoader::KGLTFLoader()
{
}

KGLTFLoader::~KGLTFLoader()
{
}

glm::mat4 KGLTFLoader::Node::LocalMatrix()
{
	return glm::translate(glm::mat4(1.0f), translation) * glm::mat4(rotation) * glm::scale(glm::mat4(1.0f), scale) * matrix;
}

glm::mat4 KGLTFLoader::Node::GetMatrix()
{
	glm::mat4 m = LocalMatrix();
	Node* p = parent;
	while (p)
	{
		m = p->LocalMatrix() * m;
		p = p->parent;
	}
	return m;
}

void KGLTFLoader::Node::Update()
{
	// TODO
}

KGLTFLoader::Primitive::Primitive(uint32_t InFirstIndex, uint32_t InIndexCount, uint32_t inFirstVertex, uint32_t InVertexCount, Material& InMaterial)
	: firstIndex(InFirstIndex)
	, indexCount(InIndexCount)
	, firstvertex(inFirstVertex)
	, vertexCount(InVertexCount)
	, material(InMaterial)
{
}

void KGLTFLoader::Primitive::SetBoundingBox(const glm::vec3& min, const glm::vec3& max)
{
	bb.InitFromMinMax(min, max);
}

KGLTFLoader::Mesh::Mesh(const glm::mat4& inMatrix)
	: matrix(inMatrix)
{
}

void KGLTFLoader::Mesh::SetBoundingBox(glm::vec3 min, glm::vec3 max)
{
	bb.InitFromMinMax(min, max);
}

MeshTextureFilter KGLTFLoader::GetTextureFilter(int32_t filterMode)
{
	/* https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#_sampler_minfilter
	* 9728 NEAREST
	* 9729 LINEAR
	* 9984 NEAREST_MIPMAP_NEAREST
	* 9985 LINEAR_MIPMAP_NEAREST
	* 9986 NEAREST_MIPMAP_LINEAR
	* 9987 LINEAR_MIPMAP_LINEAR
	*/

	switch (filterMode)
	{
		case 9728:
			return MTF_CLOSEST;
		case 9729:
			return MTF_LINEAR;
		case 9984:
			return MTF_CLOSEST;
		case 9985:
			return MTF_CLOSEST;
		case 9986:
			return MTF_LINEAR;
		case 9987:
		case -1:
			return MTF_LINEAR;
	}

	KLog::Logger->Log(LL_ERROR, "Unknown filter mode %d", filterMode);
	return MTF_CLOSEST;
}

MeshTextureAddress KGLTFLoader::GetTextureAddress(int32_t addressMode)
{
	/* https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#_sampler_wraps
	* 33071 CLAMP_TO_EDGE
	* 33648 MIRRORED_REPEAT
	* 10497 REPEAT
	*/

	switch (addressMode)
	{
		case 33071:
			return MTA_CLAMP_TO_EDGE;
		case 33648:
			return MTA_MIRRORED_REPEAT;
		case -1:
		case 10497:
			return MTA_REPEAT;
	}

	KLog::Logger->Log(LL_ERROR, "Unknown address mode %d", addressMode);
	return MTA_REPEAT;
}

KCodecResult KGLTFLoader::GetCodecResult(const tinygltf::Image& gltfimage)
{
	if (gltfimage.width < 0 || gltfimage.height < 0) return KCodecResult();
	std::vector<unsigned char> bufferData;

	size_t bufferSize = 0;
	if (gltfimage.component == 3)
	{
		// Most devices don't support RGB only on Vulkan so convert if necessary
		bufferSize = gltfimage.width * gltfimage.height * 4;
		bufferData.resize(bufferSize);
		unsigned char* rgba = bufferData.data();
		const unsigned char* rgb = gltfimage.image.data();
		for (int32_t i = 0; i < gltfimage.width * gltfimage.height; ++i)
		{
			for (int32_t j = 0; j < 3; ++j)
			{
				rgba[j] = rgb[j];
			}
			rgba += 4;
			rgb += 3;
		}
	}
	else
	{
		bufferSize = gltfimage.image.size();
		bufferData.resize(bufferSize);
		memcpy(bufferData.data(), gltfimage.image.data(), bufferSize);
	}

	KCodecResult result;

	result.eFormat = PF_R8G8B8A8_UNORM;
	result.uWidth = static_cast<uint32_t>(gltfimage.width);
	result.uHeight = static_cast<uint32_t>(gltfimage.height);
	result.uDepth = 1;
	result.uMipmap = 1;

	result.b3DTexture = false;
	result.bCompressed = false;
	result.bCubemap = false;

	result.pData = KImageDataPtr(KNEW KImageData(bufferData.size()));
	memcpy(result.pData->GetData(), bufferData.data(), bufferData.size());

	KSubImageInfo subImageInfo;
	subImageInfo.uFaceIndex = 0;
	subImageInfo.uMipmapIndex = 0;;
	subImageInfo.uOffset = 0;
	subImageInfo.uSize = bufferData.size();
	subImageInfo.uWidth = static_cast<uint32_t>(gltfimage.width);
	subImageInfo.uHeight = static_cast<uint32_t>(gltfimage.height);

	result.pData->GetSubImageInfo().push_back(subImageInfo);

	return result;
}

bool KGLTFLoader::IsBinary(const char* pszFile) const
{
	std::string name, ext;
	if (KFileTool::SplitExt(pszFile, name, ext))
	{
		std::transform(ext.begin(), ext.end(), ext.begin(), tolower);
		if (ext == ".glb")
		{
			return true;
		}
	}
	return false;
}

void KGLTFLoader::LoadTextureSamplers(tinygltf::Model& gltfModel)
{
	for (tinygltf::Sampler smpl : gltfModel.samplers)
	{
		KMeshTextureSampler sampler{};
		sampler.minFilter = GetTextureFilter(smpl.minFilter);
		sampler.magFilter = GetTextureFilter(smpl.magFilter);
		sampler.addressModeU = GetTextureAddress(smpl.wrapS);
		sampler.addressModeV = GetTextureAddress(smpl.wrapT);
		sampler.addressModeW = sampler.addressModeV;
		m_Samplers.push_back(sampler);
	}
}

void KGLTFLoader::LoadTextures(tinygltf::Model& gltfModel)
{
	for (const tinygltf::Texture& tex : gltfModel.textures)
	{
		int sourceIndex = tex.source;
		auto ddsExtension = tex.extensions.find("MSFT_texture_dds");
		if (KCodec::BCHardwareCodec && ddsExtension != tex.extensions.end() && ddsExtension->second.Has("source"))
		{
			const tinygltf::Value& ddsSource = ddsExtension->second.Get("source");
			if (ddsSource.IsInt())
			{
				const int imageIndex = ddsSource.Get<int>();
				if (imageIndex >= 0 && static_cast<size_t>(imageIndex) < gltfModel.images.size())
				{
					sourceIndex = imageIndex;
				}
			}
		}

		Texture texture;
		if (tex.sampler >= 0 && static_cast<size_t>(tex.sampler) < m_Samplers.size())
		{
			texture.sampler = m_Samplers[tex.sampler];
		}
		if (sourceIndex >= 0 && static_cast<size_t>(sourceIndex) < gltfModel.images.size())
		{
			const tinygltf::Image& image = gltfModel.images[sourceIndex];
			if (!image.image.empty())
			{
				texture.codec = GetCodecResult(image);
			}
			if (!image.uri.empty())
			{
				KFileTool::PathJoin(m_AssetFolder, image.uri, texture.url);
			}
		}
		m_Textures.push_back(std::move(texture));
	}
}

void KGLTFLoader::LoadMaterials(tinygltf::Model& gltfModel)
{
	for (tinygltf::Material& mat : gltfModel.materials)
	{
		Material material;

		material.doubleSided = mat.doubleSided;

		if (mat.values.find("baseColorTexture") != mat.values.end())
		{
			material.baseColorTexture = &m_Textures[mat.values["baseColorTexture"].TextureIndex()];
			material.texCoordSets.baseColor = mat.values["baseColorTexture"].TextureTexCoord();
		}
		if (mat.values.find("metallicRoughnessTexture") != mat.values.end())
		{
			material.metallicRoughnessTexture = &m_Textures[mat.values["metallicRoughnessTexture"].TextureIndex()];
			material.texCoordSets.metallicRoughness = mat.values["metallicRoughnessTexture"].TextureTexCoord();
		}
		if (mat.values.find("roughnessFactor") != mat.values.end())
		{
			material.roughnessFactor = static_cast<float>(mat.values["roughnessFactor"].Factor());
		}
		if (mat.values.find("metallicFactor") != mat.values.end())
		{
			material.metallicFactor = static_cast<float>(mat.values["metallicFactor"].Factor());
		}
		if (mat.values.find("baseColorFactor") != mat.values.end())
		{
			material.baseColorFactor = glm::make_vec4(mat.values["baseColorFactor"].ColorFactor().data());
		}
		if (mat.additionalValues.find("normalTexture") != mat.additionalValues.end())
		{
			material.normalTexture = &m_Textures[mat.additionalValues["normalTexture"].TextureIndex()];
			material.texCoordSets.normal = mat.additionalValues["normalTexture"].TextureTexCoord();
		}
		if (mat.additionalValues.find("emissiveTexture") != mat.additionalValues.end())
		{
			material.emissiveTexture = &m_Textures[mat.additionalValues["emissiveTexture"].TextureIndex()];
			material.texCoordSets.emissive = mat.additionalValues["emissiveTexture"].TextureTexCoord();
		}
		if (mat.additionalValues.find("occlusionTexture") != mat.additionalValues.end())
		{
			material.occlusionTexture = &m_Textures[mat.additionalValues["occlusionTexture"].TextureIndex()];
			material.texCoordSets.occlusion = mat.additionalValues["occlusionTexture"].TextureTexCoord();
		}
		if (mat.additionalValues.find("alphaMode") != mat.additionalValues.end())
		{
			tinygltf::Parameter param = mat.additionalValues["alphaMode"];
			if (param.string_value == "BLEND")
			{
				material.alphaMode = MAM_BLEND;
			}
			if (param.string_value == "MASK")
			{
				material.alphaMask = 1.0f;
				material.alphaMaskCutoff = 0.5f;
				material.alphaMode = MAM_MASK;
			}
		}
		if (mat.additionalValues.find("alphaCutoff") != mat.additionalValues.end())
		{
			material.alphaMaskCutoff = static_cast<float>(mat.additionalValues["alphaCutoff"].Factor());
		}
		if (mat.additionalValues.find("emissiveFactor") != mat.additionalValues.end())
		{
			material.emissiveFactor = glm::vec4(glm::make_vec3(mat.additionalValues["emissiveFactor"].ColorFactor().data()), 1.0);
		}
		if (mat.extensions.find("KHR_materials_emissive_strength") != mat.extensions.end())
		{
			auto ext = mat.extensions.find("KHR_materials_emissive_strength");
			if (ext->second.Has("emissiveStrength"))
			{
				float strength = static_cast<float>(ext->second.Get("emissiveStrength").GetNumberAsDouble());
				if (strength >= 0.0f)
				{
					material.emissiveFactor.x *= strength;
					material.emissiveFactor.y *= strength;
					material.emissiveFactor.z *= strength;
				}
			}
		}

		// Extensions
		// @TODO: Find out if there is a nicer way of reading these properties with recent tinygltf headers
		if (mat.extensions.find("KHR_materials_pbrSpecularGlossiness") != mat.extensions.end())
		{
			auto ext = mat.extensions.find("KHR_materials_pbrSpecularGlossiness");
			material.pbrWorkflows.metallicRoughness = false;
			material.pbrWorkflows.specularGlossiness = true;
			material.roughnessFactor = ext->second.Has("glossinessFactor") ? 1.0f - (float)ext->second.Get("glossinessFactor").GetNumberAsDouble() : 0.0f;
			if (ext->second.Has("specularGlossinessTexture"))
			{
				auto index = ext->second.Get("specularGlossinessTexture").Get("index");
				material.extension.specularGlossinessTexture = &m_Textures[index.Get<int>()];
				const auto& textureInfo = ext->second.Get("specularGlossinessTexture");
				material.texCoordSets.specularGlossiness = textureInfo.Has("texCoord") ? textureInfo.Get("texCoord").Get<int>() : 0;
			}
			if (ext->second.Has("diffuseTexture"))
			{
				auto index = ext->second.Get("diffuseTexture").Get("index");
				material.extension.diffuseTexture = &m_Textures[index.Get<int>()];
				const auto& textureInfo = ext->second.Get("diffuseTexture");
				material.texCoordSets.baseColor = textureInfo.Has("texCoord") ? textureInfo.Get("texCoord").Get<int>() : 0;
			}
			if (ext->second.Has("diffuseFactor"))
			{
				auto factor = ext->second.Get("diffuseFactor");
				for (uint32_t i = 0; i < factor.ArrayLen(); i++)
				{
					auto val = factor.Get(i);
					material.extension.diffuseFactor[i] = (float)val.GetNumberAsDouble();
				}
			}
			if (ext->second.Has("specularFactor"))
			{
				auto factor = ext->second.Get("specularFactor");
				for (uint32_t i = 0; i < factor.ArrayLen(); i++)
				{
					auto val = factor.Get(i);
					material.extension.specularFactor[i] = (float)val.GetNumberAsDouble();
				}
			}
		}

		m_Materials.push_back(material);
	}

	// Push a default material at the end of the list for meshes with no material assigned
	m_Materials.push_back(Material());
}

void KGLTFLoader::LoadAnimations(tinygltf::Model& gltfModel)
{
}

void KGLTFLoader::LoadSkins(tinygltf::Model& gltfModel)
{
}

bool KGLTFLoader::LoadImageDataFunction(tinygltf::Image* image, const int image_idx, std::string* err,
	std::string* warn, int req_width, int req_height,
	const unsigned char* bytes, int size, void* user_data)
{
	(void)warn;

	int w = 0, h = 0, comp = 0, req_comp = 0;

	unsigned char* data = nullptr;

	// preserve_channels true: Use channels stored in the image file.
	// false: force 32-bit textures for common Vulkan compatibility. It appears
	// that some GPU drivers do not support 24-bit images for Vulkan
	req_comp = 4;
	int bits = 8;
	int pixel_type = TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE;

	// It is possible that the image we want to load is a 16bit per channel image
	// We are going to attempt to load it as 16bit per channel, and if it worked,
	// set the image data accordingly. We are casting the returned pointer into
	// unsigned char, because we are representing "bytes". But we are updating
	// the Image metadata to signal that this image uses 2 bytes (16bits) per
	// channel:
	if (stbi_is_16_bit_from_memory(bytes, size)) {
		data = reinterpret_cast<unsigned char*>(
			stbi_load_16_from_memory(bytes, size, &w, &h, &comp, req_comp));
		if (data) {
			bits = 16;
			pixel_type = TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT;
		}
	}

	// at this point, if data is still NULL, it means that the image wasn't
	// 16bit per channel, we are going to load it as a normal 8bit per channel
	// image as we used to do:
	// if image cannot be decoded, ignore parsing and keep it by its path
	// don't break in this case
	// FIXME we should only enter this function if the image is embedded. If
	// image->uri references
	// an image file, it should be left as it is. Image loading should not be
	// mandatory (to support other formats)
	if (!data) data = stbi_load_from_memory(bytes, size, &w, &h, &comp, req_comp);
	if (!data) {
		// NOTE: you can use `warn` instead of `err`
		if (err) {
			(*err) +=
				"Unknown image format. STB cannot decode image data for image[" +
				std::to_string(image_idx) + "] name = \"" + image->name + "\".\n";
		}
		return false;
	}

	if ((w < 1) || (h < 1)) {
		stbi_image_free(data);
		if (err) {
			(*err) += "Invalid image data for image[" + std::to_string(image_idx) +
				"] name = \"" + image->name + "\"\n";
		}
		return false;
	}

	if (req_width > 0) {
		if (req_width != w) {
			stbi_image_free(data);
			if (err) {
				(*err) += "Image width mismatch for image[" +
					std::to_string(image_idx) + "] name = \"" + image->name +
					"\"\n";
			}
			return false;
		}
	}

	if (req_height > 0) {
		if (req_height != h) {
			stbi_image_free(data);
			if (err) {
				(*err) += "Image height mismatch. for image[" +
					std::to_string(image_idx) + "] name = \"" + image->name +
					"\"\n";
			}
			return false;
		}
	}

	if (req_comp != 0) {
		// loaded data has `req_comp` channels(components)
		comp = req_comp;
	}

	image->width = w;
	image->height = h;
	image->component = comp;
	image->bits = bits;
	image->pixel_type = pixel_type;
	image->image.resize(static_cast<size_t>(w * h * comp) * size_t(bits / 8));
	std::copy(data, data + w * h * comp * (bits / 8), image->image.begin());
	stbi_image_free(data);

	return true;
}

bool KGLTFLoader::LoadModel(const char* pszFile, tinygltf::Model& gltfModel)
{
	tinygltf::TinyGLTF gltfContext;
	gltfContext.SetImageLoader(LoadImageDataFunction, this);

	bool binary = IsBinary(pszFile);

	std::string error;
	std::string warning;

	KFileInformation fileInfo;
	IKDataStreamPtr dataStream = nullptr;
	IKFileSystemPtr system = KFileSystem::Manager->GetFileSystem(FSD_RESOURCE);

	if (!(system && system->Open(pszFile, IT_FILEHANDLE, dataStream, &fileInfo)))
	{
		system = KFileSystem::Manager->GetFileSystem(FSD_BACKUP);
		if (!(system && system->Open(pszFile, IT_FILEHANDLE, dataStream, &fileInfo)))
		{
			return false;
		}
	}

	std::vector<unsigned char> fileData;
	fileData.resize(dataStream->GetSize());
	dataStream->Read(fileData.data(), fileData.size());

	bool fileLoaded = binary ? gltfContext.LoadBinaryFromMemory(&gltfModel, &error, &warning, fileData.data(), (unsigned int)fileData.size(), fileInfo.parentFolder)
		: gltfContext.LoadASCIIFromString(&gltfModel, &error, &warning, (char*)fileData.data(), (unsigned int)fileData.size(), fileInfo.parentFolder);

	if (!warning.empty())
	{
		KLog::Logger->Log(LL_WARNING, "%s", warning.c_str());
	}

	if (!error.empty())
	{
		KLog::Logger->Log(LL_ERROR, "%s", error.c_str());
	}

	return fileLoaded;
}

void KGLTFLoader::LoadNodeTransform(Node& target, const tinygltf::Node& source)
{
	target.skinIndex = source.skin;
	target.matrix = source.matrix.size() == 16 ? glm::make_mat4x4(source.matrix.data()) : glm::mat4(1.0f);
	if (source.translation.size() == 3)
	{
		target.translation = glm::make_vec3(source.translation.data());
	}
	if (source.rotation.size() == 4)
	{
		target.rotation = glm::make_quat(source.rotation.data());
	}
	if (source.scale.size() == 3)
	{
		target.scale = glm::make_vec3(source.scale.data());
	}
}

KGLTFLoader::VertexKey KGLTFLoader::GetVertexKey(const tinygltf::Primitive& primitive, Node& node)
{
	const glm::mat4 transform = node.GetMatrix();
	std::array<float, 16> matrix;
	std::copy_n(glm::value_ptr(transform), matrix.size(), matrix.begin());
	return std::make_tuple(primitive.attributes, matrix, node.skinIndex);
}

bool KGLTFLoader::GetNodeProps(Node* parent, const tinygltf::Node& node, const tinygltf::Model& model, uint32_t& vertexCount, uint32_t& indexCount)
{
	Node current;
	current.parent = parent;
	LoadNodeTransform(current, node);
	if (node.children.size() > 0)
	{
		for (size_t i = 0; i < node.children.size(); i++)
		{
			if (!GetNodeProps(&current, model.nodes[node.children[i]], model, vertexCount, indexCount)) return false;
		}
	}
	if (node.mesh > -1)
	{
		const tinygltf::Mesh& mesh = model.meshes[node.mesh];
		for (size_t i = 0; i < mesh.primitives.size(); i++)
		{
			const auto& primitive = mesh.primitives[i];
			if (primitive.mode != TINYGLTF_MODE_TRIANGLES && primitive.mode != -1)
			{
				continue;
			}
			if (!CanShareVertices(primitive) ||
				loaderInfo.vertexRanges.emplace(GetVertexKey(primitive, current), VertexRange()).second)
			{
				const uint64_t vertices = model.accessors[primitive.attributes.find("POSITION")->second].count;
				if (vertices > UINT32_MAX - vertexCount) return false;
				vertexCount += static_cast<uint32_t>(vertices);
			}
			if (primitive.indices > -1)
			{
				const uint64_t indices = model.accessors[primitive.indices].count;
				if (indices > UINT32_MAX - indexCount) return false;
				indexCount += static_cast<uint32_t>(indices);
			}
		}
	}
	return true;
}

void KGLTFLoader::LoadNode(Node* parent, const tinygltf::Node& node, uint32_t nodeIndex, const tinygltf::Model& model, MeshLoad& loaderInfo, float globalscale)
{
	NodePtr newNode = NodePtr(KNEW Node{});
	newNode->index = nodeIndex;
	newNode->parent = parent;
	newNode->name = node.name;
	LoadNodeTransform(*newNode, node);

	// Node with children
	if (node.children.size() > 0)
	{
		for (size_t i = 0; i < node.children.size(); i++)
		{
			LoadNode(newNode.get(), model.nodes[node.children[i]], node.children[i], model, loaderInfo, globalscale);
		}
	}

	// Node contains KHR_lights_punctual light extension
	auto lightExtIt = node.extensions.find("KHR_lights_punctual");
	if (lightExtIt != node.extensions.end() && lightExtIt->second.Has("light"))
	{
		const tinygltf::Value& lightIdxVal = lightExtIt->second.Get("light");
		if (lightIdxVal.IsInt())
		{
			int lightIdx = lightIdxVal.Get<int>();
			if (lightIdx >= 0 && static_cast<size_t>(lightIdx) < model.lights.size())
			{
				const tinygltf::Light& gltfLight = model.lights[lightIdx];
				KMeshRawData::Light imported;
				imported.name = !gltfLight.name.empty() ? gltfLight.name : (!node.name.empty() ? node.name : ("Light_" + std::to_string(lightIdx)));
				if (gltfLight.type == "directional") imported.type = 0;
				else if (gltfLight.type == "spot") imported.type = 2;
				else imported.type = 1; // point
				if (gltfLight.color.size() >= 3)
				{
					imported.color = glm::vec3(
						static_cast<float>(gltfLight.color[0]),
						static_cast<float>(gltfLight.color[1]),
						static_cast<float>(gltfLight.color[2]));
				}
				imported.intensity = (gltfLight.intensity > 0.0) ? static_cast<float>(gltfLight.intensity) : 1.0f;
				imported.range = (gltfLight.range > 0.0) ? static_cast<float>(gltfLight.range) : 200.0f;
				if (imported.type == 2)
				{
					constexpr float kRadToDeg = 57.2957795f;
					float outerDeg = (gltfLight.spot.outerConeAngle > 0.0) ? static_cast<float>(gltfLight.spot.outerConeAngle) * kRadToDeg : 45.0f;
					float innerDeg = (gltfLight.spot.innerConeAngle >= 0.0) ? static_cast<float>(gltfLight.spot.innerConeAngle) * kRadToDeg : 0.0f;
					imported.outerConeAngle = glm::clamp(outerDeg, 1.0f, 89.0f);
					imported.innerConeAngle = glm::clamp(innerDeg, 0.0f, imported.outerConeAngle);
				}
				imported.worldMatrix = newNode->GetMatrix();
				m_ImportedLights.push_back(std::move(imported));
			}
		}
	}

	// Node contains mesh data
	if (node.mesh > -1)
	{
		const tinygltf::Mesh& mesh = model.meshes[node.mesh];
		MeshPtr newMesh = MeshPtr(KNEW Mesh(newNode->matrix));
		for (size_t j = 0; j < mesh.primitives.size(); j++)
		{
			const tinygltf::Primitive& primitive = mesh.primitives[j];
			if (primitive.mode != TINYGLTF_MODE_TRIANGLES && primitive.mode != -1)
			{
				continue;
			}
			uint32_t vertexStart = static_cast<uint32_t>(loaderInfo.vertexPos);
			uint32_t indexStart = static_cast<uint32_t>(loaderInfo.indexPos);
			uint32_t indexCount = 0;
			uint32_t vertexCount = 0;
			bool hasSkin = false;
			bool hasNormal = false;
			bool hasTangent = false;
			bool hasIndices = primitive.indices > -1;
			auto sharedVertices = loaderInfo.vertexRanges.end();
			if (CanShareVertices(primitive))
			{
				sharedVertices = loaderInfo.vertexRanges.find(GetVertexKey(primitive, *newNode));
			}
			const bool shareVertices = sharedVertices != loaderInfo.vertexRanges.end();

			// Vertices
			if (shareVertices && sharedVertices->second.start != UINT32_MAX)
			{
				vertexStart = sharedVertices->second.start;
				vertexCount = sharedVertices->second.count;
				hasNormal = hasTangent = true;
			}
			else
			{
				const float* bufferPos = nullptr;
				const float* bufferNormals = nullptr;
				const float* bufferTangents = nullptr;
				const float* bufferTexCoordSet[2] = { nullptr };
				const float* bufferColorSet[6] = { nullptr };
				const void* bufferJoints = nullptr;
				const float* bufferWeights = nullptr;

				int posByteStride = 0;
				int normByteStride = 0;
				int tangentByteStride = 0;
				int uvByteStride[2] = { 0 };
				int colorByteStride[6] = { 0 };
				int jointByteStride = 0;
				int weightByteStride = 0;

				int jointComponentType = 0;

				// Position attribute is required
				assert(primitive.attributes.find("POSITION") != primitive.attributes.end());

				const tinygltf::Accessor& posAccessor = model.accessors[primitive.attributes.find("POSITION")->second];
				const tinygltf::BufferView& posView = model.bufferViews[posAccessor.bufferView];
				bufferPos = reinterpret_cast<const float*>(&(model.buffers[posView.buffer].data[posAccessor.byteOffset + posView.byteOffset]));
				vertexCount = static_cast<uint32_t>(posAccessor.count);
				posByteStride = posAccessor.ByteStride(posView) ? (posAccessor.ByteStride(posView) / sizeof(float)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC3);

				if (primitive.attributes.find("NORMAL") != primitive.attributes.end())
				{
					const tinygltf::Accessor& normAccessor = model.accessors[primitive.attributes.find("NORMAL")->second];
					const tinygltf::BufferView& normView = model.bufferViews[normAccessor.bufferView];
					bufferNormals = reinterpret_cast<const float*>(&(model.buffers[normView.buffer].data[normAccessor.byteOffset + normView.byteOffset]));
					normByteStride = normAccessor.ByteStride(normView) ? (normAccessor.ByteStride(normView) / sizeof(float)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC3);
				}

				if (primitive.attributes.find("TANGENT") != primitive.attributes.end())
				{
					const tinygltf::Accessor& tangentAccessor = model.accessors[primitive.attributes.find("TANGENT")->second];
					const tinygltf::BufferView& tangentView = model.bufferViews[tangentAccessor.bufferView];
					bufferTangents = reinterpret_cast<const float*>(&(model.buffers[tangentView.buffer].data[tangentAccessor.byteOffset + tangentView.byteOffset]));
					tangentByteStride = tangentAccessor.ByteStride(tangentView) ? (tangentAccessor.ByteStride(tangentView) / sizeof(float)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC4);
				}

				// UVs
				if (primitive.attributes.find("TEXCOORD_0") != primitive.attributes.end())
				{
					const tinygltf::Accessor& uvAccessor = model.accessors[primitive.attributes.find("TEXCOORD_0")->second];
					const tinygltf::BufferView& uvView = model.bufferViews[uvAccessor.bufferView];
					bufferTexCoordSet[0] = reinterpret_cast<const float*>(&(model.buffers[uvView.buffer].data[uvAccessor.byteOffset + uvView.byteOffset]));
					uvByteStride[0] = uvAccessor.ByteStride(uvView) ? (uvAccessor.ByteStride(uvView) / sizeof(float)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC2);
				}
				if (primitive.attributes.find("TEXCOORD_1") != primitive.attributes.end())
				{
					const tinygltf::Accessor& uvAccessor = model.accessors[primitive.attributes.find("TEXCOORD_1")->second];
					const tinygltf::BufferView& uvView = model.bufferViews[uvAccessor.bufferView];
					bufferTexCoordSet[1] = reinterpret_cast<const float*>(&(model.buffers[uvView.buffer].data[uvAccessor.byteOffset + uvView.byteOffset]));
					uvByteStride[1] = uvAccessor.ByteStride(uvView) ? (uvAccessor.ByteStride(uvView) / sizeof(float)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC2);
				}

				// Vertex colors
				if (primitive.attributes.find("COLOR_0") != primitive.attributes.end())
				{
					const tinygltf::Accessor& accessor = model.accessors[primitive.attributes.find("COLOR_0")->second];
					const tinygltf::BufferView& view = model.bufferViews[accessor.bufferView];
					bufferColorSet[0] = reinterpret_cast<const float*>(&(model.buffers[view.buffer].data[accessor.byteOffset + view.byteOffset]));
					colorByteStride[0] = accessor.ByteStride(view) ? (accessor.ByteStride(view) / sizeof(float)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC3);
				}
				if (primitive.attributes.find("COLOR_1") != primitive.attributes.end())
				{
					const tinygltf::Accessor& accessor = model.accessors[primitive.attributes.find("COLOR_1")->second];
					const tinygltf::BufferView& view = model.bufferViews[accessor.bufferView];
					bufferColorSet[1] = reinterpret_cast<const float*>(&(model.buffers[view.buffer].data[accessor.byteOffset + view.byteOffset]));
					colorByteStride[1] = accessor.ByteStride(view) ? (accessor.ByteStride(view) / sizeof(float)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC3);
				}

				// Skinning
				// Joints
				if (primitive.attributes.find("JOINTS_0") != primitive.attributes.end())
				{
					const tinygltf::Accessor& jointAccessor = model.accessors[primitive.attributes.find("JOINTS_0")->second];
					const tinygltf::BufferView& jointView = model.bufferViews[jointAccessor.bufferView];
					bufferJoints = &(model.buffers[jointView.buffer].data[jointAccessor.byteOffset + jointView.byteOffset]);
					jointComponentType = jointAccessor.componentType;
					jointByteStride = jointAccessor.ByteStride(jointView) ? (jointAccessor.ByteStride(jointView) / tinygltf::GetComponentSizeInBytes(jointComponentType)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC4);
				}

				if (primitive.attributes.find("WEIGHTS_0") != primitive.attributes.end())
				{
					const tinygltf::Accessor& weightAccessor = model.accessors[primitive.attributes.find("WEIGHTS_0")->second];
					const tinygltf::BufferView& weightView = model.bufferViews[weightAccessor.bufferView];
					bufferWeights = reinterpret_cast<const float*>(&(model.buffers[weightView.buffer].data[weightAccessor.byteOffset + weightView.byteOffset]));
					weightByteStride = weightAccessor.ByteStride(weightView) ? (weightAccessor.ByteStride(weightView) / sizeof(float)) : tinygltf::GetNumComponentsInType(TINYGLTF_TYPE_VEC4);
				}

				hasSkin = (bufferJoints && bufferWeights);

				if (loaderInfo.vertexPos + posAccessor.count > loaderInfo.vertexBuffer.size())
				{
					loaderInfo.vertexBuffer.resize(loaderInfo.vertexPos + posAccessor.count);
				}

				for (size_t v = 0; v < posAccessor.count; v++)
				{
					Vertex& vert = loaderInfo.vertexBuffer[loaderInfo.vertexPos];
					vert.pos = glm::vec4(glm::make_vec3(&bufferPos[v * posByteStride]), 1.0f);
					vert.normal = glm::normalize(glm::vec3(bufferNormals ? glm::make_vec3(&bufferNormals[v * normByteStride]) : glm::vec3(1.0f, 0.0f, 0.0f)));

					for (size_t k = 0; k < ARRAYSIZE(vert.uv); ++k)
					{
						vert.uv[k] = bufferTexCoordSet[k] ? glm::make_vec2(&bufferTexCoordSet[k][v * uvByteStride[k]]) : glm::vec3(0.0f);
					}
					for (size_t k = 0; k < ARRAYSIZE(vert.color); ++k)
					{
						vert.color[k] = bufferColorSet[k] ? glm::make_vec4(&bufferColorSet[k][v * colorByteStride[k]]) : glm::vec4(0.0f);
					}

#ifdef TINYGLTF_NO_STB_IMAGE
					// vert.uv0.y = 1.0f - vert.uv0.y;
					// vert.uv1.y = 1.0f - vert.uv1.y;
#endif

					glm::vec4 tangent = bufferTangents ? glm::make_vec4(&bufferTangents[v * tangentByteStride]) : glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);

					// They are not perpendicular to each other, seek a truly perpendicular
					if (abs(glm::dot(vert.normal, glm::vec3(tangent.x, tangent.y, tangent.z))) > 0.001f)
					{
						if (abs(glm::dot(vert.normal, glm::vec3(1.0f, 0.0f, 0.0f))) > 0.001f)
						{
							tangent = glm::vec4(glm::normalize(glm::cross(vert.normal, glm::vec3(0.0f, 1.0f, 0.0f))), 1.0f);
						}
						else
						{
							tangent = glm::vec4(glm::normalize(glm::cross(vert.normal, glm::vec3(1.0f, 0.0f, 0.0f))), 1.0f);
						}
					}

					vert.tangent = glm::vec3(tangent.x, tangent.y, tangent.z);
					// https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#meshes-overview
					vert.binormal = glm::normalize(glm::cross(vert.normal, vert.tangent)) * tangent.w;

					if (hasSkin)
					{
						switch (jointComponentType)
						{
							case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
							{
								const uint16_t* buf = static_cast<const uint16_t*>(bufferJoints);
								vert.joint0 = glm::vec4(glm::make_vec4(&buf[v * jointByteStride]));
								break;
							}
							case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
							{
								const uint8_t* buf = static_cast<const uint8_t*>(bufferJoints);
								vert.joint0 = glm::vec4(glm::make_vec4(&buf[v * jointByteStride]));
								break;
							}
							default:
							{
								// Not supported by spec
								KLog::Logger->Log(LL_ERROR, "Joint component type %d not supported!", jointComponentType);
								break;
							}
						}
					}
					else
					{
						vert.joint0 = glm::vec4(0.0f);
					}
					vert.weight0 = hasSkin ? glm::make_vec4(&bufferWeights[v * weightByteStride]) : glm::vec4(0.0f);
					// Fix for all zero weights
					if (glm::length(vert.weight0) == 0.0f) {
						vert.weight0 = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
					}
					loaderInfo.vertexPos++;
				}

				hasNormal = bufferNormals;
				hasTangent = bufferTangents;
			}
			if (shareVertices)
			{
				sharedVertices->second = { vertexStart, vertexCount };
			}

			// Indices
			if (hasIndices)
			{
				const tinygltf::Accessor& accessor = model.accessors[primitive.indices > -1 ? primitive.indices : 0];
				const tinygltf::BufferView& bufferView = model.bufferViews[accessor.bufferView];
				const tinygltf::Buffer& buffer = model.buffers[bufferView.buffer];

				indexCount = static_cast<uint32_t>(accessor.count);
				const void* dataPtr = &(buffer.data[accessor.byteOffset + bufferView.byteOffset]);

				if (loaderInfo.indexPos + accessor.count > loaderInfo.indexBuffer.size())
				{
					loaderInfo.indexBuffer.resize(loaderInfo.indexPos + accessor.count);
				}

				switch (accessor.componentType)
				{
					case TINYGLTF_PARAMETER_TYPE_UNSIGNED_INT:
					{
						const uint32_t* buf = static_cast<const uint32_t*>(dataPtr);
						for (size_t index = 0; index < accessor.count; index++)
						{
							loaderInfo.indexBuffer[loaderInfo.indexPos] = buf[index] + vertexStart;
							loaderInfo.indexPos++;
						}
						break;
					}
					case TINYGLTF_PARAMETER_TYPE_UNSIGNED_SHORT:
					{
						const uint16_t* buf = static_cast<const uint16_t*>(dataPtr);
						for (size_t index = 0; index < accessor.count; index++)
						{
							loaderInfo.indexBuffer[loaderInfo.indexPos] = buf[index] + vertexStart;
							loaderInfo.indexPos++;
						}
						break;
					}
					case TINYGLTF_PARAMETER_TYPE_UNSIGNED_BYTE:
					{
						const uint8_t* buf = static_cast<const uint8_t*>(dataPtr);
						for (size_t index = 0; index < accessor.count; index++)
						{
							loaderInfo.indexBuffer[loaderInfo.indexPos] = buf[index] + vertexStart;
							loaderInfo.indexPos++;
						}
						break;
					}
					default:
					{
						KLog::Logger->Log(LL_ERROR, "Index component type %d not supported!", accessor.componentType);
						return;
					}
				}
			}
#if	GLTF_LOADER_ELIMINATE_COINCIDE_VERTEX || GLTF_LOADER_BUILD_INDEX_IF_NONE
#if !GLTF_LOADER_ELIMINATE_COINCIDE_VERTEX
			else
#endif
			{
				std::vector<Vertex> vertices;
				std::vector<uint32_t> indices;
				std::map<Vertex, uint32_t> vertex_to_index;

				std::vector<Vertex>& vertexBuffer = loaderInfo.vertexBuffer;
				std::vector<uint32_t>& indexBuffer = loaderInfo.indexBuffer;

				uint32_t iterateCount = hasIndices ? indexCount : vertexCount;
				indices.reserve(iterateCount);

				auto VertexAt = [&](uint32_t i) -> const Vertex&
				{
					return hasIndices ? vertexBuffer[indexBuffer[indexStart + i]] : vertexBuffer[vertexStart + i];
				};
				auto GetVertexIndex = [&](const Vertex& vertex)
				{
					auto it = vertex_to_index.find(vertex);
					if (it != vertex_to_index.end())
						return it->second;
					const uint32_t index = vertexStart + static_cast<uint32_t>(vertices.size());
					vertices.push_back(vertex);
					vertex_to_index.emplace(vertex, index);
					return index;
				};

				// Skip collapsed triangles before building the remapped vertex buffer.
				for (uint32_t i = 0; (i + 3) <= iterateCount; i += 3)
				{
					const Vertex& v0 = VertexAt(i);
					const Vertex& v1 = VertexAt(i + 1);
					const Vertex& v2 = VertexAt(i + 2);
					if (v0.pos == v1.pos || v0.pos == v2.pos || v1.pos == v2.pos)
						continue;
					indices.push_back(shareVertices ? indexBuffer[indexStart + i] : GetVertexIndex(v0));
					indices.push_back(shareVertices ? indexBuffer[indexStart + i + 1] : GetVertexIndex(v1));
					indices.push_back(shareVertices ? indexBuffer[indexStart + i + 2] : GetVertexIndex(v2));
				}

				if (!shareVertices)
				{
					loaderInfo.vertexPos -= vertexCount;
				}
				loaderInfo.indexPos -= indexCount;
				if (indices.empty())
					continue;

				indexCount = static_cast<uint32_t>(indices.size());
				if (!shareVertices)
				{
					vertexCount = static_cast<uint32_t>(vertices.size());
					if (loaderInfo.vertexPos + vertices.size() > loaderInfo.vertexBuffer.size())
					{
						loaderInfo.vertexBuffer.resize(loaderInfo.vertexPos + vertices.size());
					}
					std::copy(vertices.begin(), vertices.end(), loaderInfo.vertexBuffer.begin() + loaderInfo.vertexPos);
					loaderInfo.vertexPos += vertexCount;
				}

				if (loaderInfo.indexPos + indexCount > loaderInfo.indexBuffer.size())
				{
					loaderInfo.indexBuffer.resize(loaderInfo.indexPos + indexCount);
				}
				std::copy(indices.begin(), indices.end(), loaderInfo.indexBuffer.begin() + loaderInfo.indexPos);

				loaderInfo.indexPos += indexCount;

				hasIndices = true;
			}
#endif
			glm::vec3 posMax(-FLT_MAX);
			glm::vec3 posMin(FLT_MAX);
			for (uint32_t i = 0; i < (hasIndices ? indexCount : vertexCount); ++i)
			{
				const uint32_t index = hasIndices ? loaderInfo.indexBuffer[indexStart + i] : vertexStart + i;
				const glm::vec3& pos = loaderInfo.vertexBuffer[index].pos;
				posMax = glm::max(posMax, pos);
				posMin = glm::min(posMin, pos);
			}

			std::vector<uint32_t> fakeIndexBuffer;

			if (!hasNormal || !hasTangent)
			{
				if (!hasIndices)
				{
					uint32_t arrayCount = vertexStart + vertexCount;
					assert(arrayCount % 3 == 0);
					fakeIndexBuffer.resize(arrayCount);
					for (uint32_t i = 0; i < arrayCount; ++i)
					{
						fakeIndexBuffer[i] = i;
					}
				}
			}

			if (!hasNormal)
			{
				std::vector<glm::vec3> normals;
				std::vector<uint32_t> counters;

				normals.resize(vertexCount);
				counters.resize(vertexCount);

				std::vector<Vertex>& vertexBuffer = loaderInfo.vertexBuffer;
				const std::vector<uint32_t>& indexBuffer = hasIndices ? loaderInfo.indexBuffer : fakeIndexBuffer;

				assert(indexBuffer.size() % 3 == 0);

				for (uint32_t tri = 0; tri < indexCount / 3; ++tri)
				{
					for (uint32_t idx = 0; idx < 3; ++idx)
					{
						uint32_t idx0 = indexBuffer[indexStart + tri * 3 + idx];
						uint32_t idx1 = indexBuffer[indexStart + tri * 3 + (idx + 1) % 3];
						uint32_t idx2 = indexBuffer[indexStart + tri * 3 + (idx + 2) % 3];

						uint32_t arrayIdx = idx0 - vertexStart;

						glm::vec3 e1 = vertexBuffer[idx1].pos - vertexBuffer[idx0].pos;
						glm::vec3 e2 = vertexBuffer[idx2].pos - vertexBuffer[idx0].pos;

						glm::vec3 normal = glm::normalize(glm::cross(e1, e2));

						float cosine = glm::dot(glm::normalize(e1), glm::normalize(e2));
						float areaWeight = glm::length(e1) * glm::length(e2) * sqrtf(1.0f - cosine * cosine);
						float angleWeight = acosf(cosine);
						float weight = areaWeight * angleWeight;

						normals[arrayIdx] += normal * weight;
						counters[arrayIdx] += 1;
					}
				}

				for (size_t i = 0; i < vertexCount; ++i)
				{
					assert(counters[i] > 0);
					const glm::vec3& normal = normals[i];
					glm::vec3 tangent;
					glm::vec3 bitangent;
					if (abs(glm::dot(normal, glm::vec3(1, 0, 0))) > 0.001f)
					{
						tangent = glm::normalize(glm::cross(normal, glm::vec3(1, 0, 0)));
					}
					else
					{
						tangent = glm::vec3(1, 0, 0);
					}
					bitangent = glm::cross(normal, bitangent);

					vertexBuffer[i + vertexStart].tangent = tangent;
					vertexBuffer[i + vertexStart].binormal = bitangent;
					vertexBuffer[i + vertexStart].normal = normal;
				}
				hasNormal = true;
			}

#if GLTF_LOADER_CALCULATE_TANGENT_BY_UV
			// Calculate tbn by normal and uv0 https://www.bilibili.com/read/cv6012696
			if (!hasTangent)
			{
				std::vector<glm::vec3> normals;
				std::vector<glm::vec3> tangents;
				std::vector<glm::vec3> bitangents;
				std::vector<uint32_t> counters;

				normals.resize(vertexCount);
				tangents.resize(vertexCount);
				bitangents.resize(vertexCount);
				counters.resize(vertexCount);
				
				std::vector<Vertex>& vertexBuffer = loaderInfo.vertexBuffer;
				const std::vector<uint32_t>& indexBuffer = hasIndices ? loaderInfo.indexBuffer : fakeIndexBuffer;

				assert(indexCount % 3 == 0);

				for (uint32_t tri = 0; tri < indexCount / 3; ++tri)
				{
					for (uint32_t idx = 0; idx < 3; ++idx)
					{
						uint32_t idx0 = indexBuffer[indexStart + tri * 3 + idx];
						uint32_t idx1 = indexBuffer[indexStart + tri * 3 + (idx + 1) % 3];
						uint32_t idx2 = indexBuffer[indexStart + tri * 3 + (idx + 2) % 3];

						assert(idx0 >= vertexStart);
						uint32_t arrayIdx = idx0 - vertexStart;

						glm::vec2 uv0 = vertexBuffer[idx0].uv[0];
						glm::vec2 uv1 = vertexBuffer[idx1].uv[0];
						glm::vec2 uv2 = vertexBuffer[idx2].uv[0];

						glm::vec3 e1 = vertexBuffer[idx1].pos - vertexBuffer[idx0].pos;
						glm::vec3 e2 = vertexBuffer[idx2].pos - vertexBuffer[idx0].pos;

						float delta_u1 = uv1[0] - uv0[0];
						float delta_u2 = uv2[0] - uv0[0];
						float delta_v1 = uv1[1] - uv0[1];
						float delta_v2 = uv2[1] - uv0[1];

						bool needRandomTangent = false;

						glm::vec3 tangent, bitangent, normal;

						// We have delta uv
						if (abs(delta_v1 * delta_u2 - delta_v2 * delta_u1) > 1e-2f)
						{
							tangent = (delta_v1 * e2 - delta_v2 * e1) / (delta_v1 * delta_u2 - delta_v2 * delta_u1);
							bitangent = (-delta_u1 * e2 + delta_u2 * e1) / (delta_v1 * delta_u2 - delta_v2 * delta_u1);

							if (glm::length(tangent) > 1e-2f && glm::length(bitangent) > 1e-2f)
							{
								tangent = glm::normalize(tangent);
								bitangent = glm::normalize(bitangent);
							}
							else
							{
								needRandomTangent = true;
							}
						}
						else
						{
							needRandomTangent = true;
						}

						if (needRandomTangent)
						{
							// Keep the original normal
							normal = vertexBuffer[idx0].normal;
							if (abs(glm::dot(normal, glm::vec3(1.0f, 0.0f, 0.0f)) > 1.0f - 1e-2f))
							{
								tangent = glm::normalize(glm::cross(normal, glm::vec3(0.0f, 1.0f, 0.0f)));
							}
							else
							{
								tangent = glm::normalize(glm::cross(normal, glm::vec3(1.0f, 0.0f, 0.0f)));
							}							
							bitangent = glm::normalize(glm::cross(normal, tangent));
						}
						else
						{
							normal = glm::normalize(glm::cross(tangent, bitangent));
						}

						// https://blog.csdn.net/n5/article/details/104215400
						float cosine = glm::dot(glm::normalize(e1), glm::normalize(e2));
						float areaWeight = glm::length(e1) * glm::length(e2) * sqrtf(1.0f - cosine * cosine);
						float angleWeight = acosf(cosine);
						float weight = needRandomTangent ? 1.0f : areaWeight * angleWeight;

						normals[arrayIdx] += normal * weight;
						tangents[arrayIdx] += tangent * weight;
						bitangents[arrayIdx] += bitangent * weight;
						counters[arrayIdx] += 1;
					}
				}

				for (uint32_t i = 0; i < vertexCount; ++i)
				{
					assert(counters[i] > 0);
					tangents[i] = glm::normalize(tangents[i]);
					bitangents[i] = glm::normalize(bitangents[i]);
					normals[i] = glm::normalize(normals[i]);

					if (glm::dot(normals[i], vertexBuffer[i + vertexStart].normal) > 0.0f)
					{
						vertexBuffer[i + vertexStart].tangent = tangents[i];
						vertexBuffer[i + vertexStart].binormal = bitangents[i];
						vertexBuffer[i + vertexStart].normal = normals[i];
					}
				}
				hasTangent = true;
			}
#endif

#if GLTF_LOADER_DO_YUP_TO_ZUP
			{
				std::vector<Vertex>& vertexBuffer = loaderInfo.vertexBuffer;
				const glm::mat4 yup_to_zup(glm::vec4(1, 0, 0, 0), glm::vec4(0, 0, 1, 0), glm::vec4(0, -1, 0, 0), glm::vec4(0, 0, 0, 1));

				for (uint32_t i = 0; i < vertexCount; ++i)
				{
					vertexBuffer[i + vertexStart].pos = yup_to_zup * glm::vec4(vertexBuffer[i + vertexStart].pos, 1.0f);
					vertexBuffer[i + vertexStart].tangent = yup_to_zup * glm::vec4(vertexBuffer[i + vertexStart].tangent, 0.0f);
					vertexBuffer[i + vertexStart].binormal = yup_to_zup * glm::vec4(vertexBuffer[i + vertexStart].binormal, 0.0f);
					vertexBuffer[i + vertexStart].normal = yup_to_zup * glm::vec4(vertexBuffer[i + vertexStart].normal, 0.0f);
				}
			}
#endif

			PrimitivePtr newPrimitive = PrimitivePtr(KNEW Primitive(
				indexStart, indexCount,
				vertexStart, vertexCount,
				primitive.material > -1 ? m_Materials[primitive.material] : m_Materials.back())
			);

			newPrimitive->SetBoundingBox(posMin, posMax);
			newMesh->primitives.push_back(newPrimitive);
		}

		// Mesh BB from BBs of primitives
		for (auto p : newMesh->primitives)
		{
			if (!newMesh->bb.IsDefault())
			{
				newMesh->bb = p->bb;
			}
			newMesh->bb = newMesh->bb.Merge(p->bb);
		}
		newNode->mesh = newMesh;
	}

	if (!parent)
	{
		m_Nodes.push_back(newNode);
	}
	else
	{
		parent->children.push_back(newNode);
	}
	m_LinearNodes.push_back(newNode);
}

bool KGLTFLoader::AppendMeshIntoResult(NodePtr node, KMeshRawData& result)
{
	if (node->mesh)
	{
		for (PrimitivePtr primitive : node->mesh->primitives)
		{
			KMeshRawData::ModelPart part;

			Material& material = primitive->material;

			part.material.alphaMode = material.alphaMode;

			part.material.alphaMask = material.alphaMask;
			part.material.alphaMaskCutoff = material.alphaMaskCutoff;
			part.material.metallicFactor = material.metallicFactor;
			part.material.roughnessFactor = material.roughnessFactor;
			part.material.baseColorFactor = material.baseColorFactor;

			part.material.emissiveFactor = material.emissiveFactor;
			part.material.doubleSided = material.doubleSided;

			part.material.metalWorkFlow = material.pbrWorkflows.metallicRoughness;

			part.material.extension.diffuseFactor = material.extension.diffuseFactor;
			Texture* diffuseTexture = material.pbrWorkflows.metallicRoughness ? material.baseColorTexture : material.extension.diffuseTexture;
			part.material.extension.specularFactor = glm::vec4(material.extension.specularFactor, 0);
			
			for (uint32_t i = 0; i < MTS_COUNT; ++i)
			{
				if (i == MTS_BASE_COLOR && diffuseTexture)
				{
					part.material.urls[i] = diffuseTexture->url;
					part.material.codecs[i] = diffuseTexture->codec;
					part.material.samplers[i] = diffuseTexture->sampler;
					part.material.texCoordSets.baseColor = material.texCoordSets.baseColor;
				}
				if (i == MTS_NORMAL && material.normalTexture)
				{
					part.material.urls[i] = material.normalTexture->url;
					part.material.codecs[i] = material.normalTexture->codec;
					part.material.samplers[i] = material.normalTexture->sampler;
					part.material.texCoordSets.normal = material.texCoordSets.normal;
				}
				if (i == MTS_SPECULAR_GLOSINESS && !material.pbrWorkflows.metallicRoughness && material.extension.specularGlossinessTexture)
				{
					part.material.urls[i] = material.extension.specularGlossinessTexture->url;
					part.material.codecs[i] = material.extension.specularGlossinessTexture->codec;
					part.material.samplers[i] = material.extension.specularGlossinessTexture->sampler;
					part.material.texCoordSets.specularGlossiness = material.texCoordSets.specularGlossiness;
				}
				if (i == MTS_METAL_ROUGHNESS && material.pbrWorkflows.metallicRoughness && material.metallicRoughnessTexture)
				{
					part.material.urls[i] = material.metallicRoughnessTexture->url;
					part.material.codecs[i] = material.metallicRoughnessTexture->codec;
					part.material.samplers[i] = material.metallicRoughnessTexture->sampler;
					part.material.texCoordSets.metallicRoughness = material.texCoordSets.metallicRoughness;
				}
				if (i == MTS_EMISSIVE && material.emissiveTexture)
				{
					part.material.urls[i] = material.emissiveTexture->url;
					part.material.codecs[i] = material.emissiveTexture->codec;
					part.material.samplers[i] = material.emissiveTexture->sampler;
					part.material.texCoordSets.emissive = material.texCoordSets.emissive;
				}
				if (i == MTS_AMBIENT_OCCLUSION && material.occlusionTexture)
				{
					part.material.urls[i] = material.occlusionTexture->url;
					part.material.codecs[i] = material.occlusionTexture->codec;
					part.material.samplers[i] = material.occlusionTexture->sampler;
					part.material.texCoordSets.occlusion = material.texCoordSets.occlusion;
				}
			}

			part.indexBase = primitive->firstIndex;
			part.indexCount = primitive->indexCount;
			part.vertexBase = primitive->firstvertex;
			part.vertexCount = primitive->vertexCount;

			result.parts.push_back(part);
		}
	}

	for (NodePtr childNode : node->children)
	{
		AppendMeshIntoResult(childNode, result);
	}

	for (uint32_t i = 0; i < 3; ++i)
	{
		result.extend.min[i] = m_Dimensions.min[i];
		result.extend.max[i] = m_Dimensions.max[i];
	}

	return true;
}

bool KGLTFLoader::ConvertIntoResult(const KAssetImportOption& importOption, KMeshRawData& result)
{
	result = KMeshRawData();

	const float* scale = importOption.scale;
	const float* center = importOption.center;
	const float* uvScale = importOption.uvScale;

	const std::vector<Vertex>& loaderVertexBuffer = loaderInfo.vertexBuffer;

	result.vertexCount = (uint32_t)loaderVertexBuffer.size();
	result.verticesDatas.resize(importOption.components.size());

	for (size_t comIdx = 0; comIdx < importOption.components.size(); ++comIdx)
	{
		const auto& componentGroup = importOption.components[comIdx];
		KMeshRawData::VertexDataBuffer& vertexData = result.verticesDatas[comIdx];

		std::vector<float> vertexBuffer;

		for (size_t vertIdx = 0; vertIdx < loaderVertexBuffer.size(); ++vertIdx)
		{
			const Vertex& vertex = loaderVertexBuffer[vertIdx];

			for (const AssetVertexComponent& component : componentGroup)
			{
				switch (component)
				{
					case AVC_POSITION_3F:
						vertexBuffer.push_back(vertex.pos[0] * scale[0] + center[0]);
						vertexBuffer.push_back(vertex.pos[1] * scale[1] + center[1]);
						vertexBuffer.push_back(vertex.pos[2] * scale[2] + center[2]);
						break;
					case AVC_NORMAL_3F:
						vertexBuffer.push_back(vertex.normal[0]);
						vertexBuffer.push_back(vertex.normal[1]);
						vertexBuffer.push_back(vertex.normal[2]);
						break;
					case AVC_UV_2F:
					case AVC_UV2_2F:
						vertexBuffer.push_back(vertex.uv[component - AVC_UV_2F][0] * uvScale[0]);
						vertexBuffer.push_back(vertex.uv[component - AVC_UV_2F][1] * uvScale[1]);
						break;
					case AVC_COLOR0_3F:
					case AVC_COLOR1_3F:
					case AVC_COLOR2_3F:
					case AVC_COLOR3_3F:
					case AVC_COLOR4_3F:
					case AVC_COLOR5_3F:
						vertexBuffer.push_back(vertex.color[component - AVC_COLOR0_3F][0]);
						vertexBuffer.push_back(vertex.color[component - AVC_COLOR0_3F][1]);
						vertexBuffer.push_back(vertex.color[component - AVC_COLOR0_3F][2]);
						break;
					case AVC_TANGENT_3F:
						vertexBuffer.push_back(vertex.tangent[0]);
						vertexBuffer.push_back(vertex.tangent[1]);
						vertexBuffer.push_back(vertex.tangent[2]);
						break;
					case AVC_BINORMAL_3F:
						vertexBuffer.push_back(vertex.binormal[0]);
						vertexBuffer.push_back(vertex.binormal[1]);
						vertexBuffer.push_back(vertex.binormal[2]);
						break;
					default:
						assert(false && "unknown format");
						break;
				}
			}
		}

		vertexData.resize(vertexBuffer.size() * sizeof(vertexBuffer[0]));
		memcpy(vertexData.data(), vertexBuffer.data(), vertexBuffer.size() * sizeof(vertexBuffer[0]));
	}

	result.indexCount = (uint32_t)loaderInfo.indexBuffer.size();
	if (result.vertexCount > 65536)
	{
		result.index16Bit = false;
		result.indicesData.resize(result.indexCount * sizeof(loaderInfo.indexBuffer[0]));
		memcpy(result.indicesData.data(), loaderInfo.indexBuffer.data(), result.indexCount * sizeof(loaderInfo.indexBuffer[0]));
	}
	else
	{
		result.index16Bit = true;
		std::vector<uint16_t> indices;
		indices.resize(result.indexCount);
		for (uint32_t i = 0; i < result.indexCount; ++i)
		{
			indices[i] = (uint16_t)loaderInfo.indexBuffer[i];
		}
		result.indicesData.resize(result.indexCount * sizeof(indices[0]));
		memcpy(result.indicesData.data(), indices.data(), result.indexCount * sizeof(indices[0]));
	}	

	for (NodePtr node : m_Nodes)
	{
		AppendMeshIntoResult(node, result);
	}

	result.lights = m_ImportedLights;

	return true;
}

void KGLTFLoader::CalculateBoundingBox(NodePtr node, Node* parent)
{
	KAABBBox& parentBvh = parent ? parent->bvh : KAABBBox();

	if (node->mesh)
	{
		if (node->mesh->bb.IsDefault())
		{
			node->aabb = node->mesh->bb.Transform(node->GetMatrix());
			if (node->children.size() == 0)
			{
				node->bvh = node->aabb;
			}
		}
	}

	parentBvh = parentBvh.Merge(node->bvh);

	for (NodePtr child : node->children)
	{
		CalculateBoundingBox(child, node.get());
	}
}

void KGLTFLoader::SetSceneDimensions()
{
	// Calculate binary volume hierarchy for all nodes in the scene
	for (NodePtr node : m_Nodes)
	{
		CalculateBoundingBox(node, nullptr);
	}

	m_Dimensions.min = glm::vec3(FLT_MAX);
	m_Dimensions.max = glm::vec3(-FLT_MAX);

	for (auto node : m_LinearNodes)
	{
		if (node->bvh.IsDefault())
		{
			m_Dimensions.min = glm::min(m_Dimensions.min, node->bvh.GetMin());
			m_Dimensions.max = glm::max(m_Dimensions.max, node->bvh.GetMax());
		}
	}
}

void KGLTFLoader::TransformMeshVertices()
{
	std::set<uint32_t> transformedRanges;
	for (NodePtr node : m_LinearNodes)
	{
		if (node->mesh)
		{
			glm::mat4 posTransform = node->GetMatrix();
			glm::mat4 vecTransform = glm::mat4(glm::mat3(posTransform));
			glm::mat3 normalTransform = glm::transpose(glm::inverse(glm::mat3(posTransform)));

			for (PrimitivePtr primitive : node->mesh->primitives)
			{
				if (!transformedRanges.insert(primitive->firstvertex).second)
				{
					continue;
				}
				for (uint32_t i = 0; i < primitive->vertexCount; ++i)
				{
					Vertex& vert = loaderInfo.vertexBuffer[primitive->firstvertex + i];
					
					vert.pos = posTransform * glm::vec4(vert.pos, 1);

					vert.normal = glm::normalize(normalTransform * vert.normal);
					vert.tangent = vecTransform * glm::vec4(vert.tangent, 0);
					vert.binormal = vecTransform * glm::vec4(vert.binormal, 0);					
				}
			}
		}
	}
}

bool KGLTFLoader::Import(const char* pszFile, const KAssetImportOption& importOption, KMeshRawData& result)
{
	loaderInfo.vertexRanges.clear();
	m_ImportedLights.clear();
	if (!KFileTool::ParentFolder(pszFile, m_AssetFolder))
	{
		assert(false && "no asset folder");
		return false;
	}

	tinygltf::Model gltfModel;
	bool fileLoaded = LoadModel(pszFile, gltfModel);

	if (fileLoaded)
	{
		if (gltfModel.scenes.size() == 0)
		{
			KLog::Logger->Log(LL_ERROR, "Empty scene gltf file [%s] ", pszFile);
			return false;
		}

		LoadTextureSamplers(gltfModel);
		LoadTextures(gltfModel);
		LoadMaterials(gltfModel);

		uint32_t vertexCount = 0;
		uint32_t indexCount = 0;

		const tinygltf::Scene& scene = gltfModel.scenes[gltfModel.defaultScene > -1 ? gltfModel.defaultScene : 0];

		// Get vertex and index buffer sizes up-front
		for (size_t i = 0; i < scene.nodes.size(); i++)
		{
			if (!GetNodeProps(nullptr, gltfModel.nodes[scene.nodes[i]], gltfModel, vertexCount, indexCount)) return false;
		}

		loaderInfo.vertexBuffer.resize(vertexCount);
		loaderInfo.indexBuffer.resize(indexCount);

		for (size_t i = 0; i < scene.nodes.size(); i++)
		{
			const tinygltf::Node& node = gltfModel.nodes[scene.nodes[i]];
			LoadNode(nullptr, node, scene.nodes[i], gltfModel, loaderInfo, 1.0f);
		}
		if (loaderInfo.vertexPos == 0)
		{
			KLog::Logger->Log(LL_ERROR, "No geometry in gltf file [%s]", pszFile);
			return false;
		}

		if (gltfModel.animations.size() > 0)
		{
			LoadAnimations(gltfModel);
		}
		LoadSkins(gltfModel);

		loaderInfo.vertexBuffer.resize(loaderInfo.vertexPos);
		loaderInfo.indexBuffer.resize(loaderInfo.indexPos);

		SetSceneDimensions();
		TransformMeshVertices();

		ConvertIntoResult(importOption, result);

		return true;
	}
	else
	{
		KLog::Logger->Log(LL_ERROR, "Could not load gltf file [%s] ", pszFile);
		return false;
	}
}

bool KGLTFLoader::LoadLights(const char* pszFile, std::vector<KMeshRawData::Light>& outLights)
{
	outLights.clear();
	if (!pszFile) return false;

	IKFileSystemPtr system = KFileSystem::Manager->GetFileSystem(FSD_RESOURCE);
	if (!system) return false;

	IKDataStreamPtr stream = nullptr;
	if (!system->Open(pszFile, IT_MEMORY, stream) || !stream)
	{
		return false;
	}

	const bool binary = IsBinary(pszFile);
	std::vector<unsigned char> raw(stream->GetSize());
	if (!raw.empty()) stream->Read(raw.data(), raw.size());

	// KHR_lights_punctual lives strictly in the glTF JSON chunk — parse JSON directly with
	// nlohmann::json so we NEVER open or load massive external .bin geometry files (e.g. 723 MB Inferno.bin).
	const unsigned char* jsonBegin = raw.data();
	size_t jsonLen = raw.size();
	if (binary)
	{
		if (raw.size() < 20) return false;
		uint32_t chunkLen = 0;
		std::memcpy(&chunkLen, raw.data() + 12, sizeof(uint32_t));
		jsonBegin = raw.data() + 20;
		jsonLen = std::min<size_t>(chunkLen, raw.size() - 20);
	}

	static const char kLightsTag[] = "KHR_lights_punctual";
	const size_t kTagLen = sizeof(kLightsTag) - 1;
	if (jsonLen < kTagLen)
	{
		return false;
	}
	const char* jsonStr = reinterpret_cast<const char*>(jsonBegin);
	if (std::search(jsonStr, jsonStr + jsonLen, kLightsTag, kLightsTag + kTagLen) == jsonStr + jsonLen)
	{
		return false;
	}

	nlohmann::json doc = nlohmann::json::parse(jsonStr, jsonStr + jsonLen, nullptr, false);
	if (doc.is_discarded() || !doc.is_object())
	{
		return false;
	}

	auto extIt = doc.find("extensions");
	if (extIt == doc.end() || !extIt->is_object()) return false;
	auto khrIt = extIt->find("KHR_lights_punctual");
	if (khrIt == extIt->end() || !khrIt->is_object()) return false;
	auto lightsIt = khrIt->find("lights");
	if (lightsIt == khrIt->end() || !lightsIt->is_array() || lightsIt->empty()) return false;
	auto nodesIt = doc.find("nodes");
	auto scenesIt = doc.find("scenes");
	if (nodesIt == doc.end() || !nodesIt->is_array() || scenesIt == doc.end() || !scenesIt->is_array() || scenesIt->empty())
	{
		return false;
	}

	const nlohmann::json& jLights = *lightsIt;
	const nlohmann::json& jNodes = *nodesIt;

	auto buildNodeLocalMatrix = [](const nlohmann::json& jNode) -> glm::mat4
	{
		auto matIt = jNode.find("matrix");
		if (matIt != jNode.end() && matIt->is_array() && matIt->size() == 16)
		{
			glm::mat4 m(1.0f);
			float* dst = glm::value_ptr(m);
			for (size_t i = 0; i < 16; ++i)
			{
				dst[i] = (*matIt)[i].is_number() ? (*matIt)[i].get<float>() : (i % 5 == 0 ? 1.0f : 0.0f);
			}
			return m;
		}
		glm::vec3 t(0.0f);
		glm::quat r(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 s(1.0f);
		auto tIt = jNode.find("translation");
		if (tIt != jNode.end() && tIt->is_array() && tIt->size() >= 3)
		{
			t = glm::vec3((*tIt)[0].get<float>(), (*tIt)[1].get<float>(), (*tIt)[2].get<float>());
		}
		auto rIt = jNode.find("rotation");
		if (rIt != jNode.end() && rIt->is_array() && rIt->size() >= 4)
		{
			// glTF quaternion order is (x, y, z, w); glm::quat constructor is (w, x, y, z)
			r = glm::quat((*rIt)[3].get<float>(), (*rIt)[0].get<float>(), (*rIt)[1].get<float>(), (*rIt)[2].get<float>());
		}
		auto sIt = jNode.find("scale");
		if (sIt != jNode.end() && sIt->is_array() && sIt->size() >= 3)
		{
			s = glm::vec3((*sIt)[0].get<float>(), (*sIt)[1].get<float>(), (*sIt)[2].get<float>());
		}
		return glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r) * glm::scale(glm::mat4(1.0f), s);
	};

	std::function<void(int, const glm::mat4&)> visitNode = [&](int nodeIdx, const glm::mat4& parentMat)
	{
		if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= jNodes.size()) return;
		const nlohmann::json& jNode = jNodes[static_cast<size_t>(nodeIdx)];
		if (!jNode.is_object()) return;

		const glm::mat4 worldMat = parentMat * buildNodeLocalMatrix(jNode);

		auto nExtIt = jNode.find("extensions");
		if (nExtIt != jNode.end() && nExtIt->is_object())
		{
			auto nKhrIt = nExtIt->find("KHR_lights_punctual");
			if (nKhrIt != nExtIt->end() && nKhrIt->is_object())
			{
				auto lIdxIt = nKhrIt->find("light");
				if (lIdxIt != nKhrIt->end() && lIdxIt->is_number_integer())
				{
					const int lIdx = lIdxIt->get<int>();
					if (lIdx >= 0 && static_cast<size_t>(lIdx) < jLights.size() && jLights[static_cast<size_t>(lIdx)].is_object())
					{
						const nlohmann::json& gl = jLights[static_cast<size_t>(lIdx)];
						KMeshRawData::Light imported;
						std::string lName = gl.value("name", std::string());
						if (lName.empty()) lName = jNode.value("name", std::string());
						imported.name = !lName.empty() ? lName : ("Light_" + std::to_string(lIdx));

						const std::string lType = gl.value("type", std::string("point"));
						if (lType == "directional") imported.type = 0;
						else if (lType == "spot") imported.type = 2;
						else imported.type = 1;

						auto cIt = gl.find("color");
						if (cIt != gl.end() && cIt->is_array() && cIt->size() >= 3)
						{
							imported.color = glm::vec3((*cIt)[0].get<float>(), (*cIt)[1].get<float>(), (*cIt)[2].get<float>());
						}
						const float intensity = gl.value("intensity", 1.0f);
						const float range = gl.value("range", 0.0f);
						imported.intensity = (intensity > 0.0f) ? intensity : 1.0f;
						imported.range = (range > 0.0f) ? range : 200.0f;

						if (imported.type == 2)
						{
							constexpr float kRadToDeg = 57.2957795f;
							float outerRad = 0.0f;
							float innerRad = 0.0f;
							auto spotIt = gl.find("spot");
							if (spotIt != gl.end() && spotIt->is_object())
							{
								outerRad = spotIt->value("outerConeAngle", 0.0f);
								innerRad = spotIt->value("innerConeAngle", 0.0f);
							}
							const float outerDeg = (outerRad > 0.0f) ? (outerRad * kRadToDeg) : 45.0f;
							const float innerDeg = (innerRad >= 0.0f) ? (innerRad * kRadToDeg) : 0.0f;
							imported.outerConeAngle = glm::clamp(outerDeg, 1.0f, 89.0f);
							imported.innerConeAngle = glm::clamp(innerDeg, 0.0f, imported.outerConeAngle);
						}
						imported.worldMatrix = worldMat;
						outLights.push_back(std::move(imported));
					}
				}
			}
		}

		auto chIt = jNode.find("children");
		if (chIt != jNode.end() && chIt->is_array())
		{
			for (const auto& child : *chIt)
			{
				if (child.is_number_integer())
				{
					visitNode(child.get<int>(), worldMat);
				}
			}
		}
	};

	int defaultScene = doc.value("scene", 0);
	if (defaultScene < 0 || static_cast<size_t>(defaultScene) >= scenesIt->size()) defaultScene = 0;
	const nlohmann::json& jScene = (*scenesIt)[static_cast<size_t>(defaultScene)];
	if (jScene.is_object())
	{
		auto snIt = jScene.find("nodes");
		if (snIt != jScene.end() && snIt->is_array())
		{
			for (const auto& rootNode : *snIt)
			{
				if (rootNode.is_number_integer())
				{
					visitNode(rootNode.get<int>(), glm::mat4(1.0f));
				}
			}
		}
	}

	return !outLights.empty();
}
