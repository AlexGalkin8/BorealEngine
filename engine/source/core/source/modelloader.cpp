#include <engine/core/asset/modelloader.h>

#include <engine/core/asset/gltfloader.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>

#include <algorithm>
#include <cctype>
#include <filesystem>

#ifndef BOREAL_USE_ASSIMP
#define BOREAL_USE_ASSIMP 1
#endif

#if BOREAL_USE_ASSIMP

#include <assimp/BaseImporter.h>
#include <assimp/Importer.hpp>
#include <assimp/importerdesc.h>
#include <assimp/GltfMaterial.h>
#include <assimp/config.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include "../../../third_party/tinygltf/source/stb_image.h"


#define JSON_NOEXCEPTION
#include "../../../third_party/tinygltf/source/json.hpp"

#include <cmath>
#include <fstream>
#include <limits>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <utility>
#endif


namespace asset {

#if BOREAL_USE_ASSIMP
namespace {

struct TextureBinding
{
	int32_t index = -1;
	uint32_t uv_channel = 0;
};


struct MaterialBindings
{
	TextureBinding color;
	TextureBinding normal;
	TextureBinding metallic_roughness;
	TextureBinding emissive;
	TextureBinding occlusion;
};


using TextureIndices = std::unordered_map<std::string, int32_t>;


TexturePixels readImageBytes(const std::filesystem::path& path)
{
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = file.tellg();
	if (size <= 0 || size > std::numeric_limits<int>::max())
	{
		return {};
	}

	TexturePixels bytes(static_cast<size_t>(size));
	file.seekg(0);
	if (!file.read(reinterpret_cast<char*>(bytes.data()), size))
	{
		return {};
	}
	return bytes;
}


bool loadTextureData(const aiScene& scene, const std::filesystem::path& directory, const aiString& path, LoadedTextureData& texture,
	bool defer_texture_decoding)
{
	const aiTexture* embedded = scene.GetEmbeddedTexture(path.C_Str());
	if (embedded && embedded->mHeight > 0)
	{
		if (embedded->mWidth > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
			embedded->mHeight > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()))
		{
			return false;
		}

		texture.width = static_cast<int32_t>(embedded->mWidth);
		texture.height = static_cast<int32_t>(embedded->mHeight);
		texture.component_count = 4;
		const size_t count = static_cast<size_t>(texture.width) * texture.height;
		texture.pixel_data.resize(count * 4);
		for (size_t i = 0; i < count; ++i)
		{
			const aiTexel& texel = embedded->pcData[i];
			texture.pixel_data[i * 4] = texel.r;
			texture.pixel_data[i * 4 + 1] = texel.g;
			texture.pixel_data[i * 4 + 2] = texel.b;
			texture.pixel_data[i * 4 + 3] = texel.a;
		}
		return true;
	}

	TexturePixels file_bytes;
	const uint8_t* bytes = nullptr;
	int size = 0;
	if (embedded)
	{
		if (embedded->mWidth > static_cast<uint32_t>(std::numeric_limits<int>::max()))
		{
			return false;
		}
		bytes = reinterpret_cast<const uint8_t*>(embedded->pcData);
		size = static_cast<int>(embedded->mWidth);
	}
	else
	{
		const std::filesystem::path image_path = std::filesystem::path(utility::translateStringToWString(path.C_Str()));
		file_bytes = readImageBytes(directory / image_path);
		if (file_bytes.empty() && image_path.has_parent_path())
		{
			file_bytes = readImageBytes(directory / image_path.filename());
		}
		bytes = file_bytes.data();
		size = static_cast<int>(file_bytes.size());
	}

	if (size == 0)
	{
		return false;
	}

	int original_channels = 0;
	if (defer_texture_decoding)
	{
		if (!stbi_info_from_memory(bytes, size, &texture.width, &texture.height, &original_channels))
		{
			return false;
		}
		texture.component_count = 4;
		texture.encoded_data = embedded ? TexturePixels(bytes, bytes + size) : std::move(file_bytes);
		return true;
	}

	const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
		stbi_load_from_memory(bytes, size, &texture.width, &texture.height, &original_channels, STBI_rgb_alpha), stbi_image_free);
	if (!pixels)
	{
		return false;
	}

	texture.component_count = 4;
	const size_t byte_count = static_cast<size_t>(texture.width) * texture.height * texture.component_count;
	texture.pixel_data.assign(pixels.get(), pixels.get() + byte_count);
	return true;
}


