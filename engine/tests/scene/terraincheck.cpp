#include <engine/scene/terrain.h>
#include <engine/scene/terrainwalk.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>


namespace {

void require(bool condition, const char* test)
{
	if (!condition)
	{
		std::fprintf(stderr, "Terrain check failed: %s\n", test);
		std::exit(EXIT_FAILURE);
	}
}

bool approximatelyEqual(float a, float b)
{
	return std::abs(a - b) < 0.0001f;
}


std::vector<scene::Terrain::HeightSample> collectHeightSamples(std::span<const float> heights)
{
	std::vector<scene::Terrain::HeightSample> samples;
	for (size_t index = heights.size(); index != 0; --index)
	{
		if (heights[index - 1] != 0.0f)
		{
			samples.push_back({ static_cast<uint32_t>(index - 1), heights[index - 1] });
		}
	}
	return samples;
}


void checkSculpting(const scene::Terrain& flat)
{
	const std::array dab = { math::Vector2{ 0.0f, 4.0f } };
	const std::shared_ptr<const scene::Terrain> hill = flat.sculpt(dab, 2.0f, 3.0f);
	require(hill && hill->getSurfaceHeight(0.0f, 4.0f) == 3.0f, "a single Raise dab reaches the selected height delta at the seam");
	require(flat.getSurfaceHeight(0.0f, 4.0f) == 0.0f, "Raise leaves the previous terrain snapshot intact");
	require(hill->getSurfaceHeight(0.0f, 5.0f) > 0.0f && hill->getSurfaceHeight(0.0f, 5.0f) < 3.0f &&
		hill->getSurfaceHeight(0.0f, 6.0f) == 0.0f, "the hill falls off to zero at the brush radius");
	const std::optional<float> seam_left = hill->getSurfaceHeight(-0.125f, 4.0f);
	const std::optional<float> seam_right = hill->getSurfaceHeight(0.125f, 4.0f);
	require(seam_left && seam_right && *seam_left > 0.0f && approximatelyEqual(*seam_left, *seam_right),
		"the rendered hill is continuous and symmetric across the seam");
	const math::Vector3 normal = hill->getSampleNormal(128, 148);
	require(approximatelyEqual(normal.x, 0.0f) && normal.y > 0.0f && normal.z > 0.0f && approximatelyEqual(normal.length(), 1.0f),
		"the shared hill normal spans both chunks");
	for (uint32_t chunk_z = 0; chunk_z < scene::Terrain::kChunksPerAxis; ++chunk_z)
	{
		for (uint32_t chunk_x = 0; chunk_x < scene::Terrain::kChunksPerAxis; ++chunk_x)
		{
			const bool touched = chunk_z == 2 && (chunk_x == 1 || chunk_x == 2);
			require((hill->getChunkRevision(chunk_x, chunk_z) != 0) == touched, "Raise revises only the two chunks sharing the hill");
		}
	}

	const std::vector<scene::Terrain::HeightSample> samples = collectHeightSamples(hill->getHeights());
	const std::shared_ptr<const scene::Terrain> restored_hill = scene::Terrain::createFromSamples(samples);
	require(restored_hill && std::ranges::equal(hill->getHeights(), restored_hill->getHeights()) &&
		restored_hill->getSampleNormal(128, 148) == normal, "positive saved samples restore the exact hill and shared normal");
	const std::shared_ptr<const scene::Terrain> lowered = restored_hill->sculpt(dab, 2.0f, -4.0f);
	require(lowered && lowered->getSurfaceHeight(0.0f, 4.0f) == -1.0f && restored_hill->getSurfaceHeight(0.0f, 4.0f) == 3.0f,
		"Lower subtracts from the edited height and preserves the previous hill");

	const std::array line = { math::Vector2{ -1.0f, 4.0f }, math::Vector2{ 1.0f, 4.0f } };
	const std::array subdivided_line = { line.front(), dab.front(), dab.front(), line.back() };
	const std::shared_ptr<const scene::Terrain> stroke = flat.sculpt(line, 2.0f, 3.0f);
	const std::shared_ptr<const scene::Terrain> subdivided = flat.sculpt(subdivided_line, 2.0f, 3.0f);
	require(stroke && stroke->getSurfaceHeight(0.0f, 4.0f) == 3.0f, "the space between pointer samples is filled by the stroke");
	require(subdivided && std::ranges::equal(stroke->getHeights(), subdivided->getHeights()),
		"subdividing or repeating pointer samples keeps the same stroke strength");
}


void checkSmoothing(const scene::Terrain& flat)
{
	using Terrain = scene::Terrain;
	const std::array dab = { math::Vector2{ 0.0f, 4.0f } };
	require(!flat.smooth(dab, 2.0f, 1.0f), "Smooth leaves a flat terrain exactly unchanged");

	constexpr float kMapMinimum = -Terrain::kSizeMeters * 0.5f;
	const std::array corner_dab = { math::Vector2{ kMapMinimum, kMapMinimum } };
	std::vector<Terrain::HeightSample> samples;
	for (uint32_t z = 0; z < 5; ++z)
	{
		for (uint32_t x = 0; x < 5; ++x)
		{
			samples.push_back({ z * Terrain::kSamplesPerAxis + x, 3.1f });
		}
	}
	const std::shared_ptr<const Terrain> constant = Terrain::createFromSamples(samples);
	require(constant && !constant->smooth(corner_dab, 0.5f, 1.0f), "Smooth preserves an elevated plateau at the map boundary");

	constexpr uint32_t kSeamX = Terrain::kCellsPerAxis / 2;
	constexpr uint32_t kCenterZ = kSeamX + 16;
	constexpr uint32_t kPatchExtent = 12;
	samples.clear();
	for (uint32_t z = kCenterZ - kPatchExtent; z <= kCenterZ + kPatchExtent; ++z)
	{
		for (uint32_t x = kSeamX - kPatchExtent; x <= kSeamX + kPatchExtent; ++x)
		{
			samples.push_back({ z * Terrain::kSamplesPerAxis + x, x < kSeamX ? -2.0f : 2.0f });
		}
	}
	const std::shared_ptr<const Terrain> step = Terrain::createFromSamples(samples);
	require(step && !step->smooth(dab, 2.0f, 0.0f), "zero smoothing strength creates no edit");
	const std::shared_ptr<const Terrain> smoothed = step->smooth(dab, 2.0f, 1.0f);
	require(smoothed && smoothed->getSurfaceHeight(0.0f, 4.0f) == 0.75f,
		"Smooth averages a step through the shared edge using the original heights");
	const std::optional<float> left = smoothed->getSurfaceHeight(-Terrain::kCellSize, 4.0f);
	require(left && *left > -2.0f && *left < 0.0f && step->getSurfaceHeight(-Terrain::kCellSize, 4.0f) == -2.0f,
		"Smooth raises the low side and preserves the previous snapshot");
	require(step->getSurfaceHeight(0.0f, 4.0f) == 2.0f && smoothed->getSurfaceHeight(0.0f, 6.0f) == 2.0f,
		"Smooth keeps the old seam height and the height at the stroke boundary in their respective snapshots");
	require(std::ranges::all_of(smoothed->getHeights(), [](float height) { return height >= -2.0f && height <= 2.0f; }),
		"smoothing stays within the range of the input samples");
	const std::shared_ptr<const Terrain> partial = step->smooth(dab, 2.0f, 0.5f);
	require(partial && partial->getSurfaceHeight(0.0f, 4.0f) == 1.375f, "half strength blends half of the smoothing delta");

	for (uint32_t z = 0; z < Terrain::kChunksPerAxis; ++z)
	{
		for (uint32_t x = 0; x < Terrain::kChunksPerAxis; ++x)
		{
			const bool touched = z == 2 && (x == 1 || x == 2);
			require((smoothed->getChunkRevision(x, z) != step->getChunkRevision(x, z)) == touched,
				"Smooth revises only the chunks sharing the edited seam");
		}
	}
	const std::shared_ptr<const Terrain> restored = Terrain::createFromSamples(collectHeightSamples(smoothed->getHeights()));
	require(restored && std::ranges::equal(smoothed->getHeights(), restored->getHeights()) &&
		restored->getSampleNormal(kSeamX, kCenterZ) == smoothed->getSampleNormal(kSeamX, kCenterZ),
		"saved heights restore the exact smoothed seam and normal");
}


void checkFlattening(const scene::Terrain& flat)
{
	using Terrain = scene::Terrain;
	const std::array left_dab = { math::Vector2{ -1.0f, 4.0f } };
	const std::array right_dab = { math::Vector2{ 1.0f, 4.0f } };
	const std::array seam_dab = { math::Vector2{ 0.0f, 4.0f } };
	const std::shared_ptr<const Terrain> raised = flat.sculpt(left_dab, 2.0f, 3.0f);
	require(raised != nullptr, "the Flatten fixture has raised ground");
	const std::shared_ptr<const Terrain> uneven = raised->sculpt(right_dab, 2.0f, -2.0f);
	require(uneven && !uneven->flatten(seam_dab, 2.0f, 0.0f, -1.5f), "zero Flatten strength creates no edit");
	require(!flat.flatten(seam_dab, 2.0f, 1.0f, 0.0f), "Flatten leaves terrain already at the target height unchanged");
	require(!uneven->flatten(seam_dab, 2.0f, 1.0f, std::numeric_limits<float>::infinity()), "Flatten rejects a non-finite target");

	const std::shared_ptr<const Terrain> platform = uneven->flatten(seam_dab, 2.0f, 1.0f, -1.5f);
	require(platform != nullptr, "Flatten creates a platform through the seam");
	for (float x : { -1.0f, -0.125f, 0.0f, 0.125f, 1.0f })
	{
		require(platform->getSurfaceHeight(x, 4.0f) == -1.5f, "both chunks reach the exact target throughout the center of the brush");
	}
	require(uneven->getSurfaceHeight(-1.0f, 4.0f) == 3.0f && uneven->getSurfaceHeight(1.0f, 4.0f) == -2.0f,
		"Flatten preserves the previous snapshot on both sides of the seam");
	require(platform->getSurfaceHeight(-1.5f, 4.0f) == 0.515625f && platform->getSurfaceHeight(1.5f, 4.0f) == -1.59375f,
		"the middle of the falloff blends halfway to the target");
	require(platform->getSurfaceHeight(-2.0f, 4.0f) == 1.5f && platform->getSurfaceHeight(2.0f, 4.0f) == -1.0f,
		"Flatten preserves the original heights at the outer radius");
	const std::shared_ptr<const Terrain> partial = uneven->flatten(seam_dab, 2.0f, 0.5f, 2.0f);
	require(partial && partial->getSurfaceHeight(0.0f, 4.0f) == 1.25f, "half strength blends half the distance to a positive target");

	for (uint32_t z = 0; z < Terrain::kChunksPerAxis; ++z)
	{
		for (uint32_t x = 0; x < Terrain::kChunksPerAxis; ++x)
		{
			const bool touched = z == 2 && (x == 1 || x == 2);
			require((platform->getChunkRevision(x, z) != uneven->getChunkRevision(x, z)) == touched,
				"Flatten revises only the two chunks sharing the platform");
		}
	}

	constexpr uint32_t kSeamX = Terrain::kCellsPerAxis / 2;
	constexpr uint32_t kCenterZ = kSeamX + 16;
	const std::shared_ptr<const Terrain> restored = Terrain::createFromSamples(collectHeightSamples(platform->getHeights()));
	require(restored && std::ranges::equal(platform->getHeights(), restored->getHeights()) &&
		restored->getSampleNormal(kSeamX, kCenterZ) == math::Vector3(0.0f, 1.0f, 0.0f),
		"saved heights restore the exact platform and its upward normal at the seam");

	const std::array line = { left_dab.front(), right_dab.front() };
	const std::array subdivided_line = { line.front(), seam_dab.front(), seam_dab.front(), line.back() };
	const std::shared_ptr<const Terrain> stroke = uneven->flatten(line, 2.0f, 0.5f, 2.0f);
	const std::shared_ptr<const Terrain> subdivided = uneven->flatten(subdivided_line, 2.0f, 0.5f, 2.0f);
	require(stroke && subdivided && std::ranges::equal(stroke->getHeights(), subdivided->getHeights()),
		"repeated pointer samples keep the same Flatten stroke strength");
}


void checkLargeTerrain(const scene::Terrain& flat)
{
	using Terrain = scene::Terrain;
	constexpr Terrain::ESize kSize = Terrain::ESize::k128Meters;
	constexpr uint32_t kSide = Terrain::samplesPerAxis(kSize);
	constexpr uint32_t kCenter = (kSide / 2) * (kSide + 1);
	const Terrain large(kSize);
	require(large.getChunksPerAxis() == 8 && large.getSizeMeters() == 128.0f && large.getHeights().size() == kSide * kSide,
		"large terrain uses a 513-sample grid at the same cell size");
	require(!flat.getSurfaceHeight(64.0f, 0.0f) && large.getSurfaceHeight(64.0f, 0.0f) == 0.0f &&
		!large.getSurfaceHeight(64.01f, 0.0f), "queries use the active terrain bounds");

	const Terrain::ExposureSample center_mask[] = { { Terrain::kSampleCount / 2, 173 } };
	const std::shared_ptr<const Terrain> small_mask = Terrain::createFromSamples({}, center_mask);
	require(small_mask != nullptr, "small cover snapshot is valid");
	std::vector<float> heights(kSide * kSide);
	heights.back() = 2.0f;
	const std::shared_ptr<const Terrain> expanded = small_mask->replaceHeights(heights);
	require(expanded && expanded->getChunksPerAxis() == 8 && expanded->getExposure()[kCenter] == 173 &&
		expanded->getSurfaceHeight(64.0f, 64.0f) == 2.0f, "larger import preserves centered cover and reaches the new edge");
	const std::shared_ptr<const Terrain> cropped = expanded->replaceHeights(flat.getHeights());
	require(cropped && cropped->getChunksPerAxis() == 4 && cropped->getExposure()[Terrain::kSampleCount / 2] == 173,
		"smaller import crops cover to the same world coordinates");

	const math::Vector2 path[] = { { -56.0f, 48.0f }, { 56.0f, 48.0f } };
	const std::shared_ptr<const Terrain> painted = expanded->paintCover(path, 2.0f, 1.0f, 255);
	require(painted && painted->getExposure()[448 * kSide + 64] == 255 &&
		painted->getExposure()[448 * kSide + 448] == 255, "paint crosses multiple seams outside the original map");
	const uint64_t far_revision = painted->getChunkRevision(7, 7);
	const std::shared_ptr<const Terrain> crater = painted->crater({ 48.0f, 48.0f }, 5.0f, 1.25f);
	require(crater && crater->getChunkRevision(7, 7) != far_revision &&
		crater->getChunkRevision(0, 0) == painted->getChunkRevision(0, 0), "outer-corner craters only revise nearby chunks");
	const std::optional<math::Vector3> hit = crater->raycast({ 48.0f, 10.0f, 48.0f }, { 0.0f, -1.0f, 0.0f });
	require(hit && hit->y == -1.25f, "the raycast reaches a crater outside the original bounds");
	scene::TerrainWalkState walker = scene::placeTerrainWalker(*crater, { 43.75f, 0.0f, 43.75f });
	for (int frame = 0; frame < 68; ++frame)
	{
		scene::moveTerrainWalker(*crater, walker, { 0.0625f, 0.0625f }, 1.0f / 60.0f);
	}
	require(walker.feet == math::Vector3(48.0f, -1.25f, 48.0f), "walking reaches the outer crater across the seam");
}


void checkReplaceHeights(const scene::Terrain& flat)
{
	using Terrain = scene::Terrain;
	constexpr uint32_t kSeam = Terrain::kCellsPerAxis / 2;
	constexpr uint32_t kCorner = kSeam * Terrain::kSamplesPerAxis + kSeam;
	const Terrain::ExposureSample exposure[] = { { kCorner, 173 } };
	const std::shared_ptr<const Terrain> painted = Terrain::createFromSamples({}, exposure);
	require(painted != nullptr, "existing cover data is valid");
	std::vector<float> heights(Terrain::kSampleCount);
	require(!painted->replaceHeights(std::span(heights).first(7)) && !painted->replaceHeights(heights), "rejects wrong size and unchanged data");
	heights[kCorner] = std::numeric_limits<float>::infinity();
	require(!painted->replaceHeights(heights), "rejects non-finite imported heights");
	heights[kCorner] = 2.0f;
	heights[kCorner + 1] = -0.125f;
	const std::shared_ptr<const Terrain> imported = painted->replaceHeights(heights);
	require(imported && imported->getSurfaceHeight(0.0f, 0.0f) == 2.0f &&
		imported->getSurfaceHeight(Terrain::kCellSize, 0.0f) == -0.125f && painted->getSurfaceHeight(0.0f, 0.0f) == 0.0f,
		"imported heights use the shared grid and preserve the previous snapshot");
	require(std::ranges::equal(painted->getExposure(), imported->getExposure()), "import preserves the painted cover");
	require(imported->getChunkRevision(1, 1) != painted->getChunkRevision(1, 1) &&
		imported->getChunkRevision(2, 2) != painted->getChunkRevision(2, 2) &&
		imported->getChunkRevision(0, 0) == painted->getChunkRevision(0, 0), "height import revises dependent chunks");
	const std::shared_ptr<const Terrain> flattened = imported->replaceHeights(flat.getHeights());
	require(flattened && std::ranges::equal(flattened->getHeights(), flat.getHeights()) &&
		flattened->getExposure()[kCorner] == 173, "import can restore flat height under paint");
}


void checkPaintCover(const scene::Terrain& flat)
{
	using Terrain = scene::Terrain;
	const math::Vector2 path[] = { { -4.0f, 3.5f }, { 4.0f, 3.5f } };
	const math::Vector2 subdivided[] = { path[0], { 0.0f, 3.5f }, { 0.0f, 3.5f }, path[1] };
	constexpr uint32_t kSeam = Terrain::kCellsPerAxis / 2;
	constexpr uint32_t kCenter = kSeam * Terrain::kSamplesPerAxis + kSeam;
	constexpr uint32_t kTrail = kCenter + 14 * Terrain::kSamplesPerAxis;
	constexpr uint32_t kEdge = kCenter + 8 * Terrain::kSamplesPerAxis;
	require(!flat.paintCover(path, 2.0f, 0.0f, 255) && !flat.paintCover(path, 2.0f, 1.0f, 0), "no-op strokes return no edit");

	const std::shared_ptr<const Terrain> trail = flat.paintCover(path, 2.0f, 1.0f, 255);
	const std::shared_ptr<const Terrain> sampled_trail = flat.paintCover(subdivided, 2.0f, 1.0f, 255);
	require(trail && sampled_trail && std::ranges::equal(trail->getExposure(), sampled_trail->getExposure()),
		"input sampling density does not change a paint stroke");
	require(std::ranges::equal(trail->getHeights(), flat.getHeights()) && flat.getExposure()[kTrail] == 0,
		"painting preserves the original mask and the heightfield");
	require(trail->getExposure()[kTrail - 1] == 255 && trail->getExposure()[kTrail + 1] == 255 &&
		trail->getExposure()[kEdge] == 128 && trail->getExposure()[kCenter] == 0, "the trail crosses the seam with a feathered edge");
	for (uint32_t z = 0; z < Terrain::kChunksPerAxis; ++z)
	{
		for (uint32_t x = 0; x < Terrain::kChunksPerAxis; ++x)
		{
			const bool touched = z == 2 && (x == 1 || x == 2);
			require((trail->getChunkRevision(x, z) != flat.getChunkRevision(x, z)) == touched, "only owners of painted samples become dirty");
		}
	}
	const std::shared_ptr<const Terrain> restored_grass = trail->paintCover(path, 2.0f, 1.0f, 0);
	require(restored_grass && restored_grass->getExposure()[kTrail] == 0, "grass mode restores the cover");
	const std::shared_ptr<const Terrain> half_strength = trail->paintCover(path, 2.0f, 0.5f, 0);
	require(half_strength && half_strength->getExposure()[kTrail] == 128, "grass paint blends toward the target at the specified strength");
	const std::shared_ptr<const Terrain> crater = trail->crater({ 0.0f, 0.0f }, 5.0f, 1.25f);
	require(crater && crater->getExposure()[kCenter] == 255 && crater->getExposure()[kTrail + 16] == 255,
		"digging opens soil and preserves painted trail beyond its radius");
}


void checkCrater(const scene::Terrain& flat)
{
	using Terrain = scene::Terrain;
	constexpr float kRadius = 4.0f;
	constexpr float kDepth = 2.0f;
	constexpr float kFrameTime = 1.0f / 60.0f;
	const math::Vector2 center{ 0.0f, 0.0f };
	require(!flat.crater(center, 0.0f, kDepth) && !flat.crater(center, kRadius, -kDepth) &&
		!flat.crater(center, kRadius, std::numeric_limits<float>::infinity()), "a crater rejects invalid dimensions");
	require(!flat.crater({ Terrain::kSizeMeters, 0.0f }, kRadius, kDepth), "a crater rejects a center outside the terrain");

	const std::shared_ptr<const Terrain> bowl = flat.crater(center, kRadius, kDepth);
	require(bowl && bowl->getSurfaceHeight(0.0f, 0.0f) == -kDepth && flat.getSurfaceHeight(0.0f, 0.0f) == 0.0f,
		"a crater reaches full depth at the shared corner and preserves the previous snapshot");
	for (float sign : { -1.0f, 1.0f })
	{
		const float halfway = sign * kRadius * 0.5f;
		const float rim = sign * kRadius;
		require(bowl->getSurfaceHeight(halfway, 0.0f) == -kDepth * 0.5f && bowl->getSurfaceHeight(0.0f, halfway) == -kDepth * 0.5f,
			"the slopes agree on both axes across the chunk seams");
		require(bowl->getSurfaceHeight(rim, 0.0f) == 0.0f && bowl->getSurfaceHeight(0.0f, rim) == 0.0f,
			"the crater rim joins the original surface");
	}
	for (uint32_t z = 0; z < Terrain::kChunksPerAxis; ++z)
	{
		for (uint32_t x = 0; x < Terrain::kChunksPerAxis; ++x)
		{
			const bool touched = (x == 1 || x == 2) && (z == 1 || z == 2);
			require((bowl->getChunkRevision(x, z) != flat.getChunkRevision(x, z)) == touched,
				"a crater at a corner revises only the four adjacent chunks");
		}
	}

	constexpr uint32_t kSeam = Terrain::kCellsPerAxis / 2;
	constexpr uint32_t kCenterIndex = kSeam * Terrain::kSamplesPerAxis + kSeam;
	constexpr uint32_t kRimIndex = kCenterIndex + static_cast<uint32_t>(kRadius / Terrain::kCellSize);
	require(flat.getExposure()[kCenterIndex] == 0 && bowl->getExposure()[kCenterIndex] == 255 && bowl->getExposure()[kRimIndex] == 0,
		"the crater removes the cover at the shared corner and preserves it at the rim");
	const std::shared_ptr<const Terrain> shallow = flat.crater(center, kRadius, 0.15f);
	require(shallow && shallow->getExposure()[kCenterIndex] > 0 && shallow->getExposure()[kCenterIndex] < 255,
		"a shallow cut only removes some cover");
	const std::shared_ptr<const Terrain> repeated = shallow->crater(center, kRadius, 0.15f);
	require(repeated && repeated->getExposure()[kCenterIndex] == 255, "repeated cuts accumulate exposure");
	const std::shared_ptr<const Terrain> trench = flat.digTrench({ -4.0f, 0.0f }, { 4.0f, 0.0f }, 2.0f, 1.0f);
	require(trench && trench->getExposure()[kCenterIndex - 1] == 255 && trench->getExposure()[kCenterIndex + 1] == 255,
		"trench exposure continues across the chunk boundary");

	constexpr uint32_t kSlopeSample = kSeam + static_cast<uint32_t>(kRadius * 0.5f / Terrain::kCellSize);
	const math::Vector3 normal = bowl->getSampleNormal(kSeam, kSlopeSample);
	require(approximatelyEqual(normal.x, 0.0f) && normal.y > 0.0f && normal.z < 0.0f && approximatelyEqual(normal.length(), 1.0f),
		"the crater wall has a shared inward-facing seam normal");
	std::vector<Terrain::ExposureSample> exposure;
	for (uint32_t index = 0; index < Terrain::kSampleCount; ++index)
	{
		if (bowl->getExposure()[index] != 0)
		{
			exposure.push_back({ index, bowl->getExposure()[index] });
		}
	}
	const std::shared_ptr<const Terrain> restored = Terrain::createFromSamples(collectHeightSamples(bowl->getHeights()), exposure);
	require(restored && std::ranges::equal(bowl->getHeights(), restored->getHeights()) && restored->getSampleNormal(kSeam, kSlopeSample) == normal,
		"saved samples restore the exact crater heights and seam normal");
	require(std::ranges::equal(bowl->getExposure(), restored->getExposure()), "saved samples restore the exact crater exposure");

	scene::TerrainWalkState falling = scene::placeTerrainWalker(flat, { 0.0f, 10.0f, 0.0f });
	scene::moveTerrainWalker(*bowl, falling, {}, kFrameTime);
	require(falling.feet.y < 0.0f && falling.feet.y > -kDepth && falling.vertical_speed < 0.0f,
		"the walking solver starts falling on the first update after support is lowered");
	for (int frame = 0; frame < 60; ++frame)
	{
		scene::moveTerrainWalker(*bowl, falling, {}, kFrameTime);
	}
	require(falling.feet.y == -kDepth && falling.vertical_speed == 0.0f, "the walker lands on the edited floor at the shared corner");

	scene::TerrainWalkState walker = scene::placeTerrainWalker(flat, { -3.25f, 10.0f, -3.25f });
	for (int frame = 0; frame < 104; ++frame)
	{
		scene::moveTerrainWalker(*bowl, walker, { 0.0625f, 0.0625f }, kFrameTime);
		const std::optional<math::Vector3> hit = restored->raycast({ walker.feet.x, 10.0f, walker.feet.z }, { 0.0f, -1.0f, 0.0f });
		require(hit && approximatelyEqual(walker.feet.y, hit->y), "walking support follows the restored visible triangles through the crater");
	}
	require(walker.feet == math::Vector3(3.25f, 0.0f, 3.25f), "the walker crosses both seams and reaches the opposite rim");
}


void checkTerrainWalking(const scene::Terrain& terrain)
{
	constexpr float kFrameTime = 1.0f / 60.0f;
	scene::TerrainWalkState walker = scene::placeTerrainWalker(terrain, { -3.0f, 8.0f, 6.5f });
	require(walker.feet.y == 0.0f, "spawn on the trench rim has flat support");
	bool fell_into_trench = false;
	for (int frame = 0; frame < 60; ++frame)
	{
		scene::moveTerrainWalker(terrain, walker, { 0.0f, -0.05f }, kFrameTime);
		const float surface = *terrain.getSurfaceHeight(walker.feet.x, walker.feet.z);
		require(walker.feet.y >= surface, "descending feet remain above the rendered surface");
		fell_into_trench |= walker.vertical_speed < 0.0f && walker.feet.y > surface;
	}
	require(fell_into_trench && approximatelyEqual(walker.feet.y, -2.0f), "a steep descent falls and lands on the saved floor");
	require(walker.vertical_speed == 0.0f, "landing clears the fall speed");

	for (int frame = 0; frame < 60; ++frame)
	{
		scene::moveTerrainWalker(terrain, walker, { 0.1f, 0.0f }, kFrameTime);
		require(approximatelyEqual(walker.feet.y, -2.0f), "the walker keeps its floor height across the seam");
	}
	require(approximatelyEqual(walker.feet.x, 3.0f), "the walker reaches the opposite chunk");

	scene::moveTerrainWalker(terrain, walker, { 0.0f, 10.0f }, 0.1f);
	require(walker.feet.z < 5.75f && walker.feet.y < -1.5f, "a large displacement cannot cross a steep uphill wall");

	const scene::TerrainWalkState slope = scene::placeTerrainWalker(terrain, { -3.0f, 8.0f, 5.64f });
	const std::optional<math::Vector3> hit = terrain.raycast({ -3.0f, 8.0f, 5.64f }, { 0.0f, -1.0f, 0.0f });
	require(hit && approximatelyEqual(hit->y, slope.feet.y), "foot support agrees with raycast on the rendered slope");

	const float half_extent = scene::Terrain::kSizeMeters * 0.5f;
	scene::TerrainWalkState corner = scene::placeTerrainWalker(terrain, { 100.0f, 20.0f, -100.0f });
	scene::moveTerrainWalker(terrain, corner, { 100.0f, -100.0f }, kFrameTime);
	require(corner.feet == math::Vector3(half_extent, 0.0f, -half_extent), "spawn and movement clamp to the supported terrain bounds");
}

}  // namespace


