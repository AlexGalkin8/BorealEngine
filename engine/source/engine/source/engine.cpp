#include "engine.h"

#include "commandlinehandler.h"
#include "renderthread.hpp"
#ifndef BOREAL_DEPLOY
#include "debugmenu.h"
#include <engine/core/utility/debugstats.h>
#include <engine/viewporthost.h>
#include <engine/scene/fpscamera.h>
#include <engine/render/interface/gpuresourcemanager.h>
#endif
#ifdef BOREAL_PROFILING
#include "profiling/engineprofiler.hpp"
#include <engine/core/utility/profilerinterface.h>
#endif

#include <engine/core/utility/assert.h>
#include <engine/core/utility/buildinfo.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>

#include <engine/platform/window.h>
#include <engine/platform/input.h>
#include <engine/scene/scene.h>
#include <engine/scene/camera.h>
#include <engine/scene/sceneloader.h>
#include <engine/scene/resourcemanager.h>
#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/swapchain.h>
#ifndef BOREAL_DEPLOY
#include <engine/render/imguibackend.h>
#endif
#include <engine/render/renderer.h>
#include <engine/scene/common.h>

#include <algorithm>
#include <chrono>
#ifdef BOREAL_DEPLOY
#include <filesystem>
#else
#include <format>
#endif
#include <thread>
#include <utility>


static std::unique_ptr<scene::Scene> loadSceneData(const std::string& scene_name, const std::string& data_root, platform::IInput& input,
	const std::shared_ptr<const scene::CpuAssetCache>& cache = {})
{
	PROFILE_CPU("Import scene");
	const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
	std::unique_ptr<scene::Scene> scene = scene::SceneLoader::loadFromFile(scene_name, data_root, &input, cache);
	if (!scene)
	{
		LOG_ERROR("Scene", "Failed to load scene {}.", scene_name);
	}
	else
	{
		const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		LOG_INFO("Scene", "Imported scene '{}' in {:.2f} ms.", scene_name, milliseconds);
	}
	return scene;
}


std::unique_ptr<Engine> Engine::create()
{
	const engine::CommandLineHandler command_line = engine::CommandLineHandler::fromProcess();
	engine::CommandLineHandler::StartupOptions options;
	if (!command_line.handleCommandLine(options))
	{
		return nullptr;
	}

#ifdef BOREAL_DEPLOY
	return create(utility::translateWStringToString(options.settings_file_path));
#else
	engine::CommandLineHandler::launchStartupTools(options);
	return create(utility::translateWStringToString(options.settings_file_path), options.frame_capture);
#endif
}


#ifdef BOREAL_DEPLOY
std::unique_ptr<Engine> Engine::create(const std::string& settings_file_name)
#else
std::unique_ptr<Engine> Engine::create(const std::string& settings_file_name)
{
	return create(settings_file_name, {});
}


std::unique_ptr<Engine> Engine::create(const std::string& settings_file_name, engine::IViewportHost& viewport_host)
{
	return create(settings_file_name, {}, &viewport_host);
}


std::unique_ptr<Engine> Engine::create(const std::string& settings_file_name,
	const render::FrameCaptureSettings& frame_capture, engine::IViewportHost* viewport_host)
