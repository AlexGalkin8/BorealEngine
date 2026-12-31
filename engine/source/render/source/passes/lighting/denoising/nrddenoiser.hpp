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
struct SoftwareGiLights;
enum class ESoftwareGiDenoiser : uint32_t;

struct NrdTuning;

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
	enum class History { kReset, kContinue, kResponsive };

	static std::unique_ptr<NrdDenoiser> createForPixelGi(IRenderDevice& device, ESoftwareGiDenoiser denoiser);
	static std::unique_ptr<NrdDenoiser> createForSoftwareSpecular(IRenderDevice& device);
	static std::unique_ptr<NrdDenoiser> createForXeGtao(IRenderDevice& device);
	static std::unique_ptr<NrdDenoiser> createForSky(IRenderDevice& device);
	void releaseTextures(uint64_t last_use);
	bool configure(const NrdTuning& tuning);
	bool resize(uint32_t width, uint32_t height, float far_plane, uint64_t previous_fence);
	ITexture* execute(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
		IBuffer& radiance, ITexture& surface, uint32_t sample_count, History history,
		const SoftwareGiLights& previous, const SoftwareGiLights& current, bool specular_anti_aliasing = false);
	ITexture* execute(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
		const ITexture& radiance, bool use_history);
	const ITexture* noisyInput() const;
	~NrdDenoiser();

private:
	struct Impl;
	enum class EInput { kPixelGi, kSoftwareSpecular, kXeGtao, kSky };
	static std::unique_ptr<NrdDenoiser> create(IRenderDevice& device, ESoftwareGiDenoiser denoiser, EInput input);
	explicit NrdDenoiser(std::unique_ptr<Impl> impl);

	std::unique_ptr<Impl> impl_;
};

}  // namespace render