int main()
{
	const scene::Terrain flat;
	const std::shared_ptr<const scene::Terrain> trench = flat.digTrench({ -8.0f, 4.0f }, { 8.0f, 4.0f }, 4.0f, 2.0f);
	require(trench && trench->hasDeformations(), "a cross-chunk trench is created");
	require(!flat.hasDeformations(), "the previous terrain snapshot is unchanged");

	for (uint32_t chunk_z = 0; chunk_z < scene::Terrain::kChunksPerAxis; ++chunk_z)
	{
		for (uint32_t chunk_x = 0; chunk_x < scene::Terrain::kChunksPerAxis; ++chunk_x)
		{
			const bool touched = chunk_z == 2 && (chunk_x == 1 || chunk_x == 2);
			require((trench->getChunkRevision(chunk_x, chunk_z) != 0) == touched, "only the affected chunks receive new revisions");
		}
	}

	for (float x : { -0.125f, 0.0f, 0.125f })
	{
		require(trench->getSurfaceHeight(x, 4.0f) == -2.0f, "the trench floor crosses the shared edge");
		require(trench->getSurfaceHeight(x, 6.0f) == 0.0f, "the outer contour returns to the original surface");
		const std::optional<math::Vector3> hit = trench->raycast({ x, 10.0f, 4.0f }, { 0.0f, -1.0f, 0.0f });
		require(hit && hit->y == -2.0f, "vertical picks hit the same floor at and beside the shared edge");
	}

	const std::optional<math::Vector3> oblique = trench->raycast({ -12.0f, 4.0f, 4.0f }, { 1.0f, -1.0f, 0.0f });
	require(oblique && approximatelyEqual(oblique->x, -6.0f) && approximatelyEqual(oblique->y, -2.0f), "oblique picks find the nearest rendered triangle");
	require(!trench->raycast({ 34.0f, 10.0f, 4.0f }, { 0.0f, -1.0f, 0.0f }), "picks outside the grid miss");
	require(trench->raycast({ 32.0f, 10.0f, 32.0f }, { 0.0f, -1.0f, 0.0f }).has_value(), "the outer corner is included");

	const std::shared_ptr<const scene::Terrain> border_normal = flat.digTrench({ -10.0f, 4.0f }, { -0.5f, 4.0f }, 0.75f, 2.0f);
	require(border_normal && border_normal->getSurfaceHeight(0.0f, 4.0f) == 0.0f, "the second trench stops before the shared edge");
	require(border_normal->getChunkRevision(2, 2) != 0, "an unchanged edge height can still require a new normal in both chunks");
	const math::Vector3 normal = border_normal->getSampleNormal(128, 144);
	require(normal.x < 0.0f && normal.y > 0.0f && approximatelyEqual(normal.length(), 1.0f), "the shared slope normal uses samples from both chunks");

	require(!flat.digTrench({ 0.0f, 0.0f }, { 0.0f, 0.0f }, 4.0f, 2.0f), "a zero-length line does not create an edit");
	require(!flat.digTrench({ 0.0f, 0.0f }, { 1.0f, 0.0f }, 0.0f, 2.0f), "invalid dimensions do not create an edit");

	const std::span<const float> heights = trench->getHeights();
	const std::vector<scene::Terrain::HeightSample> samples = collectHeightSamples(heights);
	const std::shared_ptr<const scene::Terrain> restored = scene::Terrain::createFromSamples(samples);
	require(restored && std::ranges::equal(heights, restored->getHeights()), "restored heights exactly match the edited grid");
	require(restored->getSampleNormal(128, 150) == trench->getSampleNormal(128, 150), "a restored seam has the original normal");
	require(restored->getChunkRevision(1, 2) != trench->getChunkRevision(1, 2), "loading allocates a fresh revision for changed chunks");
	require(restored->getChunkRevision(0, 0) == 0, "an unaffected flat chunk keeps its reusable revision");

	using HeightSample = scene::Terrain::HeightSample;
	const std::array duplicate_samples = { HeightSample{ 0, -1.0f }, HeightSample{ 0, -2.0f } };
	const std::array outside_grid = { HeightSample{ static_cast<uint32_t>(heights.size()), -1.0f } };
	const std::array non_finite = { HeightSample{ 0, std::numeric_limits<float>::infinity() } };
	const std::array zero_sample = { HeightSample{ 0, 0.0f } };
	require(!scene::Terrain::createFromSamples(duplicate_samples), "duplicate sample indices are rejected");
	require(!scene::Terrain::createFromSamples(outside_grid), "out-of-bounds sample indices are rejected");
	require(!scene::Terrain::createFromSamples(non_finite), "non-finite sample heights are rejected");
	require(!scene::Terrain::createFromSamples(zero_sample), "zero heights are omitted from sparse terrain");
	checkSculpting(flat);
	checkSmoothing(flat);
	checkFlattening(flat);
	checkReplaceHeights(flat);
	checkLargeTerrain(flat);
	checkPaintCover(flat);
	checkCrater(flat);
	checkTerrainWalking(*restored);
	return EXIT_SUCCESS;
}