#endif
{
	core::logBuildInfo();
	std::unique_ptr<Engine> engine = std::unique_ptr<Engine>(new Engine());

#ifdef BOREAL_DEPLOY
	const std::filesystem::path project_root(utility::getExecutableDirectory());
	if (project_root.empty())
	{
		LOG_ERROR("Startup", "Failed to resolve the executable directory.");
		return nullptr;
	}
#else
	const auto project_root = std::filesystem::current_path();
#endif
	std::error_code error;
	auto settings_path = project_root / utility::translateStringToWString(settings_file_name);
	if (settings_file_name.empty())
	{
		settings_path = project_root / L"config/settings.json";
		const auto legacy = project_root / L"data/settings.json";
		if (!std::filesystem::exists(settings_path, error) && !error && std::filesystem::is_regular_file(legacy, error))
		{
			settings_path = legacy;
		}
	}
#ifdef BOREAL_DEPLOY
	if (!std::filesystem::is_regular_file(settings_path, error))
	{
		LOG_ERROR("Startup", "Settings file was not found: {}", utility::translateWStringToString(settings_path.wstring()));
		return nullptr;
	}
#endif
	engine->settings_ = engine::loadSettingsFromFile(utility::translateWStringToString(settings_path.wstring()));
	ASSERT_MSG_RETURN_NULL(engine->settings_ != nullptr, "Failed to load settings file: %s", settings_file_name.c_str());

#ifdef BOREAL_DEPLOY
	const std::filesystem::path data_path = project_root / utility::translateStringToWString(engine->settings_->engine_settings.data_root_path);
	engine->settings_->engine_settings.data_root_path = utility::translateWStringToString(data_path.wstring());
#endif

	const uint32_t worker_count = std::clamp(std::thread::hardware_concurrency(), 2u, 9u) - 1u;
	engine->job_manager_ = core::JobManager::create(worker_count);
	ASSERT_MSG_RETURN_NULL(engine->job_manager_, "Failed to create job manager");

	render::IRenderDevice::CreationDesc render_device_desc = {};
	render_device_desc.pipeline_jobs = engine->job_manager_.get();
	render_device_desc.enable_debug_validation_layer = false;
#ifndef BOREAL_DEPLOY
	render_device_desc.frame_capture = frame_capture;
	render_device_desc.project_shader_directory = std::filesystem::absolute(
		utility::translateStringToWString(engine->settings_->engine_settings.data_root_path)) / L"shaders";
#else
	render_device_desc.project_shader_directory = project_root / L"project-shaders";
#endif
#ifdef BOREAL_PROFILING
	render_device_desc.profiler = core::IProfiler::get();
#endif

	engine->render_device_ = render::IRenderDevice::create<render::ERenderAPI::kD3D12>(render_device_desc);
	ASSERT_MSG_RETURN_NULL(engine->render_device_ != nullptr, "Failed to create render device");
#ifdef BOREAL_PROFILING
	engine->profiler_ = engine::EngineProfiler::create(*engine->render_device_);
#endif

	platform::IWindow::Desc window_desc = {};
	window_desc.name = engine->settings_->engine_settings.window_name;
	window_desc.mode = platform::IWindow::EMode::kWindow;
	window_desc.width = engine->settings_->engine_settings.window_width;
	window_desc.height = engine->settings_->engine_settings.window_height;

	engine->window_ = platform::IWindow::create(window_desc);
	ASSERT_MSG_RETURN_NULL(engine->window_ != nullptr, "Failed to create window");
#ifndef BOREAL_DEPLOY
	if (viewport_host)
	{
		viewport_host->configureWindow(*engine->window_);
	}
#endif

	const auto input_file = utility::translateStringToWString(engine->settings_->engine_settings.input_config_name) + L".json";
	auto config_dir = settings_path.parent_path();
	if (!std::filesystem::is_regular_file(config_dir / input_file, error))
	{
		config_dir = project_root / L"config";
		if (!std::filesystem::is_regular_file(config_dir / input_file, error))
		{
			config_dir = utility::translateStringToWString(engine->settings_->engine_settings.data_root_path);
		}
	}
	engine->input_ = platform::IInput::create(utility::translateWStringToString(config_dir.wstring()),
		engine->settings_->engine_settings.input_config_name,
		engine->window_->getHandle());
	ASSERT_MSG_RETURN_NULL(engine->input_ != nullptr, "Failed to create input");

	engine->swap_chain_ = engine->render_device_->createSwapChain(*engine->window_);
	ASSERT_MSG_RETURN_NULL(engine->swap_chain_ != nullptr, "Failed to create swap chain");

	render::RenderSettings render_settings = engine->settings_->render_settings;
	render_settings.render_width = engine->swap_chain_->getWidth();
	render_settings.render_height = engine->swap_chain_->getHeight();
	engine->renderer_ = render::IRenderer::create<render::EShadingTechnique::kDeferred>(*engine->render_device_, render_settings);
	ASSERT_MSG_RETURN_NULL(engine->renderer_ != nullptr, "Failed to create renderer");

	engine->scene_names_ = scene::SceneLoader::listSceneNames(engine->settings_->engine_settings.data_root_path);

#ifndef BOREAL_DEPLOY
	if (!viewport_host)
	{
		engine->debug_menu_ = std::make_unique<engine::DebugMenu>(*engine->render_device_, engine->scene_names_, engine->active_scene_name_);
	}

	engine->imgui_backend_ = render::ImGuiBackend::create(*engine->render_device_, [&engine, &settings_path, viewport_host]()
	{
		if (viewport_host)
		{
			viewport_host->configureGui(engine->window_->getDpiScale());
		}
		else
		{
			engine->debug_menu_->configureGui(utility::translateWStringToString(settings_path.wstring()), *engine->renderer_);
		}
	});
	ASSERT_MSG_RETURN_NULL(engine->imgui_backend_ != nullptr, "Failed to initialize ImGui");
#endif
	const bool scene_loaded = engine->loadScene(engine->settings_->engine_settings.default_scene_name);
	ASSERT_MSG_RETURN_NULL(scene_loaded, "Failed to create default scene");
	engine->render_thread_ = std::make_unique<engine::RenderThread>();
	return engine;
}


