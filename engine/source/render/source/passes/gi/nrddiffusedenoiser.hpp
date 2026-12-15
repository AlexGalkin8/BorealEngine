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

struct NrdDiffuseGuides
{
	const ITexture& depth;
	const ITexture& normal;
	const ITexture& material;  // Geometric normals for the sky signal.
	const ITexture& motion;
};

class NrdDiffuseDenoiser final
{
public:
	static std::unique_ptr<NrdDiffuseDenoiser> create(IRenderDevice& device, ESoftwareGiDenoiser denoiser);
	static std::unique_ptr<NrdDiffuseDenoiser> createForXeGtao(IRenderDevice& device);
	static std::unique_ptr<NrdDiffuseDenoiser> createForSky(IRenderDevice& device);
	bool resize(uint32_t width, uint32_t height, uint64_t previous_fence);
	ITexture* execute(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
		IBuffer& radiance, ITexture& surface, uint32_t sample_count, bool use_history);
	ITexture* execute(ICommandList& commands, const scene::Camera& camera, const NrdDiffuseGuides& guides,
		const ITexture& radiance, uint32_t gather_divisor, bool use_history);
	~NrdDiffuseDenoiser();

private:
	struct Impl;
	enum class EInput { kDiffuseLighting, kXeGtao, kSky };
	static std::unique_ptr<NrdDiffuseDenoiser> create(IRenderDevice& device, ESoftwareGiDenoiser denoiser, EInput input);
	explicit NrdDiffuseDenoiser(std::unique_ptr<Impl> impl);

	std::unique_ptr<Impl> impl_;
};

}  // namespace render
