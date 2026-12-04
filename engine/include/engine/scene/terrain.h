#pragma once

#include <engine/math/vector.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>


namespace scene {

class Terrain
{
public:
	static constexpr uint32_t kFlatFileVersion = 1;
	static constexpr uint32_t kFileVersion = 2;
	static constexpr uint32_t kCoverageFileVersion = 3;
	static constexpr uint32_t kChunksPerAxis = 4;
	static constexpr uint32_t kLargeChunksPerAxis = 8;
	static constexpr uint32_t kCellsPerChunk = 64;
	static constexpr float kCellSize = 0.25f;
	static constexpr uint32_t kCellsPerAxis = kChunksPerAxis * kCellsPerChunk;
	static constexpr uint32_t kSamplesPerAxis = kCellsPerAxis + 1;
	static constexpr uint32_t kSampleCount = kSamplesPerAxis * kSamplesPerAxis;
	static constexpr float kSizeMeters = static_cast<float>(kCellsPerAxis) * kCellSize;
	static constexpr float kMinTrenchWidth = 0.5f;
	static constexpr float kMaxTrenchWidth = 16.0f;
	static constexpr float kMinTrenchDepth = 0.05f;
	static constexpr float kMaxTrenchDepth = 16.0f;
	static constexpr float kTrenchFloorFraction = 0.6f;
	static constexpr float kMinSculptRadius = 0.5f;
	static constexpr float kMaxSculptRadius = 24.0f;
	static constexpr float kMinSculptStrength = 0.05f;
	static constexpr float kMaxSculptStrength = 16.0f;
	static constexpr float kFlattenCoreFraction = 0.5f;

	enum class ESize { k64Meters, k128Meters };

	explicit Terrain(ESize size = ESize::k64Meters);

	static constexpr uint32_t chunksPerAxis(ESize size) { return size == ESize::k128Meters ? kLargeChunksPerAxis : kChunksPerAxis; }
	static constexpr uint32_t samplesPerAxis(ESize size) { return chunksPerAxis(size) * kCellsPerChunk + 1; }
	uint32_t getChunksPerAxis() const { return chunks_per_axis_; }
	uint32_t getCellsPerAxis() const { return chunks_per_axis_ * kCellsPerChunk; }
	uint32_t getSamplesPerAxis() const { return getCellsPerAxis() + 1; }
	float getSizeMeters() const { return static_cast<float>(getCellsPerAxis()) * kCellSize; }

	struct HeightSample
	{
		uint32_t index;
		float height;
	};

	struct ExposureSample
	{
		uint32_t index;
		uint8_t exposure;
	};

	static std::shared_ptr<const Terrain> createFromSamples(
		std::span<const HeightSample> samples, std::span<const ExposureSample> exposure = {}, ESize size = ESize::k64Meters);
	std::span<const float> getHeights() const { return heights_; }
	std::span<const uint8_t> getExposure() const { return exposure_; }
	// Heights are row-major with X increasing across columns and Z increasing across rows.
	std::shared_ptr<const Terrain> replaceHeights(std::span<const float> heights) const;

	// The 2D coordinates are world X and Z. A successful edit returns a new snapshot.
	std::shared_ptr<const Terrain> digTrench(const math::Vector2& start, const math::Vector2& end, float width, float depth) const;
	// Subtracts a radial bowl from the current terrain. Positive depth is the maximum cut at a center on the sample grid.
	std::shared_ptr<const Terrain> crater(const math::Vector2& center, float radius, float depth) const;
	std::shared_ptr<const Terrain> sculpt(std::span<const math::Vector2> points, float radius, float height_delta) const;
	std::shared_ptr<const Terrain> smooth(std::span<const math::Vector2> points, float radius, float strength) const;
	std::shared_ptr<const Terrain> flatten(std::span<const math::Vector2> points, float radius, float strength, float target_height) const;
	// Exposure 0 is full cover and 255 is bare soil.
	std::shared_ptr<const Terrain> paintCover(
		std::span<const math::Vector2> points, float radius, float strength, uint8_t target_exposure) const;
	std::optional<math::Vector3> raycast(const math::Vector3& origin, const math::Vector3& direction) const;
	std::optional<float> getSurfaceHeight(float x, float z) const;
	// Interpolates grass cover on the terrain triangles. Outside the terrain, cover is zero.
	float sampleCover(float x, float z) const;
	math::Vector3 getSampleNormal(uint32_t x, uint32_t z) const;
	uint64_t getChunkRevision(uint32_t chunk_x, uint32_t chunk_z) const;
	bool hasDeformations() const;

	// Samples at shared chunk edges use the same global grid coordinates.
	math::Vector3 getSamplePosition(uint32_t x, uint32_t z) const
	{
		const uint32_t samples = getSamplesPerAxis();
		ASSERT(x < samples && z < samples);
		const float half_size = getSizeMeters() * 0.5f;
		return { static_cast<float>(x) * kCellSize - half_size, heights_[z * samples + x], static_cast<float>(z) * kCellSize - half_size };
	}

private:
	template<typename SampleFunction>
	void visitBrushSamples(std::span<const math::Vector2> points, float radius, float core_fraction, SampleFunction sample) const;
	template<typename HeightFunction>
	std::shared_ptr<const Terrain> applyBrush(
		std::span<const math::Vector2> points, float radius, HeightFunction sample_height, float core_fraction = 0.0f,
		bool exposes_ground = false) const;
	void exposeGround(uint32_t index, float removed_depth);

private:
	uint32_t chunks_per_axis_;
	std::vector<float> heights_;
	std::vector<uint8_t> exposure_;
	std::vector<uint64_t> chunk_revisions_;
};

}  // namespace scene
