#include <engine/scene/terrain.h>

#include <engine/core/utility/profiler.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <vector>


namespace scene {
namespace {

constexpr double kNoHit = std::numeric_limits<double>::infinity();
constexpr uint32_t kMaxChunkCount = Terrain::kLargeChunksPerAxis * Terrain::kLargeChunksPerAxis;

std::atomic<uint64_t> revision_serial{1};

using DirtyChunks = std::array<bool, kMaxChunkCount>;


bool isInsideTerrain(float x, float z, float half_extent)
{
	return x >= -half_extent && x <= half_extent && z >= -half_extent && z <= half_extent;
}


constexpr double worldToSample(double coordinate, float half_extent)
{
	return (coordinate + half_extent) / Terrain::kCellSize;
}


template<typename T>
std::optional<float> sampleSurface(const Terrain& terrain, const std::vector<T>& samples, float x, float z)
{
	const float half_extent = terrain.getSizeMeters() * 0.5f;
	if (!isInsideTerrain(x, z, half_extent))
	{
		return std::nullopt;
	}
	const int cells = static_cast<int>(terrain.getCellsPerAxis());
	const uint32_t stride = terrain.getSamplesPerAxis();
	const double sample_x = worldToSample(x, half_extent);
	const double sample_z = worldToSample(z, half_extent);
	const int cell_x = std::min(static_cast<int>(sample_x), cells - 1);
	const int cell_z = std::min(static_cast<int>(sample_z), cells - 1);
	const float u = static_cast<float>(sample_x - cell_x);
	const float v = static_cast<float>(sample_z - cell_z);
	const size_t index = static_cast<size_t>(cell_z) * stride + cell_x;
	const float sample_10 = static_cast<float>(samples[index + 1]);
	const float sample_01 = static_cast<float>(samples[index + stride]);
	// Each cell is split along the edge between its +X and +Z corners.
	if (u + v <= 1.0f)
	{
		return (1.0f - u - v) * static_cast<float>(samples[index]) + u * sample_10 + v * sample_01;
	}
	return (u + v - 1.0f) * static_cast<float>(samples[index + stride + 1]) + (1.0f - v) * sample_10 + (1.0f - u) * sample_01;
}


struct SampleBounds
{
	uint32_t min_x;
	uint32_t min_z;
	uint32_t max_x;
	uint32_t max_z;
};


SampleBounds getStrokeBounds(const Terrain& terrain, const math::Vector2& start, const math::Vector2& end, float radius)
{
	const float half_extent = terrain.getSizeMeters() * 0.5f;
	const uint32_t cells = terrain.getCellsPerAxis();
	return {
		static_cast<uint32_t>(std::max(0.0, std::ceil(worldToSample(std::min(start.x, end.x) - radius, half_extent)))),
		static_cast<uint32_t>(std::max(0.0, std::ceil(worldToSample(std::min(start.y, end.y) - radius, half_extent)))),
		static_cast<uint32_t>(std::min<double>(cells, std::floor(worldToSample(std::max(start.x, end.x) + radius, half_extent)))),
		static_cast<uint32_t>(std::min<double>(cells, std::floor(worldToSample(std::max(start.y, end.y) + radius, half_extent))))
	};
}


void markSampleOwners(const Terrain& terrain, DirtyChunks& dirty, uint32_t x, uint32_t z)
{
	const uint32_t chunks = terrain.getChunksPerAxis();
	const uint32_t first_chunk_x = (x == 0 ? 0 : x - 1) / Terrain::kCellsPerChunk;
	const uint32_t first_chunk_z = (z == 0 ? 0 : z - 1) / Terrain::kCellsPerChunk;
	const uint32_t last_chunk_x = std::min(x / Terrain::kCellsPerChunk, chunks - 1);
	const uint32_t last_chunk_z = std::min(z / Terrain::kCellsPerChunk, chunks - 1);
	for (uint32_t chunk_z = first_chunk_z; chunk_z <= last_chunk_z; ++chunk_z)
	{
		for (uint32_t chunk_x = first_chunk_x; chunk_x <= last_chunk_x; ++chunk_x)
		{
			dirty[chunk_z * chunks + chunk_x] = true;
		}
	}
}


void markHeightDependencies(const Terrain& terrain, DirtyChunks& dirty, uint32_t x, uint32_t z)
{
	const uint32_t cells = terrain.getCellsPerAxis();
	markSampleOwners(terrain, dirty, x, z);
	// Central differences use neighboring samples, including those across chunk edges.
	markSampleOwners(terrain, dirty, x == 0 ? x : x - 1, z);
	markSampleOwners(terrain, dirty, std::min(x + 1, cells), z);
	markSampleOwners(terrain, dirty, x, z == 0 ? z : z - 1);
	markSampleOwners(terrain, dirty, x, std::min(z + 1, cells));
}


void assignChunkRevisions(std::span<uint64_t> revisions, const DirtyChunks& dirty)
{
	const uint64_t revision = revision_serial.fetch_add(1, std::memory_order_relaxed);
	for (size_t chunk = 0; chunk < revisions.size(); ++chunk)
	{
		if (dirty[chunk])
		{
			revisions[chunk] = revision;
		}
	}
}


struct GridRay
{
	double x;
	double y;
	double z;
	double dx;
	double dy;
	double dz;
};


bool clipSampleAxis(double origin, double direction, int cells, double& first, double& last)
{
	if (direction == 0.0)
	{
		return origin >= 0.0 && origin <= cells;
	}
	const double a = -origin / direction;
	const double b = (cells - origin) / direction;
	first = std::max(first, std::min(a, b));
	last = std::min(last, std::max(a, b));
	return first <= last;
}


double intersectCellTriangle(const GridRay& ray, int x, int z, int sign, double height, double height_x, double height_z,
	double first, double last)
{
	const double x_at_first = (std::fma(ray.dx, first, ray.x) - x) * sign;
	const double z_at_first = (std::fma(ray.dz, first, ray.z) - z) * sign;
	const double slope_x = height_x - height;
	const double slope_z = height_z - height;
	const double distance = height + slope_x * x_at_first + slope_z * z_at_first - std::fma(ray.dy, first, ray.y);
	const double rate = ray.dy - (slope_x * ray.dx + slope_z * ray.dz) * sign;
	if (rate == 0.0 && distance != 0.0)
	{
		return kNoHit;
	}
	const double elapsed = rate == 0.0 ? 0.0 : distance / rate;
	const double candidate = first + elapsed;
	constexpr double kTolerance = 1.0e-9;
	if (candidate < first - kTolerance || candidate > last + kTolerance)
	{
		return kNoHit;
	}
	const double hit_x = x_at_first + ray.dx * elapsed * sign;
	const double hit_z = z_at_first + ray.dz * elapsed * sign;
	if (hit_x < -kTolerance || hit_z < -kTolerance || hit_x + hit_z > 1.0 + kTolerance)
	{
		return kNoHit;
	}
	return std::clamp(candidate, first, last);
}

}  // namespace


Terrain::Terrain(ESize size)
	: chunks_per_axis_(chunksPerAxis(size))
	, heights_(getSamplesPerAxis() * getSamplesPerAxis())
	, exposure_(heights_.size())
	, chunk_revisions_(chunks_per_axis_ * chunks_per_axis_)
{}


std::shared_ptr<const Terrain> Terrain::createFromSamples(
	std::span<const HeightSample> samples, std::span<const ExposureSample> exposure, ESize size)
{
	const uint32_t side = samplesPerAxis(size);
	const uint32_t count = side * side;
	if (samples.size() > count || exposure.size() > count)
	{
		return nullptr;
	}
	std::shared_ptr<Terrain> terrain = std::make_shared<Terrain>(size);
	DirtyChunks dirty{};
	for (const HeightSample& sample : samples)
	{
		if (sample.index >= count || !std::isfinite(sample.height) || sample.height == 0.0f || terrain->heights_[sample.index] != 0.0f)
		{
			return nullptr;
		}
		terrain->heights_[sample.index] = sample.height;
		markHeightDependencies(*terrain, dirty, sample.index % side, sample.index / side);
	}
	for (const ExposureSample& sample : exposure)
	{
		if (sample.index >= count || sample.exposure == 0 || terrain->exposure_[sample.index] != 0)
		{
			return nullptr;
		}
		terrain->exposure_[sample.index] = sample.exposure;
		markSampleOwners(*terrain, dirty, sample.index % side, sample.index / side);
	}
	assignChunkRevisions(terrain->chunk_revisions_, dirty);
	return terrain;
}


std::shared_ptr<const Terrain> Terrain::replaceHeights(std::span<const float> heights) const
{
	constexpr uint32_t kLargeSide = samplesPerAxis(ESize::k128Meters);
	if ((heights.size() != kSampleCount && heights.size() != kLargeSide * kLargeSide) ||
		!std::ranges::all_of(heights, [](float height) { return std::isfinite(height); }))
	{
		return nullptr;
	}

	if (heights.size() != heights_.size())
	{
		const ESize size = heights.size() == kSampleCount ? ESize::k64Meters : ESize::k128Meters;
		std::shared_ptr<Terrain> edited = std::make_shared<Terrain>(size);
		const uint32_t old_side = getSamplesPerAxis();
		const uint32_t new_side = edited->getSamplesPerAxis();
		const uint32_t overlap = std::min(old_side, new_side);
		const uint32_t old_offset = (old_side - overlap) / 2;
		const uint32_t new_offset = (new_side - overlap) / 2;
		// The terrain is centered on the world origin, so the shared samples keep their coverage.
		for (uint32_t row = 0; row < overlap; ++row)
		{
			std::copy_n(exposure_.data() + (row + old_offset) * old_side + old_offset, overlap,
				edited->exposure_.data() + (row + new_offset) * new_side + new_offset);
		}
		std::ranges::copy(heights, edited->heights_.begin());
		DirtyChunks dirty;
		dirty.fill(true);
		assignChunkRevisions(edited->chunk_revisions_, dirty);
		return edited;
	}

	const uint32_t stride = getSamplesPerAxis();
	DirtyChunks dirty{};
	for (uint32_t index = 0; index < heights.size(); ++index)
	{
		if (heights[index] != heights_[index])
		{
			markHeightDependencies(*this, dirty, index % stride, index / stride);
		}
	}
	if (!std::ranges::any_of(dirty, [](bool changed) { return changed; }))
	{
		return nullptr;
	}

	std::shared_ptr<Terrain> edited = std::make_shared<Terrain>(*this);
	std::ranges::copy(heights, edited->heights_.begin());
	assignChunkRevisions(edited->chunk_revisions_, dirty);
	return edited;
}


std::shared_ptr<const Terrain> Terrain::digTrench(const math::Vector2& start, const math::Vector2& end, float width, float depth) const
{
	const math::Vector2 segment = end - start;
	const float length_squared = segment.lengthSq();
	const float half_extent = getSizeMeters() * 0.5f;
	if (!isInsideTerrain(start.x, start.y, half_extent) || !isInsideTerrain(end.x, end.y, half_extent) || !(length_squared > 0.0f) ||
		!(width >= kMinTrenchWidth && width <= kMaxTrenchWidth && depth >= kMinTrenchDepth && depth <= kMaxTrenchDepth))
	{
		return nullptr;
	}

	const float radius = width * 0.5f;
	const float floor_radius = radius * kTrenchFloorFraction;
	const SampleBounds bounds = getStrokeBounds(*this, start, end, radius);
	const uint32_t stride = getSamplesPerAxis();

	std::shared_ptr<Terrain> edited;
	DirtyChunks dirty{};
	for (uint32_t z = bounds.min_z; z <= bounds.max_z; ++z)
	{
		for (uint32_t x = bounds.min_x; x <= bounds.max_x; ++x)
		{
			const math::Vector3 position = getSamplePosition(x, z);
			const math::Vector2 offset = math::Vector2(position.x, position.z) - start;
			const float along = std::clamp(offset.dot(segment) / length_squared, 0.0f, 1.0f);
			const float distance = (offset - segment * along).length();
			const float slope = std::clamp((radius - distance) / (radius - floor_radius), 0.0f, 1.0f);
			const float profile = slope * slope * (3.0f - 2.0f * slope);
			const float height = position.y - depth * profile;
			if (height == position.y)
			{
				continue;
			}

			if (!edited)
			{
				edited = std::make_shared<Terrain>(*this);
			}
			const uint32_t index = z * stride + x;
			edited->heights_[index] = height;
			edited->exposeGround(index, position.y - height);
			markHeightDependencies(*this, dirty, x, z);
		}
	}
	if (!edited)
	{
		return nullptr;
	}

	assignChunkRevisions(edited->chunk_revisions_, dirty);
	return edited;
}


std::shared_ptr<const Terrain> Terrain::crater(const math::Vector2& center, float radius, float depth) const
{
	if (!(depth >= kMinSculptStrength && depth <= kMaxSculptStrength))
	{
		return nullptr;
	}
	PROFILE_CPU("Terrain crater");
	return applyBrush(std::span<const math::Vector2>(&center, 1), radius,
		[this, depth](uint32_t index, float profile) { return heights_[index] - depth * profile; }, 0.0f, true);
}

void Terrain::exposeGround(uint32_t index, float removed_depth)
{
	constexpr float kCoverDepthMeters = 0.30f;
	const int removed = static_cast<int>(std::round(std::clamp(removed_depth / kCoverDepthMeters, 0.0f, 1.0f) * 255.0f));
	exposure_[index] = static_cast<uint8_t>(std::min(255, static_cast<int>(exposure_[index]) + removed));
}

template<typename SampleFunction>
void Terrain::visitBrushSamples(std::span<const math::Vector2> points, float radius, float core_fraction, SampleFunction sample) const
{
	const float half_extent = getSizeMeters() * 0.5f;
	if (points.empty() || !(radius >= kMinSculptRadius && radius <= kMaxSculptRadius) ||
		!std::ranges::all_of(points, [half_extent](const math::Vector2& point) { return isInsideTerrain(point.x, point.y, half_extent); }))
	{
		return;
	}

	const float radius_squared = radius * radius;
	const uint32_t stride = getSamplesPerAxis();
	const auto apply_sample = [&](uint32_t index, float distance_squared)
	{
		if (distance_squared >= radius_squared)
		{
			return;
		}
		const float remaining = 1.0f - std::sqrt(distance_squared) / radius;
		const float falloff = std::min(remaining / (1.0f - core_fraction), 1.0f);
		sample(index, falloff * falloff * (3.0f - 2.0f * falloff));
	};

	if (points.size() == 1)
	{
		const math::Vector2& center = points.front();
		const SampleBounds bounds = getStrokeBounds(*this, center, center, radius);
		for (uint32_t z = bounds.min_z; z <= bounds.max_z; ++z)
		{
			for (uint32_t x = bounds.min_x; x <= bounds.max_x; ++x)
			{
				const math::Vector3 position = getSamplePosition(x, z);
				const float distance_squared = (math::Vector2(position.x, position.z) - center).lengthSq();
				apply_sample(z * stride + x, distance_squared);
			}
		}
	}
	else
	{
		std::vector<float> nearest_distance_squared(heights_.size(), radius_squared);
		// Each sample uses the closest segment, so repeated or overlapping points preserve the requested strength.
		for (size_t index = 1; index < points.size(); ++index)
		{
			const math::Vector2& start = points[index - 1];
			const math::Vector2& end = points[index];
			const math::Vector2 segment = end - start;
			const float length_squared = segment.lengthSq();
			const SampleBounds bounds = getStrokeBounds(*this, start, end, radius);
			for (uint32_t z = bounds.min_z; z <= bounds.max_z; ++z)
			{
				for (uint32_t x = bounds.min_x; x <= bounds.max_x; ++x)
				{
					const math::Vector3 position = getSamplePosition(x, z);
					const math::Vector2 offset = math::Vector2(position.x, position.z) - start;
					const float along = length_squared > 0.0f ? std::clamp(offset.dot(segment) / length_squared, 0.0f, 1.0f) : 0.0f;
					const float distance_squared = (offset - segment * along).lengthSq();
					float& nearest = nearest_distance_squared[z * stride + x];
					nearest = std::min(nearest, distance_squared);
				}
			}
		}
		for (uint32_t index = 0; index < heights_.size(); ++index)
		{
			apply_sample(index, nearest_distance_squared[index]);
		}
	}
}


template<typename HeightFunction>
std::shared_ptr<const Terrain> Terrain::applyBrush(
	std::span<const math::Vector2> points, float radius, HeightFunction sample_height, float core_fraction, bool exposes_ground) const
{
	std::shared_ptr<Terrain> edited;
	DirtyChunks dirty{};
	const uint32_t stride = getSamplesPerAxis();
	visitBrushSamples(points, radius, core_fraction, [&](uint32_t index, float profile)
	{
		const float height = sample_height(index, profile);
		if (height == heights_[index])
		{
			return;
		}
		if (!edited)
		{
			edited = std::make_shared<Terrain>(*this);
		}
		edited->heights_[index] = height;
		if (exposes_ground)
		{
			edited->exposeGround(index, heights_[index] - height);
		}
		markHeightDependencies(*this, dirty, index % stride, index / stride);
	});
	if (edited)
	{
		assignChunkRevisions(edited->chunk_revisions_, dirty);
	}
	return edited;
}

std::shared_ptr<const Terrain> Terrain::paintCover(
	std::span<const math::Vector2> points, float radius, float strength, uint8_t target_exposure) const
{
	if (!(strength > 0.0f && strength <= 1.0f))
	{
		return nullptr;
	}

	std::shared_ptr<Terrain> edited;
	DirtyChunks dirty{};
	const uint32_t stride = getSamplesPerAxis();
	constexpr float kPaintCoreFraction = 0.5f;
	visitBrushSamples(points, radius, kPaintCoreFraction, [&](uint32_t index, float profile)
	{
		const float exposure = std::lerp(static_cast<float>(exposure_[index]), static_cast<float>(target_exposure), strength * profile);
		const uint8_t sample = static_cast<uint8_t>(std::round(exposure));
		if (sample == exposure_[index])
		{
			return;
		}
		if (!edited)
		{
			edited = std::make_shared<Terrain>(*this);
		}
		edited->exposure_[index] = sample;
		markSampleOwners(*this, dirty, index % stride, index / stride);
	});
	if (edited)
	{
		assignChunkRevisions(edited->chunk_revisions_, dirty);
	}
	return edited;
}


std::shared_ptr<const Terrain> Terrain::sculpt(std::span<const math::Vector2> points, float radius, float height_delta) const
{
	const float strength = std::abs(height_delta);
	if (!(strength >= kMinSculptStrength && strength <= kMaxSculptStrength))
	{
		return nullptr;
	}
	return applyBrush(points, radius, [this, height_delta](uint32_t index, float profile) { return heights_[index] + height_delta * profile; });
}


std::shared_ptr<const Terrain> Terrain::smooth(std::span<const math::Vector2> points, float radius, float strength) const
{
	if (!(strength > 0.0f && strength <= 1.0f))
	{
		return nullptr;
	}

	return applyBrush(points, radius, [this, strength](uint32_t index, float profile)
	{
		constexpr int kWeights[] = { 1, 4, 6, 4, 1 };
		constexpr int kKernelRadius = 2;
		constexpr double kWeightSum = 256.0;
		const uint32_t stride = getSamplesPerAxis();
		const int cells = static_cast<int>(getCellsPerAxis());
		const int x = static_cast<int>(index % stride);
		const int z = static_cast<int>(index / stride);
		double weighted_height = 0.0;
		// Read each neighborhood from the same terrain snapshot and replicate samples at the map border.
		for (int dz = -kKernelRadius; dz <= kKernelRadius; ++dz)
		{
			const int sample_z = std::clamp(z + dz, 0, cells);
			const int weight_z = kWeights[dz + kKernelRadius];
			for (int dx = -kKernelRadius; dx <= kKernelRadius; ++dx)
			{
				const int sample_x = std::clamp(x + dx, 0, cells);
				const double height = heights_[sample_z * stride + sample_x];
				weighted_height += height * weight_z * kWeights[dx + kKernelRadius];
			}
		}
		const double average = weighted_height / kWeightSum;
		const double blend = static_cast<double>(strength) * profile;
		return static_cast<float>(std::lerp(static_cast<double>(heights_[index]), average, blend));
	});
}


std::shared_ptr<const Terrain> Terrain::flatten(
	std::span<const math::Vector2> points, float radius, float strength, float target_height) const
{
	if (!(strength > 0.0f && strength <= 1.0f) || !std::isfinite(target_height))
	{
		return nullptr;
	}

	return applyBrush(points, radius, [this, strength, target_height](uint32_t index, float profile)
	{
		const double blend = static_cast<double>(strength) * profile;
		return static_cast<float>(std::lerp(static_cast<double>(heights_[index]), static_cast<double>(target_height), blend));
	}, kFlattenCoreFraction);
}


std::optional<math::Vector3> Terrain::raycast(const math::Vector3& origin, const math::Vector3& direction) const
{
	if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
		!std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z))
	{
		return std::nullopt;
	}
	const double scale = std::max({ std::abs(direction.x), std::abs(direction.y), std::abs(direction.z) });
	if (scale == 0.0)
	{
		return std::nullopt;
	}

	const float half_extent = getSizeMeters() * 0.5f;
	const int cells = static_cast<int>(getCellsPerAxis());
	const uint32_t stride = getSamplesPerAxis();
	const GridRay ray{ worldToSample(origin.x, half_extent), origin.y, worldToSample(origin.z, half_extent),
		direction.x / (scale * kCellSize), direction.y / scale, direction.z / (scale * kCellSize) };
	double first = 0.0;
	double last = kNoHit;
	if (!clipSampleAxis(ray.x, ray.dx, cells, first, last) || !clipSampleAxis(ray.z, ray.dz, cells, first, last))
	{
		return std::nullopt;
	}

	const int step_x = ray.dx > 0.0 ? 1 : -1;
	const int step_z = ray.dz > 0.0 ? 1 : -1;
	int x = static_cast<int>(std::clamp(std::fma(ray.dx, first, ray.x), 0.0, cells - 1.0));
	int z = static_cast<int>(std::clamp(std::fma(ray.dz, first, ray.z), 0.0, cells - 1.0));
	const auto boundary = [](int cell, int step, double origin_on_axis, double direction_on_axis)
	{
		return direction_on_axis == 0.0 ? kNoHit : (cell + (step > 0 ? 1 : 0) - origin_on_axis) / direction_on_axis;
	};
	double next_x = boundary(x, step_x, ray.x, ray.dx);
	double next_z = boundary(z, step_z, ray.z, ray.dz);

	// Traverse cells in ray order and test the same two triangles used by the render mesh.
	while (x >= 0 && x < cells && z >= 0 && z < cells)
	{
		const double cell_end = std::max(first, std::min({ next_x, next_z, last }));
		const size_t index = static_cast<size_t>(z) * stride + x;
		const float h00 = heights_[index];
		const float h10 = heights_[index + 1];
		const float h01 = heights_[index + stride];
		const float h11 = heights_[index + stride + 1];
		const double a = intersectCellTriangle(ray, x, z, 1, h00, h10, h01, first, cell_end);
		const double b = intersectCellTriangle(ray, x + 1, z + 1, -1, h11, h01, h10, first, cell_end);
		const double hit = std::min(a, b);
		if (std::isfinite(hit))
		{
			const float hit_x = static_cast<float>(std::clamp(std::fma(ray.dx, hit, ray.x), 0.0, 1.0 * cells) * kCellSize - half_extent);
			const float hit_z = static_cast<float>(std::clamp(std::fma(ray.dz, hit, ray.z), 0.0, 1.0 * cells) * kCellSize - half_extent);
			return math::Vector3(hit_x, static_cast<float>(std::fma(ray.dy, hit, ray.y)), hit_z);
		}
		if (cell_end == last)
		{
			break;
		}

		const bool cross_x = next_x <= next_z;
		const bool cross_z = next_z <= next_x;
		if (cross_x)
		{
			x += step_x;
			next_x = boundary(x, step_x, ray.x, ray.dx);
		}
		if (cross_z)
		{
			z += step_z;
			next_z = boundary(z, step_z, ray.z, ray.dz);
		}
		first = cell_end;
	}
	return std::nullopt;
}