void Engine::run(const GameUpdate& game_update, const GameOverlay& game_overlay, EOverlayTiming timing)
{
#ifdef BOREAL_PROFILING
	if (profiler_)
	{
		profiler_->prepareRun();
	}
#endif
	preparation_ = EPreparation::kNone;
	is_running_ = true;
	time_.reset();
#ifndef BOREAL_DEPLOY
	if (debug_menu_)
	{
		debug_menu_->discardPendingFrameTiming();
	}
#endif

	while (is_running_)
	{
		if (preparation_ == EPreparation::kNone && window_ && !window_->pumpEvents())
		{
			stop();
			break;
		}

		if (window_)
		{
			uint32_t new_width = 0;
			uint32_t new_height = 0;
			if (window_->consumeResize(new_width, new_height))
			{
				handleResize(new_width, new_height);
			}
		}

#ifndef BOREAL_DEPLOY
		if (!viewport_host_ && debug_menu_ && debug_menu_->shouldPauseOnFocusLost() && window_)
		{
			bool active = window_->isActive();
			if (!active && !isPaused())
			{
				pause();
			}
			else if (active && isPaused())
			{
				resume();
			}
		}
#endif

#ifdef BOREAL_PROFILING
		if (profiler_)
		{
			profiler_->applyRenderParameters(*renderer_);
		}
#endif
		frame(game_update, game_overlay, !game_overlay || timing == EOverlayTiming::kLatest);
	}
}


#ifndef BOREAL_DEPLOY
void Engine::run(engine::IViewportHost& viewport_host, const GameUpdate& game_update, const GameOverlay& game_overlay)
{
	viewport_host_ = &viewport_host;
	window_->setCloseCallback([this, &viewport_host]() { return viewport_host.confirmClose(*current_scene_, active_scene_name_); });
	resetViewportCamera();
	run(game_update, game_overlay);
	stopPlaySession();
	window_->setCloseCallback({});
	viewport_camera_.reset();
	viewport_host_ = nullptr;
}
#endif


Engine::ESceneChangeStatus Engine::requestSceneChange(std::string_view scene_name)
{
	if (scene_name.empty() || scene_name == "." || scene_name == ".." || scene_name.back() == '.' || scene_name.back() == ' ' ||
		scene_name.find_first_of("/\\:<>\"|?*") != std::string_view::npos ||
		std::ranges::any_of(scene_name, [](unsigned char character) { return character < ' '; }))
	{
		LOG_ERROR("Scene", "Invalid scene name '{}'.", scene_name);
		return ESceneChangeStatus::kInvalidName;
	}

	scene_change_result_.scene_name = scene_name;
	scene_change_result_.status = ESceneChangeStatus::kPending;
	level_reset_requested_ = false;
	return ESceneChangeStatus::kPending;
}


Engine::ESceneChangeStatus Engine::requestLevelReset()
{
	const ESceneChangeStatus status = requestSceneChange(getActiveSceneName());
	if (status == ESceneChangeStatus::kPending)
	{
		level_reset_requested_ = true;
	}
	return status;
}


std::string_view Engine::getActiveSceneName() const
{
#ifndef BOREAL_DEPLOY
	if (play_scene_)
	{
		return play_scene_name_;
	}
#endif
	return active_scene_name_;
}


scene::Scene& Engine::getGameScene()
{
#ifndef BOREAL_DEPLOY
	if (play_scene_)
	{
		return *play_scene_;
	}
#endif
	return *current_scene_;
}


bool Engine::getGamePointerPosition(float& x, float& y) const
{
	if (!input_->getMousePosition(x, y))
	{
		return false;
	}
#ifndef BOREAL_DEPLOY
	if (viewport_host_)
	{
		float origin_x = 0.0f;
		float origin_y = 0.0f;
		viewport_host_->getGameViewportOrigin(origin_x, origin_y);
		x -= origin_x;
		y -= origin_y;
	}
#endif
	return true;
}


render::IRenderDevice& Engine::getRenderDevice() const
{
	if (render_thread_) render_thread_->wait();
	return *render_device_;
}


Engine::~Engine()
{
	render_thread_.reset();
	job_manager_.reset();
	if (render_device_)
	{
		render_device_->waitGpuIdle();
	}
}


Engine::Engine()
	: is_running_(false)
{
}


bool Engine::loadScene(const std::string& scene_name)
{
	std::unique_ptr<scene::Scene> next_scene = loadSceneData(scene_name, settings_->engine_settings.data_root_path, *input_);
	if (!next_scene)
	{
		return false;
	}
	activateScene(scene_name, std::move(next_scene));
	return true;
}


void Engine::activateScene(const std::string& scene_name, std::unique_ptr<scene::Scene> next_scene)
{
	const render::RenderSettings& settings = renderer_->getRenderSettings();
	next_scene->getCamera().setAspect(static_cast<float>(settings.render_width) / static_cast<float>(settings.render_height));
	render::RenderPassSettings passes = settings.passes;
	passes.postprocess.exposure.ev = next_scene->getExposureEv();
#ifndef BOREAL_DEPLOY
	if (play_scene_)
	{
		next_scene->getCamera().setAspect(viewport_camera_->getAspect());
		play_scene_ = std::move(next_scene);
		play_scene_name_ = scene_name;
		play_scene_is_editor_clone_ = false;
	}
	else
#endif
	{
		current_scene_ = std::move(next_scene);
		active_scene_name_ = scene_name;
#ifndef BOREAL_DEPLOY
		if (viewport_host_)
		{
			resetViewportCamera();
		}
#endif
	}
	renderer_->setPassSettings(passes);
	renderer_->invalidateMotionHistory();
	renderer_->invalidateExposureHistory();
}


