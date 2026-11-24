#pragma once

#include "renderer.h"

#include <engine/core/asset/gltfloader.h>
#include <engine/math/matrix.h>
#include <engine/render/interface/texture.h>
#include <engine/render/interface/buffer.h>

#include <string>
#include <unordered_map>
#include <vector>

namespace scene {
class Scene;
class Camera;
class StaticMeshActor;
struct MeshHandle;
struct MeshSlot;
}  // namespace scene

namespace render {
class IPipelineState;
class ICommandList;
class IBuffer;
class ITexture;
}  // namespace render


namespace render {

class DeferredRenderer final : public IRenderer
{
public:
	static std::unique_ptr<DeferredRenderer> create(IRenderDevice& render_device, const RenderSettings& render_settings);

	void render(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target) override;
	void resize(uint32_t width, uint32_t height) override;

	~DeferredRenderer() override;

private:
	struct CameraObjectConstants
	{
		math::Matrix4x4 world;
		math::Matrix4x4 view_projection;
	};

	struct MaterialConstants
	{
		float base_color_factor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		float normal_scale = 0.0f;
		float roughness_factor = 1.0f;
		float metallic_factor = 1.0f;
		uint32_t has_metallic_roughness_texture = 0;
	};

	struct RenderMesh
	{
		IBuffer* vertex_buffer = nullptr;
		IBuffer* index_buffer = nullptr;
		ITexture* base_color_texture = nullptr;
		ITexture* normal_texture = nullptr;
		ITexture* metallic_roughness_texture = nullptr;
		MaterialConstants material;
		uint32_t vertex_stride = 0;
		uint32_t index_count = 0;
	};

	struct StaticMeshDraw
	{
		const RenderMesh& mesh;
		math::Matrix4x4 world;
	};

	struct PrimitiveCacheEntry
	{
		uint32_t mesh_index = 0;
		uint32_t primitive_index = 0;
		int32_t material_index = -1;
		asset::LoadedMeshData mesh_data;
	};

	struct EnvironmentTextures
	{
		ITexture* radiance = nullptr;
		ITexture* diffuse_irradiance = nullptr;
		ITexture* specular_radiance = nullptr;
	};

	struct MaterialTextures
	{
		ITexture* base_color = nullptr;
		ITexture* linear = nullptr;
	};

private:
	DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings);

	void initTextures();
	void initResizableTextures(uint32_t width, uint32_t height);
	void initPipelineStates();

	using StaticMeshBucket = std::vector<StaticMeshDraw>;
	void depthPrepass(const StaticMeshBucket& bucket, ITexture& depth_texture, const math::Matrix4x4& view_projection);
	void gBufferPass(const StaticMeshBucket& bucket, ITexture& depth_texture, const math::Matrix4x4& view_projection);
	bool directionalShadowPass(const StaticMeshBucket& bucket, const scene::Scene& scene, const scene::Camera& camera, ITexture& depth_texture);
	void ambientOcclusionPass(const scene::Camera& camera, ITexture& depth_texture);
	void deferredLightingPass(const scene::Scene& scene, const scene::Camera& camera, ITexture& depth_texture,
		const EnvironmentTextures& environment, bool has_shadow);
	void skyPass(const scene::Camera& camera, ITexture& depth_texture, ITexture& environment_texture);
	void postprocessPass(ITexture& output_target);

	void drawStaticMeshes(ICommandList& command_list, const StaticMeshBucket& bucket, const math::Matrix4x4& view_projection, bool bind_material, const ITexture& target) const;
	StaticMeshBucket buildStaticMeshBucket(const scene::Scene& scene);
	const RenderMesh* getOrCreateRenderMesh(const scene::MeshHandle& mesh);
	EnvironmentTextures getOrCreateEnvironmentTextures(const std::string& path);

private:
	IPipelineState* depth_prepass_pipeline_state_ = nullptr;
	IPipelineState* gbuffer_pipeline_state_ = nullptr;
	IPipelineState* shadow_resolve_pipeline_state_ = nullptr;
	IPipelineState* ambient_occlusion_pipeline_state_ = nullptr;
	IPipelineState* deferred_lighting_pipeline_state_ = nullptr;
	IPipelineState* sky_pipeline_state_ = nullptr;
	IPipelineState* postprocess_pipeline_state_ = nullptr;

	ITexture* depth_texture_ = nullptr;
	ITexture* gbuffer_base_color_ = nullptr;
	ITexture* gbuffer_normal_ = nullptr;
	ITexture* gbuffer_material_ = nullptr;
	ITexture* shadow_map_ = nullptr;
	ITexture* shadow_visibility_ = nullptr;
	ITexture* ambient_occlusion_ = nullptr;
	ITexture* scene_lighting_hdr_ = nullptr;
	ITexture* default_white_texture_ = nullptr;
	ITexture* default_black_cube_ = nullptr;
	ITexture* specular_brdf_lut_ = nullptr;

	std::unordered_map<std::string, EnvironmentTextures> environment_textures_;
	std::unordered_map<std::string, RenderMesh> render_meshes_;
	std::unordered_map<std::string, std::vector<PrimitiveCacheEntry>> file_primitives_cache_;
	std::unordered_map<std::string, std::vector<asset::LoadedMaterialData>> file_materials_cache_;
	std::unordered_map<std::string, std::vector<MaterialTextures>> file_textures_cache_;
};

}  // namespace render
