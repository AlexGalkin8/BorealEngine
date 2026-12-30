#include <engine/scene/resourcemanager.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <semaphore>
#include <thread>
#include <utility>


namespace {

asset::LoadedModelData makeModel(bool truncated = false)
{
	asset::LoadedModelData model;
	model.materials.emplace_back().base_color_texture_index = 0;
	auto& texture = model.textures.emplace_back();
	texture.uri = "test-texel";
	texture.width = texture.height = 1;
	texture.component_count = 4;
	texture.pixel_data = { 17, 23, 41, 255 };
	if (truncated) texture.pixel_data.pop_back();
	return model;
}


bool prepare(core::JobManager& jobs, bool truncated)
{
	auto resources = scene::ResourceManager::create();
	resources->registerCookedModel("test-model", {}, makeModel(truncated));
	const auto cached = resources->scheduleAssetPreparation(jobs, [](const auto&) { return true; });
	if (!cached.accepted || cached.completion) return false;
	const auto ready = resources->scheduleAssetPreparation(jobs, [](const auto&) { return false; });
	if (!ready.accepted || !ready.completion) return false;
	ready.completion.wait();
	if (ready.completion.succeeded() == truncated) return false;
	const auto uploads = resources->takePendingModelUploads([](const auto&) { return false; });
	return truncated ? uploads.empty() : uploads.contains("test-model");
}


bool retryUpload()
{
	using namespace std::chrono_literals;
	auto resources = scene::ResourceManager::create();
	resources->registerCookedModel("retry", {}, makeModel());
	const auto miss = [](const auto&) { return false; };
	auto first = resources->takePendingModelUploads(miss);
	if (first.size() != 1 || resources->hasPendingModelUploads()) return false;
	auto& upload = first.at("retry");
	const auto model = upload.model;
	upload.mesh_lods.resize(1);
	upload.textures.front().srgb_mips.pixels = { 17, 23, 41, 255 };
	resources->retryModelUpload("retry", std::move(upload));
	if (!resources->hasPendingModelUploads()) return false;

	// An unrelated model remains available while the failed model waits for its retry.
	resources->registerCookedModel("other", {}, makeModel());
	auto next = resources->takePendingModelUploads(miss);
	if (next.size() != 1 || !next.contains("other") || !resources->hasPendingModelUploads()) return false;
	std::this_thread::sleep_for(1050ms);
	auto retry = resources->takePendingModelUploads(miss);
	if (retry.size() != 1 || !retry.contains("retry") || resources->hasPendingModelUploads()) return false;
	const auto& restored = retry.at("retry");
	return restored.model == model && restored.mesh_lods.size() == 1 && restored.textures.size() == 1 &&
		restored.textures.front().srgb_mips.pixels.size() == 4 && restored.textures.front().srgb_mips.pixels[1] == 23;
}


enum class Scenario { kConsume, kDropOwner, kRejectTexture, kRejectCompletion };

bool checkLifetime(Scenario scenario)
{
	using namespace std::chrono_literals;
	auto resources = scene::ResourceManager::create();
	resources->registerCookedModel("first", {}, makeModel());
	resources->registerCookedModel("second", {}, makeModel());

	// The cached mesh is a lifetime witness. Only the manager's model storage keeps it alive.
	auto cache = std::make_shared<scene::CpuAssetCache>();
	const auto witness = std::make_shared<asset::LoadedModelData>();
	cache->models["witness"] = witness;
	resources->setCpuAssetCache(cache);
	resources->getOrLoadModel("witness", "witness");
	cache.reset();

	std::binary_semaphore release{ 0 };
	auto jobs = core::JobManager::create(1);
	const auto blocker = jobs->schedule("Hold preparation", [&] { release.acquire(); });
	std::thread shutdown;
	const bool reject = scenario == Scenario::kRejectTexture || scenario == Scenario::kRejectCompletion;
	bool stopped = false;
	const auto batch = resources->scheduleAssetPreparation(*jobs, [&](const std::string& path)
	{
		if (reject && path == "second")
		{
			// The first texture is queued. Close admission before the next texture or the completion job.
			shutdown = std::thread([&] { jobs->shutdown(); });
			const auto deadline = std::chrono::steady_clock::now() + 5s;
			while (std::chrono::steady_clock::now() < deadline)
			{
				if (!jobs->schedule("Probe admission", [] {}))
				{
					stopped = true;
					break;
				}
				std::this_thread::sleep_for(1ms);
			}
			return scenario == Scenario::kRejectCompletion;
		}
		return path == "witness";
	});

	bool revisited = false;
	const auto revisit = [&](const auto&) { revisited = true; return false; };
	const auto duplicate = resources->scheduleAssetPreparation(*jobs, revisit);
	const auto early = resources->takePendingModelUploads(revisit);
	bool valid = blocker && reject == stopped && batch.accepted != reject && duplicate.accepted == batch.accepted &&
		static_cast<bool>(batch.completion) == batch.accepted && early.empty() && !revisited;
	if (scenario != Scenario::kConsume) resources.reset();
	valid &= witness.use_count() > 1;

	release.release();
	if (shutdown.joinable()) shutdown.join();
	if (batch.completion) batch.completion.wait();
	if (resources)
	{
		const auto uploads = resources->takePendingModelUploads([](const auto& path) { return path == "witness"; });
		valid &= uploads.size() == 2 && uploads.contains("first") && uploads.contains("second");
		resources.reset();
	}
	jobs->shutdown();
	return valid && witness.use_count() == 1 && batch.completion.succeeded() == !reject && duplicate.completion.succeeded() == !reject;
}

}  // namespace


int main()
{
	const auto jobs = core::JobManager::create(1);
	if (!prepare(*jobs, true)) return 1;
	if (!prepare(*jobs, false)) return 2;
	jobs->shutdown();
	if (!checkLifetime(Scenario::kConsume)) return 3;
	if (!checkLifetime(Scenario::kDropOwner)) return 4;
	if (!checkLifetime(Scenario::kRejectTexture)) return 5;
	if (!checkLifetime(Scenario::kRejectCompletion)) return 6;
	if (!retryUpload()) return 7;
	std::puts("Asset preparation and lifetime checks passed");
}