void Engine::updateSceneChange()
{
	if (!level_reset_requested_ && scene_change_result_.status == ESceneChangeStatus::kPending &&
		scene_change_result_.scene_name == getActiveSceneName())
	{
		scene_change_result_.status = ESceneChangeStatus::kSucceeded;
	}

	if (scene_load_job_)
	{
		if (!scene_load_job_.isFinished())
		{
			return;
		}
		scene_load_job_ = {};
		if (!discard_scene_load_ && loaded_scene_ && scene_change_result_.status == ESceneChangeStatus::kPending &&
			loading_scene_name_ == scene_change_result_.scene_name)
		{
			auto preparation = loaded_scene_->getResourceManager().scheduleAssetPreparation(*job_manager_, [this](const std::string& path)
			{
				return renderer_->hasModelResources(path);
			});
			if (!preparation.accepted)
			{
				LOG_ERROR("Scene", "Could not schedule asset preparation for '{}'. Keeping the current scene.", loading_scene_name_);
				loaded_scene_.reset();
			}
			scene_preparation_job_ = std::move(preparation.completion);
		}
	}

	if (scene_preparation_job_)
	{
		if (!scene_preparation_job_.isFinished())
		{
			return;
		}
		if (!scene_preparation_job_.succeeded())
		{
			LOG_ERROR("Scene", "Asset preparation failed for '{}'. Keeping the current scene.", loading_scene_name_);
			loaded_scene_.reset();
		}
		scene_preparation_job_ = {};
	}

	if (!loading_scene_name_.empty())
	{
		if (!discard_scene_load_ && scene_change_result_.status == ESceneChangeStatus::kPending &&
			loading_scene_name_ == scene_change_result_.scene_name)
		{
			if (loaded_scene_)
			{
				if (scene_upload_fence_ == 0)
				{
					scene_upload_fence_ = renderer_->prepareSceneResources(*loaded_scene_);
				}
				if (scene_upload_fence_ != 0 && !render_device_->isDirectQueueComplete(scene_upload_fence_))
				{
					return;
				}
				activateScene(loading_scene_name_, std::move(loaded_scene_));
				scene_change_result_.status = ESceneChangeStatus::kSucceeded;
			}
			else
			{
				scene_change_result_.status = ESceneChangeStatus::kLoadFailed;
			}
#ifndef BOREAL_DEPLOY
			if (debug_menu_)
			{
				using EFrameEvent = engine::DebugMenu::EFrameEvent;
				const EFrameEvent event = scene_change_result_.status == ESceneChangeStatus::kSucceeded
					? EFrameEvent::kSceneActivated : EFrameEvent::kSceneLoadFailed;
				debug_menu_->recordFrameEvent(event, loading_scene_name_);
			}
#endif
		}
		loaded_scene_.reset();
		scene_upload_fence_ = 0;
		loading_scene_name_.clear();
		discard_scene_load_ = false;
	}

	if (scene_change_result_.status != ESceneChangeStatus::kPending)
	{
		return;
	}
	loading_scene_name_ = scene_change_result_.scene_name;
	// Snapshot on the render owner. The loading job never traverses the live renderer cache.
	scene_load_job_ = job_manager_->schedule("Load scene",
		[this, name = loading_scene_name_, data_root = settings_->engine_settings.data_root_path, cache = renderer_->snapshotCpuAssets()]()
	{
		loaded_scene_ = loadSceneData(name, data_root, *input_, cache);
	});
	if (!scene_load_job_)
	{
		loading_scene_name_.clear();
		scene_change_result_.status = ESceneChangeStatus::kLoadFailed;
	}
#ifndef BOREAL_DEPLOY
	if (debug_menu_)
	{
		using EFrameEvent = engine::DebugMenu::EFrameEvent;
		const EFrameEvent event = scene_load_job_ ? EFrameEvent::kSceneLoadScheduled : EFrameEvent::kSceneLoadFailed;
		debug_menu_->recordFrameEvent(event, scene_change_result_.scene_name);
	}
#endif
}