TextureBinding loadTexture(const aiScene& scene, const aiMaterial& material, const std::filesystem::path& directory,
	aiTextureType type, TextureIndices& indices, LoadedModelData& output, bool defer_texture_decoding)
{
	aiString path;
	uint32_t uv_channel = 0;
	if (material.GetTexture(type, 0, &path, nullptr, &uv_channel) != AI_SUCCESS)
	{
		return {};
	}

	const std::string uri = path.C_Str();
	const TextureIndices::const_iterator existing = indices.find(uri);
	if (existing != indices.end())
	{
		return { existing->second, uv_channel };
	}

	LoadedTextureData texture;
	texture.uri = uri;
	texture.texture_index = static_cast<uint32_t>(output.textures.size());
	if (!loadTextureData(scene, directory, path, texture, defer_texture_decoding))
	{
		LOG_WARNING("Assimp", "Could not decode texture '{}' from '{}'.", uri, directory.string());
		indices.emplace(uri, -1);
		return {};
	}

	const int32_t index = static_cast<int32_t>(texture.texture_index);
	output.textures.push_back(std::move(texture));
	indices.emplace(uri, index);
	return { index, uv_channel };
}


MaterialBindings loadMaterial(const aiScene& scene, uint32_t index, const std::filesystem::path& directory,
	TextureIndices& indices, LoadedModelData& output, bool defer_texture_decoding)
{
	const aiMaterial& input = *scene.mMaterials[index];
	LoadedMaterialData& material = output.materials.emplace_back();
	material.material_index = index;
	aiString name;
	if (input.Get(AI_MATKEY_NAME, name) == AI_SUCCESS)
	{
		material.name = name.C_Str();
	}

	MaterialBindings bindings;
	float glossiness = 0.0f;
	const bool use_specular_glossiness = input.Get(AI_MATKEY_GLOSSINESS_FACTOR, glossiness) == AI_SUCCESS;
	material.uses_specular_glossiness = use_specular_glossiness;
	const bool use_base_color = !use_specular_glossiness && input.GetTextureCount(aiTextureType_BASE_COLOR) > 0;
	const aiTextureType color_type = use_base_color ? aiTextureType_BASE_COLOR : aiTextureType_DIFFUSE;
	bindings.color = loadTexture(scene, input, directory, color_type, indices, output, defer_texture_decoding);
	bindings.normal = loadTexture(scene, input, directory, aiTextureType_NORMALS, indices, output, defer_texture_decoding);
	bindings.emissive = loadTexture(scene, input, directory, aiTextureType_EMISSIVE, indices, output, defer_texture_decoding);
	const aiTextureType occlusion_type = input.GetTextureCount(aiTextureType_AMBIENT_OCCLUSION) > 0
		? aiTextureType_AMBIENT_OCCLUSION : aiTextureType_LIGHTMAP;
	bindings.occlusion = loadTexture(scene, input, directory, occlusion_type, indices, output, defer_texture_decoding);
	const aiTextureType material_type = use_specular_glossiness ? aiTextureType_SPECULAR : aiTextureType_GLTF_METALLIC_ROUGHNESS;
	bindings.metallic_roughness = loadTexture(scene, input, directory, material_type, indices, output, defer_texture_decoding);
	if (use_specular_glossiness)
	{
		material.specular_glossiness_texture_index = bindings.metallic_roughness.index;
	}
	else
	{
		material.metallic_roughness_texture_index = bindings.metallic_roughness.index;
	}
	material.base_color_texture_index = bindings.color.index;
	material.normal_texture_index = bindings.normal.index;
	material.emissive_texture_index = bindings.emissive.index;
	material.occlusion_texture_index = bindings.occlusion.index;
	input.Get(AI_MATKEY_GLTF_TEXTURE_SCALE(aiTextureType_NORMALS, 0), material.normal_scale);
	input.Get(AI_MATKEY_GLTF_TEXTURE_STRENGTH(occlusion_type, 0), material.occlusion_strength);
	aiTextureMapMode wrap_u = aiTextureMapMode_Wrap;
	input.Get(AI_MATKEY_MAPPINGMODE_U(color_type, 0), wrap_u);
	material.clamp_base_color_u = wrap_u == aiTextureMapMode_Clamp;

	aiColor4D color(1, 1, 1, 1);
	if (use_specular_glossiness || input.Get(AI_MATKEY_BASE_COLOR, color) != AI_SUCCESS)
	{
		input.Get(AI_MATKEY_COLOR_DIFFUSE, color);
	}
	float opacity = 1.0f;
	input.Get(AI_MATKEY_OPACITY, opacity);
	material.base_color_factor[0] = color.r;
	material.base_color_factor[1] = color.g;
	material.base_color_factor[2] = color.b;
	material.base_color_factor[3] = std::clamp(std::min(color.a, opacity), 0.0f, 1.0f);
	aiString alpha_mode;
	if (input.Get(AI_MATKEY_GLTF_ALPHAMODE, alpha_mode) == AI_SUCCESS)
	{
		const std::string_view mode = alpha_mode.C_Str();
		if (mode == "MASK")
		{
			material.alpha_mode = EAlphaMode::kMask;
			material.alpha_cutoff = 0.5f;
			input.Get(AI_MATKEY_GLTF_ALPHACUTOFF, material.alpha_cutoff);
		}
		else if (mode == "BLEND")
		{
			material.alpha_mode = EAlphaMode::kBlend;
		}
	}
	else if (material.base_color_factor[3] < 1.0f)
	{
		material.alpha_mode = EAlphaMode::kBlend;
	}
	aiShadingMode shading = aiShadingMode_PBR_BRDF;
	input.Get(AI_MATKEY_SHADING_MODEL, shading);
	material.unlit = shading == aiShadingMode_Unlit;
	int two_sided = 0;
	input.Get(AI_MATKEY_TWOSIDED, two_sided);
	material.double_sided = two_sided != 0;

	material.metallic_factor = 0.0f;
	if (use_specular_glossiness)
	{
		material.roughness_factor = 1.0f - std::clamp(glossiness, 0.0f, 1.0f);
		aiColor3D specular(1.0f, 1.0f, 1.0f);
		if (input.Get(AI_MATKEY_COLOR_SPECULAR, specular) == AI_SUCCESS)
		{
			material.specular_factor[0] = specular.r;
			material.specular_factor[1] = specular.g;
			material.specular_factor[2] = specular.b;
		}
	}
	else
	{
		input.Get(AI_MATKEY_METALLIC_FACTOR, material.metallic_factor);
		input.Get(AI_MATKEY_ROUGHNESS_FACTOR, material.roughness_factor);
	}
	aiColor3D emissive;
	if (input.Get(AI_MATKEY_COLOR_EMISSIVE, emissive) == AI_SUCCESS)
	{
		material.emissive_factor[0] = emissive.r;
		material.emissive_factor[1] = emissive.g;
		material.emissive_factor[2] = emissive.b;
	}
	else if (bindings.emissive.index >= 0)
	{
		std::fill_n(material.emissive_factor, 3, 1.0f);
	}
	return bindings;
}