std::optional<float> Terrain::getSurfaceHeight(float x, float z) const
{
	return sampleSurface(*this, heights_, x, z);
}


float Terrain::sampleCover(float x, float z) const
{
	constexpr float kBareSoil = 255.0f;
	const float exposure = sampleSurface(*this, exposure_, x, z).value_or(kBareSoil);
	return std::clamp(1.0f - exposure / kBareSoil, 0.0f, 1.0f);
}


math::Vector3 Terrain::getSampleNormal(uint32_t x, uint32_t z) const
{
	ASSERT(x < getSamplesPerAxis() && z < getSamplesPerAxis());
	const math::Vector3 left = getSamplePosition(x == 0 ? 0 : x - 1, z);
	const math::Vector3 right = getSamplePosition(std::min(x + 1, getCellsPerAxis()), z);
	const math::Vector3 back = getSamplePosition(x, z == 0 ? 0 : z - 1);
	const math::Vector3 front = getSamplePosition(x, std::min(z + 1, getCellsPerAxis()));
	return (front - back).cross(right - left).normalize();
}


uint64_t Terrain::getChunkRevision(uint32_t chunk_x, uint32_t chunk_z) const
{
	ASSERT(chunk_x < chunks_per_axis_ && chunk_z < chunks_per_axis_);
	return chunk_revisions_[chunk_z * chunks_per_axis_ + chunk_x];
}


bool Terrain::hasDeformations() const
{
	return std::any_of(chunk_revisions_.begin(), chunk_revisions_.end(), [](uint64_t revision) { return revision != 0; });
}

}  // namespace scene