void Engine::handleResize(uint32_t width, uint32_t height)
{
	ASSERT_MSG_RETURN_VOID(swap_chain_ && renderer_, "Resize requires an initialized swapchain and renderer");
	if (width == 0 || height == 0)
	{
		return;
	}

#ifndef BOREAL_DEPLOY
	if (viewport_host_)
	{
		if (swap_chain_->getWidth() != width || swap_chain_->getHeight() != height)
		{
			render_device_->waitGpuIdle();
			swap_chain_->resize(width, height);
		}
		return;
	}
#endif

	const render::RenderSettings& render_settings = renderer_->getRenderSettings();
	if (swap_chain_->getWidth() == width && swap_chain_->getHeight() == height &&
		render_settings.render_width == width && render_settings.render_height == height)
	{
		return;
	}

	render_device_->waitGpuIdle();
	swap_chain_->resize(width, height);

	const uint32_t output_width = swap_chain_->getWidth();
	const uint32_t output_height = swap_chain_->getHeight();
	if (output_width == 0 || output_height == 0)
	{
		return;
	}

#ifndef BOREAL_DEPLOY
	const bool resize_render_targets = render_settings.render_width != output_width || render_settings.render_height != output_height;
#endif
	renderer_->resize(output_width, output_height);
	if (render_settings.render_width != output_width || render_settings.render_height != output_height)
	{
		swap_chain_->resize(render_settings.render_width, render_settings.render_height);
		return;
	}
#ifndef BOREAL_DEPLOY
	if (debug_menu_ && resize_render_targets)
	{
		debug_menu_->recordFrameEvent(engine::DebugMenu::EFrameEvent::kRenderTargetsResized, std::format("{} x {}", output_width, output_height));
	}
#endif

	if (current_scene_)
	{
		const float aspect = static_cast<float>(output_width) / static_cast<float>(output_height);
		current_scene_->getCamera().setAspect(aspect);
	}
}


#ifndef BOREAL_DEPLOY
void Engine::startPlaySession(bool fullscreen)
{
	if (play_scene_)
	{
		return;
	}

	play_scene_ = current_scene_->clone(*input_);
	if (play_scene_)
	{
		play_scene_name_ = active_scene_name_;
		play_scene_is_editor_clone_ = true;
		editor_exposure_ev_ = renderer_->getRenderSettings().passes.postprocess.exposure.ev;
		scene_change_result_ = {};
		play_scene_->getCamera().setAspect(viewport_camera_->getAspect());
		if (fullscreen && !window_->isFullscreen())
		{
			window_->toggleFullscreen();
			restore_window_after_play_ = window_->isFullscreen();
		}
		fullscreen_play_ = fullscreen && window_->isFullscreen();
		renderer_->invalidateMotionHistory();
		renderer_->invalidateExposureHistory();
	}
}


void Engine::stopPlaySession()
{
	if (play_scene_)
	{
		play_scene_.reset();
		play_scene_is_editor_clone_ = false;
		game_input_captured_ = false;
		play_scene_name_.clear();
		scene_change_result_ = {};
		discard_scene_load_ = !loading_scene_name_.empty();
		render::RenderPassSettings passes = renderer_->getRenderSettings().passes;
		passes.postprocess.exposure.ev = editor_exposure_ev_;
		renderer_->setPassSettings(passes);
		if (restore_window_after_play_)
		{
			window_->toggleFullscreen();
			restore_window_after_play_ = false;
		}
		fullscreen_play_ = false;
		input_->setMouseLookEnabled(false);
		renderer_->invalidateMotionHistory();
		renderer_->invalidateExposureHistory();
	}
}


void Engine::resetViewportCamera()
{
	const scene::Camera& camera = current_scene_->getCamera();
	viewport_camera_ = std::make_unique<scene::FpsCamera>(*input_);
	if (current_scene_->hasCamera())
	{
		viewport_camera_->setLookAt(camera.getPosition(), camera.getTarget(), camera.getUp());
	}
	else
	{
		viewport_camera_->setLookAt({ 4.0f, 4.0f, -6.0f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f });
	}
	viewport_camera_->setPerspective(camera.getFovY(), camera.getAspect(), camera.getNearPlane(), camera.getFarPlane());
}


void Engine::resizeViewport(uint32_t width, uint32_t height)
{
	if (width == 0 || height == 0 || (viewport_texture_ && viewport_texture_->getWidth() == width && viewport_texture_->getHeight() == height))
	{
		return;
	}

	render::GpuResourceManager& resources = render_device_->getResourceManager();
	render::ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = render::ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;
	auto replacement = resources.createUniqueTexture(desc, render::EGpuMemoryGroup::kUI);
	ASSERT_MSG_RETURN_VOID(replacement, "Failed to allocate the viewport texture");

	SET_RENDER_OBJECT_DEBUG_NAME(*replacement, "Editor viewport");
	renderer_->resize(width, height);
	const render::RenderSettings& settings = renderer_->getRenderSettings();
	if (settings.render_width != width || settings.render_height != height)
	{
		return;
	}

	auto& releases = resources.deferredReleases();
	releases.retire(std::move(viewport_texture_), releases.lastSubmission());
	viewport_texture_ = std::move(replacement);
	const float aspect = static_cast<float>(width) / static_cast<float>(height);
	viewport_camera_->setAspect(aspect);
	if (play_scene_)
	{
		play_scene_->getCamera().setAspect(aspect);
	}
}
#endif