void readTexcoord(const aiMesh& mesh, uint32_t vertex_index, uint32_t channel, float (&uv)[2])
{
	if (channel < AI_MAX_NUMBER_OF_TEXTURECOORDS && mesh.HasTextureCoords(channel))
	{
		uv[0] = mesh.mTextureCoords[channel][vertex_index].x;
		uv[1] = mesh.mTextureCoords[channel][vertex_index].y;
	}
}


LoadedMeshData loadMesh(const aiMesh& mesh, const MaterialBindings& bindings)
{
	LoadedMeshData output;
	output.vertices.resize(mesh.mNumVertices);
	for (uint32_t i = 0; i < mesh.mNumVertices; ++i)
	{
		LoadedMeshData::Vertex& vertex = output.vertices[i];
		const aiVector3D& position = mesh.mVertices[i];
		vertex.position[0] = position.x;
		vertex.position[1] = position.y;
		vertex.position[2] = position.z;

		const aiVector3D normal = mesh.HasNormals() ? mesh.mNormals[i] : aiVector3D(0.0f, 1.0f, 0.0f);
		vertex.normal[0] = normal.x;
		vertex.normal[1] = normal.y;
		vertex.normal[2] = normal.z;
		if (mesh.HasTangentsAndBitangents() && bindings.normal.uv_channel == 0)
		{
			const aiVector3D& tangent = mesh.mTangents[i];
			vertex.tangent[0] = tangent.x;
			vertex.tangent[1] = tangent.y;
			vertex.tangent[2] = tangent.z;
			vertex.tangent[3] = ((normal ^ tangent) * mesh.mBitangents[i]) < 0.0f ? -1.0f : 1.0f;
		}

		const aiColor4D color = mesh.HasVertexColors(0) ? mesh.mColors[0][i] : aiColor4D(1, 1, 1, 1);
		vertex.color[0] = color.r;
		vertex.color[1] = color.g;
		vertex.color[2] = color.b;
		vertex.color[3] = color.a;
		readTexcoord(mesh, i, bindings.color.uv_channel, vertex.texcoord);
		readTexcoord(mesh, i, bindings.normal.uv_channel, vertex.normal_texcoord);
		readTexcoord(mesh, i, bindings.metallic_roughness.uv_channel, vertex.metallic_roughness_texcoord);
		readTexcoord(mesh, i, bindings.emissive.uv_channel, vertex.emissive_texcoord);
		readTexcoord(mesh, i, bindings.occlusion.uv_channel, vertex.occlusion_texcoord);
	}

	output.indices.reserve(static_cast<size_t>(mesh.mNumFaces) * 3);
	for (uint32_t i = 0; i < mesh.mNumFaces; ++i)
	{
		const aiFace& face = mesh.mFaces[i];
		if (face.mNumIndices == 3)
		{
			output.indices.insert(output.indices.end(), face.mIndices, face.mIndices + 3);
		}
	}
	return output;
}


