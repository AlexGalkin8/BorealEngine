#pragma once

#include <cstdint>
#include <memory>


namespace scene { class Camera; }

namespace render {

class IBuffer;
class ICommandList;
class IRenderDevice;
class ITexture;
struct SoftwareGiReceivers;
enum class ESoftwareGiDenoiser : uint32_t;

struct NrdGuides
{
	const ITexture& depth;
	const ITexture& normal;
	const ITexture& material;  // Geometric normals for the sky signal.
	const ITexture& motion;
};

class NrdDenoiser final
{
public:
	static std::unique_ptr<NrdDenoiser> create(IRenderDevice& device, ESoftwareGiDenoiser denoiser);
	static std::unique_ptr<NrdDenoiser> createForPixelGi(IRenderDevice& device, ESoftwareGiDenoiser denoiser);
	static std::unique_ptr<NrdDenoiser> createForSoftwareSpecular(IRenderDevice& device);
	static std::unique_ptr<NrdDenoiser> createForXeGtao(IRenderDevice& device);
	static std::unique_ptr<NrdDenoiser> createForSky(IRenderDevice& device);
	bool resize(uint32_t width, uint32_t height, uint64_t previous_fence);
	ITexture* execute(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
		IBuffer& radiance, ITexture& surface, uint32_t sample_count, bool use_history, bool specular_anti_aliasing = false);
	ITexture* execute(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
		const ITexture& radiance, uint32_t gather_divisor, bool use_history);
	~NrdDenoiser();

private:
	struct Impl;
	enum class EInput { kDiffuseLighting, kPixelGi, kSoftwareSpecular, kXeGtao, kSky };
	static std::unique_ptr<NrdDenoiser> create(IRenderDevice& device, ESoftwareGiDenoiser denoiser, EInput input);
	explicit NrdDenoiser(std::unique_ptr<Impl> impl);

	std::unique_ptr<Impl> impl_;
};

}  // namespace render