void Engine::stop()
{
	is_running_ = false;
}


void Engine::pause()
{
	time_.pause();
}


void Engine::resume()
{
#ifndef BOREAL_DEPLOY
	if (time_.isPaused() && debug_menu_)
	{
		debug_menu_->discardPendingFrameTiming();
	}
#endif
	time_.resume();
}


bool Engine::isPaused() const
{
	return time_.isPaused();
}


void Engine::prepareNextSimulation(const GameUpdate& game_update)
{
	// Transitions and tool interactions require the render owner. Leave those ticks to the normal frame boundary.
	if (scene_change_result_.status == ESceneChangeStatus::kPending || scene_load_job_ || scene_preparation_job_ || scene_upload_fence_) return;
#ifndef BOREAL_DEPLOY
	if (debug_menu_ && debug_menu_->isOpen()) return;
#endif
	PROFILE_CPU("Prepare next simulation");
	if (!window_->pumpEvents())
	{
		stop();
		return;
	}
	preparation_ = EPreparation::kEvents;
	if (window_->hasPendingResize()) return;
#ifndef BOREAL_DEPLOY
	if (debug_menu_ && debug_menu_->shouldPauseOnFocusLost() && !window_->isActive()) return;
#endif
	input_->update();
	preparation_ = EPreparation::kInput;
	if (input_->isKeyPressed(platform::EKey::kF11) || input_->isKeyPressed(platform::EKey::kF1)) return;

	const double dt = time_.tick(0.0, 0.1);
	if (game_update)
	{
		PROFILE_CPU("Game update");
		game_update(*this, dt);
	}
	updateGameScene(dt);
	preparation_ = EPreparation::kSimulated;
}


void Engine::updateGameScene(double dt)
{
	PROFILE_CPU("Scene update");
	bool mouse_captured = game_input_captured_;
	bool keyboard_captured = game_input_captured_;
#ifndef BOREAL_DEPLOY
	if (debug_menu_ && debug_menu_->hasVisibleInterface())
	{
		mouse_captured |= imgui_backend_->wantsMouse();
		keyboard_captured |= imgui_backend_->wantsKeyboard();
	}
#endif
	input_->setMouseLookEnabled(!mouse_captured);
	current_scene_->update(dt, !mouse_captured && !keyboard_captured);
}