void collectMeshInstances(const aiNode& node, const math::Matrix4x4& parent, uint32_t parent_index, LoadedModelData& output)
{
	const aiMatrix4x4& matrix = node.mTransformation;
	const math::Matrix4x4 local = {
		matrix.a1, matrix.a2, matrix.a3, matrix.a4,
		matrix.b1, matrix.b2, matrix.b3, matrix.b4,
		matrix.c1, matrix.c2, matrix.c3, matrix.c4,
		matrix.d1, matrix.d2, matrix.d3, matrix.d4
	};
	const math::Matrix4x4 transform = parent * local;
	const uint32_t node_index = static_cast<uint32_t>(output.nodes.size());
	ModelNode& imported_node = output.nodes.emplace_back();
	imported_node.name = node.mName.C_Str();
	imported_node.parent_index = parent_index;
	imported_node.local_transform = local;
	if (parent_index != ModelNode::kNoParent)
	{
		output.nodes[parent_index].children.push_back(node_index);
	}
	for (uint32_t i = 0; i < node.mNumMeshes; ++i)
	{
		imported_node.mesh_indices.push_back(node.mMeshes[i]);
		output.mesh_instances.push_back({ node.mMeshes[i], transform, node_index });
	}
	for (uint32_t i = 0; i < node.mNumChildren; ++i)
	{
		collectMeshInstances(*node.mChildren[i], transform, node_index, output);
	}
}


static bool isBinaryGltf2(const std::string& file_path)
{
	std::string extension = std::filesystem::path(file_path).extension().string();
	std::transform(extension.begin(), extension.end(), extension.begin(),
		[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
	if (extension != ".glb")
	{
		return false;
	}

	constexpr char kGlb2Header[] = { 'g', 'l', 'T', 'F', 2, 0, 0, 0 };
	char header[sizeof(kGlb2Header)] = {};
	std::ifstream file(std::filesystem::path(utility::translateStringToWString(file_path)), std::ios::binary);
	return file.read(header, sizeof(header)) && std::equal(std::begin(header), std::end(header), std::begin(kGlb2Header));
}

void collectPerspectiveCameras(const aiScene& scene, LoadedModelData& output)
{
	for (uint32_t index = 0; index < scene.mNumCameras; ++index)
	{
		const aiCamera& camera = *scene.mCameras[index];
		const aiNode* node = scene.mRootNode->FindNode(camera.mName);
		if (!node || !std::isfinite(camera.mHorizontalFOV) || camera.mHorizontalFOV <= 0.0f ||
			!std::isfinite(camera.mClipPlaneNear) || camera.mClipPlaneNear <= 0.0f)
		{
			continue;
		}

		// Assimp uses an aspect of 1 when glTF omits it while converting the vertical FOV.
		const float aspect = std::isfinite(camera.mAspect) && camera.mAspect > 0.0f ? camera.mAspect : 0.0f;
		const float fov_y = 2.0f * std::atan(std::tan(camera.mHorizontalFOV * 0.5f) / (aspect > 0.0f ? aspect : 1.0f));
		if (!std::isfinite(fov_y) || fov_y <= 0.0f)
		{
			continue;
		}

		aiVector3D position = camera.mPosition;
		aiVector3D forward = camera.mLookAt;
		aiVector3D up = camera.mUp;
		for (; node; node = node->mParent)
		{
			position = node->mTransformation * position;
			aiVector3D scale;
			aiVector3D translation;
			aiQuaternion rotation;
			node->mTransformation.Decompose(scale, rotation, translation);
			forward = rotation.Rotate(forward);
			up = rotation.Rotate(up);
		}

		output.perspective_cameras.push_back({
			{ position.x, position.y, position.z }, { forward.x, forward.y, forward.z }, { up.x, up.y, up.z },
			fov_y, aspect, camera.mClipPlaneNear, camera.mClipPlaneFar
		});
	}
}

nlohmann::json readGltfLightMetadata(const std::string& file_path, bool binary_gltf)
{
	std::ifstream file(std::filesystem::path(utility::translateStringToWString(file_path)), std::ios::binary | std::ios::ate);
	const std::streamoff file_size = file.tellg();
	file.seekg(0);
	if (!binary_gltf)
	{
		return nlohmann::json::parse(file, nullptr, false);
	}

	constexpr std::streamoff kJsonOffset = 20;
	constexpr uint32_t kJsonChunk = 0x4E4F534A;
	uint32_t chunk_size = 0;
	uint32_t chunk_type = 0;
	file.seekg(12);
	file.read(reinterpret_cast<char*>(&chunk_size), sizeof(chunk_size));
	file.read(reinterpret_cast<char*>(&chunk_type), sizeof(chunk_type));
	if (!file || chunk_type != kJsonChunk || chunk_size > file_size - kJsonOffset)
	{
		return {};
	}

	std::string json(chunk_size, '\0');
	if (!file.read(json.data(), chunk_size))
	{
		return {};
	}
	return nlohmann::json::parse(json, nullptr, false);
}

void collectDirectionalLights(const aiScene& scene, const std::string& file_path, bool binary_gltf, LoadedModelData& output)
{
	if (scene.mNumLights == 0)
	{
		return;
	}

	// Assimp preserves the glTF light array order but stores color multiplied by intensity in aiLight.
	const nlohmann::json document = readGltfLightMetadata(file_path, binary_gltf);
	const nlohmann::json::json_pointer lights_path("/extensions/KHR_lights_punctual/lights");
	if (!document.contains(lights_path))
	{
		return;
	}

	const nlohmann::json& lights = document[lights_path];
	if (!lights.is_array() || lights.size() != scene.mNumLights)
	{
		return;
	}

	for (uint32_t index = 0; index < scene.mNumLights; ++index)
	{
		const aiLight& light = *scene.mLights[index];
		const nlohmann::json& source = lights[index];
		const aiNode* node = scene.mRootNode->FindNode(light.mName);
		if (light.mType != aiLightSource_DIRECTIONAL || !node || !source.is_object())
		{
			continue;
		}

		const float intensity_lux = source.contains("intensity") && source["intensity"].is_number()
			? source["intensity"].get<float>() : 1.0f;
		if (!std::isfinite(intensity_lux) || intensity_lux < 0.0f)
		{
			continue;
		}

		math::Vector3 color(1.0f, 1.0f, 1.0f);
		if (source.contains("color"))
		{
			const nlohmann::json& rgb = source["color"];
			if (rgb.is_array() && rgb.size() == 3 && rgb[0].is_number() && rgb[1].is_number() && rgb[2].is_number())
			{
				color = { rgb[0].get<float>(), rgb[1].get<float>(), rgb[2].get<float>() };
			}
		}

		// Assimp mirrors the node transforms for left-handed import and leaves aiLight::mDirection unchanged.
		aiVector3D direction(light.mDirection.x, light.mDirection.y, -light.mDirection.z);
		for (; node; node = node->mParent)
		{
			aiVector3D scale;
			aiVector3D position;
			aiQuaternion rotation;
			node->mTransformation.Decompose(scale, rotation, position);
			direction = rotation.Rotate(direction);
		}
		const math::Vector3 direction_to_light(-direction.x, -direction.y, -direction.z);
		if (direction_to_light.lengthSq() > 0.0f)
		{
			output.directional_lights.push_back({ direction_to_light.normalize(), color, intensity_lux });
		}
	}
}

LoadedModelData loadModelFromAssimp(const std::string& file_path, bool use_node_transforms_by_default, bool defer_texture_decoding)
{
	Assimp::Importer importer;
	const bool binary_gltf = isBinaryGltf2(file_path);
	if (binary_gltf)
	{
		// Assimp probes glTF 1 before glTF 2 and throws on a valid version 2 binary header.
		for (size_t index = 0; index < importer.GetImporterCount(); ++index)
		{
			const aiImporterDesc* description = importer.GetImporterInfo(index);
			if (description && std::string_view(description->mName) == "glTF Importer")
			{
				Assimp::BaseImporter* legacy_importer = importer.GetImporter(index);
				if (importer.UnregisterLoader(legacy_importer) == AI_SUCCESS)
				{
					delete legacy_importer;
				}
				break;
			}
		}
	}
	importer.SetPropertyInteger(AI_CONFIG_PP_SBP_REMOVE, aiPrimitiveType_POINT | aiPrimitiveType_LINE);
	constexpr uint32_t flags = aiProcess_Triangulate | aiProcess_SortByPType | aiProcess_JoinIdenticalVertices |
		aiProcess_GenSmoothNormals | aiProcess_CalcTangentSpace | aiProcess_MakeLeftHanded | aiProcess_FlipWindingOrder |
		aiProcess_FlipUVs | aiProcess_TransformUVCoords;
	const aiScene* scene = importer.ReadFile(file_path, flags);
	if (!scene || !scene->mRootNode || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE))
	{
		LOG_WARNING("Assimp", "Could not import model '{}': {}.", file_path, importer.GetErrorString());
		return {};
	}

	LoadedModelData output;
	output.use_node_transforms_by_default = use_node_transforms_by_default;
	output.materials.reserve(scene->mNumMaterials);
	std::vector<MaterialBindings> bindings;
	bindings.reserve(scene->mNumMaterials);
	TextureIndices indices;
	const std::filesystem::path directory = std::filesystem::path(utility::translateStringToWString(file_path)).parent_path();
	for (uint32_t i = 0; i < scene->mNumMaterials; ++i)
	{
		bindings.push_back(loadMaterial(*scene, i, directory, indices, output, defer_texture_decoding));
	}

	output.primitives.reserve(scene->mNumMeshes);
	for (uint32_t i = 0; i < scene->mNumMeshes; ++i)
	{
		const aiMesh& mesh = *scene->mMeshes[i];
		const bool has_material = mesh.mMaterialIndex < bindings.size();
		LoadedMeshData mesh_data = loadMesh(mesh, has_material ? bindings[mesh.mMaterialIndex] : MaterialBindings{});
		if (!mesh_data.indices.empty())
		{
			const int32_t material = has_material ? static_cast<int32_t>(mesh.mMaterialIndex) : -1;
			output.primitives.push_back({ i, 0, material, std::move(mesh_data) });
		}
	}
	if (output.primitives.empty())
	{
		LOG_WARNING("Assimp", "Model '{}' has no triangle meshes.", file_path);
		return {};
	}

	collectMeshInstances(*scene->mRootNode, math::Matrix4x4::identity(), ModelNode::kNoParent, output);
	if (!use_node_transforms_by_default)
	{
		collectDirectionalLights(*scene, file_path, binary_gltf, output);
		collectPerspectiveCameras(*scene, output);
	}
	return output;
}

}  // namespace
#endif


LoadedModelData loadModel(const std::string& file_path, [[maybe_unused]] bool defer_texture_decoding)
{
	std::string extension = std::filesystem::path(utility::translateStringToWString(file_path)).extension().string();
	std::transform(extension.begin(), extension.end(), extension.begin(),
		[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
	const bool is_gltf = extension == ".gltf" || extension == ".glb";
#if BOREAL_USE_ASSIMP
	if (is_gltf || extension == ".obj" || extension == ".fbx")
	{
		return loadModelFromAssimp(file_path, !is_gltf, defer_texture_decoding);
	}
#else
	if (is_gltf)
	{
		return loadModelFromGltf(file_path);
	}
#endif
	LOG_WARNING("Assets", "Unsupported model format: '{}'.", file_path);
	return {};
}

}  // namespace asset