void Engine::frame(const GameUpdate& game_update, const GameOverlay& game_overlay, bool allow_overlap)
{
#ifndef BOREAL_DEPLOY
	const core::FrameDiagnostics diagnostics;
#endif
#ifdef BOREAL_PROFILING
	if (debug_menu_)
	{
		core::Profiler::setLocalTimingEnabled(debug_menu_->shouldCollectDetailedTimings());
	}
	core::CpuTimelineFrameScope cpu_timeline_frame(debug_menu_ && debug_menu_->shouldCaptureFrameDiagnostics());
#endif
	PROFILE_CPU_FUNCTION();
#ifndef BOREAL_DEPLOY
	using CpuClock = std::chrono::steady_clock;
	using CpuMilliseconds = std::chrono::duration<float, std::milli>;
	const CpuClock::time_point cpu_frame_start = CpuClock::now();
#endif
	const auto preparation = std::exchange(preparation_, EPreparation::kNone);
	const bool simulated = preparation == EPreparation::kSimulated;
	const double dt = simulated ? time_.getDeltaSeconds() : time_.tick(0.0, 0.1);
	if (time_.isPaused())
	{
		return;
	}
#ifndef BOREAL_DEPLOY
	// Apply UI requests between submissions, before recording any work for this frame.
	if (shader_reload_requested_)
	{
		shader_reload_requested_ = false;
		render_device_->reloadChangedShaders();
	}
	else
	{
		render_device_->pollShaderReload();
	}
	if (debug_menu_)
	{
		debug_menu_->recordFrameInterval(static_cast<float>(time_.getUnclampedDeltaSeconds()), cpu_frame_start);
	}
#endif

	if (!simulated)
	{
		PROFILE_CPU("Update scene transition");
		updateSceneChange();
	}
	if (!simulated && preparation != EPreparation::kInput)
	{
		PROFILE_CPU("Update input");
		input_->update();
	}
	if (input_->isKeyPressed(platform::EKey::kF11))
	{
		bool toggle_fullscreen = true;
#ifndef BOREAL_DEPLOY
		toggle_fullscreen = !fullscreen_play_;
#endif
		if (toggle_fullscreen)
		{
			window_->toggleFullscreen();
			return;
		}
	}
#ifndef BOREAL_DEPLOY
	if (!viewport_host_ && debug_menu_ && input_->isKeyPressed(platform::EKey::kF1))
	{
		debug_menu_->toggle();
	}
#endif

	const render::RenderSettings& render_settings = renderer_->getRenderSettings();
	const bool use_back_buffer =
#ifndef BOREAL_DEPLOY
		viewport_host_ == nullptr;
#else
		true;
#endif
	if (use_back_buffer && (swap_chain_->getWidth() != render_settings.render_width || swap_chain_->getHeight() != render_settings.render_height))
	{
		return;
	}

	if (use_back_buffer && !simulated && game_update)
	{
		PROFILE_CPU("Game update");
		game_update(*this, dt);
	}

#ifndef BOREAL_DEPLOY
	const CpuClock::time_point cpu_ui_start = CpuClock::now();
	const uint32_t width = swap_chain_->getWidth();
	const uint32_t height = swap_chain_->getHeight();
	{
		PROFILE_CPU("Build debug UI");
		const float ui_scale = debug_menu_ ? debug_menu_->getUiScale(width, height) : 0.f;
		imgui_backend_->newFrame(*input_, width, height, static_cast<float>(dt), ui_scale);
		renderer_->setRayTraceStatsEnabled(false);
		if (!viewport_host_ && debug_menu_)
		{
			debug_menu_->updateDebugView(*renderer_);
			if (debug_menu_->hasVisibleInterface())
			{
				const engine::DebugMenu::MenuRequest request = debug_menu_->draw(*current_scene_, *renderer_);
				shader_reload_requested_ = request.reload_shaders;
				if (request.restart_level)
				{
					requestLevelReset();
				}
				else if (!request.scene_name.empty())
				{
					requestSceneChange(request.scene_name);
				}
			}
			if (!game_input_captured_)
			{
				debug_menu_->handleLightGuideClick(*current_scene_);
			}
		}
	}
	const CpuClock::time_point cpu_ui_end = CpuClock::now();
	bool viewport_visible = false;
	if (viewport_host_)
	{
		const std::string_view transition = !play_scene_ ? std::string_view(scene_change_result_.scene_name) : std::string_view{};
		const bool can_keep_play_terrain = play_scene_ && play_scene_is_editor_clone_ &&
			play_scene_->getTerrainSnapshot() != current_scene_->getTerrainSnapshot();
		const engine::IViewportHost::Frame viewport_frame =
			viewport_host_->beginViewport(play_scene_ != nullptr, fullscreen_play_, can_keep_play_terrain, {
				scene_names_, active_scene_name_, settings_->engine_settings.default_scene_name, settings_->engine_settings.data_root_path,
				scene_change_result_.status == ESceneChangeStatus::kPending ? transition : std::string_view{},
				scene_change_result_.status == ESceneChangeStatus::kLoadFailed ? transition : std::string_view{}
			}, *current_scene_);
		shader_reload_requested_ = viewport_frame.reload_shaders;
		if (!viewport_frame.startup_scene_name.empty())
		{
			settings_->engine_settings.default_scene_name = viewport_frame.startup_scene_name;
		}
		if (viewport_frame.refresh_levels)
		{
			scene_names_ = scene::SceneLoader::listSceneNames(settings_->engine_settings.data_root_path);
		}
		if (!play_scene_ && scene_change_result_.status != ESceneChangeStatus::kPending &&
			!viewport_frame.scene_name.empty() && viewport_frame.scene_name != active_scene_name_)
		{
			requestSceneChange(viewport_frame.scene_name);
		}
		const engine::IViewportHost::Size size = viewport_frame.size;
		viewport_visible = size.width > 0 && size.height > 0;
		resizeViewport(size.width, size.height);
		using engine::IViewportHost;
		if (can_keep_play_terrain && viewport_frame.play_request == IViewportHost::EPlayRequest::kStopAndKeepTerrain)
		{
			viewport_host_->applyPlayTerrain(*current_scene_, play_scene_->getTerrainSnapshot());
			stopPlaySession();
		}
		else if (viewport_frame.play_request == IViewportHost::EPlayRequest::kStop ||
			(play_scene_ && input_->isKeyPressed(platform::EKey::kEscape)))
		{
			stopPlaySession();
		}
		else if (scene_change_result_.status != ESceneChangeStatus::kPending &&
			(viewport_frame.play_request == IViewportHost::EPlayRequest::kPlay ||
				viewport_frame.play_request == IViewportHost::EPlayRequest::kPlayFullscreen))
		{
			startPlaySession(viewport_frame.play_request == IViewportHost::EPlayRequest::kPlayFullscreen);
		}

		scene::Camera& camera = play_scene_ ? play_scene_->getCamera() : *viewport_camera_;
		const bool camera_active = viewport_host_->drawViewport(viewport_visible ? viewport_texture_.get() : nullptr, *current_scene_,
			camera, play_scene_ != nullptr) && window_->isActive();
		if (play_scene_)
		{
			if (camera_active && game_update)
			{
				game_update(*this, dt);
			}
			const bool camera_input = camera_active && !game_input_captured_;
			input_->setMouseLookEnabled(camera_input);
			play_scene_->update(dt, camera_input);
		}
		else
		{
			input_->setMouseLookEnabled(camera_active);
			if (camera_active)
			{
				viewport_camera_->update(dt);
			}
		}
	}
	else if (!simulated)
#else
	if (!simulated)
#endif
	{
		updateGameScene(dt);
	}

#ifndef BOREAL_DEPLOY
	const CpuClock::time_point cpu_update_end = CpuClock::now();
#endif
	render::ITexture& back_buffer = swap_chain_->getCurrentBackBuffer();
#ifndef BOREAL_DEPLOY
	if (render_device_->beginFrameCapture() && debug_menu_)
	{
		debug_menu_->recordFrameEvent(engine::DebugMenu::EFrameEvent::kGpuCaptureStarted);
	}
	render_device_->setGpuWorkCollectionEnabled(debug_menu_ && debug_menu_->isShowingProfileStats());
	const CpuClock::time_point cpu_render_start = CpuClock::now();
#endif
	{
		PROFILE_CPU("Render frame");
		if (use_back_buffer)
		{
			const auto execute = [&](const render::IRenderer::RecordFrame& record)
			{
				render_thread_->render(record, [&]
				{
#ifndef BOREAL_DEPLOY
					if (debug_menu_) debug_menu_->drawLightGuides(*current_scene_);
#endif
					if (allow_overlap) prepareNextSimulation(game_update);
				});
			};
			renderer_->render(*current_scene_, current_scene_->getCamera(), back_buffer, render::ERenderOutput::kBackBuffer,
				static_cast<float>(dt), execute);
		}
#ifndef BOREAL_DEPLOY
		else if (viewport_visible && viewport_texture_)
		{
			const scene::Scene& scene = play_scene_ ? *play_scene_ : *current_scene_;
			const scene::Camera& camera = play_scene_ ? play_scene_->getCamera() : *viewport_camera_;
			const render::ViewportRenderSettings viewport_settings = play_scene_
				? render::ViewportRenderSettings{} : viewport_host_->getViewportRenderSettings();
			const auto execute = [this](const render::IRenderer::RecordFrame& record)
			{
				render_thread_->render(record, [] {});
			};
			const auto pick = renderer_->renderViewport(scene, camera, *viewport_texture_, viewport_settings, static_cast<float>(dt), execute);
			if (play_scene_ && game_overlay)
			{
				game_overlay(*this, *viewport_texture_, render::EResourceState::kShaderResource);
			}
			if (!play_scene_ && viewport_settings.pick_x != UINT32_MAX)
			{
				viewport_host_->applyViewportPick(pick);
			}
			if (!play_scene_)
			{
				viewport_host_->drawShadowCoverage(renderer_->getDirectionalShadowVolumes(), camera);
			}
		}
#endif
	}
#ifndef BOREAL_DEPLOY
	const CpuClock::time_point cpu_render_end = CpuClock::now();
#endif
	if (use_back_buffer && game_overlay)
	{
		game_overlay(*this, back_buffer, render::EResourceState::kPresent);
	}
#ifndef BOREAL_DEPLOY
	{
		PROFILE_CPU("Draw debug UI");
		imgui_backend_->draw(back_buffer, !use_back_buffer);
	}
	const CpuClock::time_point cpu_overlay_end = CpuClock::now();
#endif
#ifdef BOREAL_PROFILING
	if (profiler_)
	{
		profiler_->captureFrame(back_buffer);
	}
#endif
#ifndef BOREAL_DEPLOY
	const CpuClock::time_point cpu_present_start = CpuClock::now();
#endif
	{
		PROFILE_CPU("Present");
		// A close message during look-ahead may already have destroyed the window.
		if (is_running_) swap_chain_->present();
	}
#ifndef BOREAL_DEPLOY
	const CpuClock::time_point cpu_present_end = CpuClock::now();
	if (debug_menu_)
	{
		debug_menu_->recordCpuTimes({
			CpuMilliseconds(cpu_present_start - cpu_frame_start).count(),
			CpuMilliseconds((cpu_ui_start - cpu_frame_start) + (cpu_update_end - cpu_ui_end)).count(),
			CpuMilliseconds(cpu_render_end - cpu_render_start).count(),
			CpuMilliseconds((cpu_ui_end - cpu_ui_start) + (cpu_overlay_end - cpu_render_end)).count(),
			CpuMilliseconds(cpu_present_end - cpu_present_start).count(),
		});
	}
	render_device_->endFrameCapture();
#ifdef BOREAL_PROFILING
	if (profiler_ || (debug_menu_ && (core::Profiler::isLocalTimingEnabled() || debug_menu_->isShowingProfileStats())))
	{
		render_device_->collectGpuTimings();
	}
	if (profiler_)
	{
		profiler_->collectMemoryStatistics();
	}
#endif
	core::DebugStats::endFrame();
#endif
	PROFILE_FRAME();
#ifdef BOREAL_PROFILING
	cpu_timeline_frame.complete();
#endif
}
