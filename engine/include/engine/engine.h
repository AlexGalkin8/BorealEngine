#pragma once

#include <engine/core/utility/utility.h>
#include <engine/core/time/time.h>
#include <engine/core/jobs/jobmanager.h>
#include <engine/settings.h>
#include <engine/render/interface/gpuresourcemanager.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>


namespace platform {
class FramePacer;
class IWindow;
class IInput;
}  // namespace platform

namespace scene {
class FpsCamera;
class Scene;
}  // namespace scene

namespace render {
struct FrameCaptureSettings;
class IRenderDevice;
class IRenderer;
class ISwapChain;
class ImGuiBackend;
enum class EResourceState;
}  // namespace render


namespace engine {
class DebugMenu;
class RenderThread;
#ifdef BOREAL_PROFILING
class EngineProfiler;
#endif
class IViewportHost;
class ViewportResize;
}  // namespace engine


class Engine : public utility::NonCopyable
{
public:
	static std::unique_ptr<Engine> create();
	static std::unique_ptr<Engine> create(const std::string& settings_file_name);
#ifndef BOREAL_DEPLOY
	static std::unique_ptr<Engine> create(const std::string& settings_file_name, engine::IViewportHost& viewport_host);
	static std::unique_ptr<Engine> create(const std::string& settings_file_name,
		const render::FrameCaptureSettings& frame_capture, engine::IViewportHost* viewport_host = nullptr);
#endif

	using GameUpdate = std::function<void(Engine&, double)>;
	// The overlay draws after postprocessing and restores the target to its supplied state.
	using GameOverlay = std::function<void(const Engine&, render::ITexture&, render::EResourceState)>;

	enum class ESceneChangeStatus
	{
		kNone,
		kPending,
		kSucceeded,
		kInvalidName,
		kLoadFailed,
	};

	struct SceneChangeResult
	{
		std::string scene_name;
		ESceneChangeStatus status = ESceneChangeStatus::kNone;
	};

	// Frame overlays observe their own simulation state. Late HUDs can use the latest input over the completed image.
	enum class EOverlayTiming { kFrame, kLatest };
	void run(const GameUpdate& game_update = {}, const GameOverlay& game_overlay = {}, EOverlayTiming timing = EOverlayTiming::kFrame);
#ifndef BOREAL_DEPLOY
	void run(engine::IViewportHost& viewport_host, const GameUpdate& game_update = {}, const GameOverlay& game_overlay = {});
#endif

	// Main-thread only. An invalid name leaves the latest accepted request intact.
	ESceneChangeStatus requestSceneChange(std::string_view scene_name);
	// Main-thread only. Reloads the active scene from its authored data.
	ESceneChangeStatus requestLevelReset();

	// A terminal upload or presentation failure ends the loop without a window close request.
	bool hasRenderFailure() const { return render_failed_; }
	std::string_view getActiveSceneName() const;
	// Main-thread access from GameUpdate. In Editor Play this is the simulation scene.
	scene::Scene& getGameScene();
	const SceneChangeResult& getLastSceneChangeResult() const { return scene_change_result_; }
	const std::vector<std::string>& getSceneNames() const { return scene_names_; }
	render::IRenderDevice& getRenderDevice() const;
	core::JobManager& getJobManager() const { return *job_manager_; }
	platform::IInput* getInput() const { return input_.get(); }
	// Convert window client coordinates to the game viewport, including embedded Editor Play.
	void windowToGamePosition(float& x, float& y) const;
	bool getGamePointerPosition(float& x, float& y) const;
	void setGameInputCaptured(bool captured) { game_input_captured_ = captured; }

	~Engine();

private:
	Engine();

	bool loadScene(const std::string& scene_name);
	void activateScene(const std::string& scene_name, std::unique_ptr<scene::Scene> scene);
	void updateSceneChange();
	void stopRendering(std::string_view failed_upload = {});
#ifndef BOREAL_DEPLOY
	void startPlaySession(bool fullscreen);
	void stopPlaySession();
	void resetViewportCamera();
	void resizeViewport(uint32_t width, uint32_t height);
#endif

	void stop();
	void pause();
	void resume();
	bool isPaused() const;

	void frame(const GameUpdate& game_update, const GameOverlay& game_overlay, bool allow_overlap, platform::FramePacer& pacer);
	void prepareNextSimulation(const GameUpdate& game_update);
	void updateGameScene(double dt);

private:
	std::unique_ptr<engine::Settings> settings_;

	std::unique_ptr<platform::IWindow> window_;
	std::unique_ptr<platform::IInput>  input_;

	// The device borrows the pipeline job manager until device destruction.
	std::unique_ptr<core::JobManager> job_manager_;
	std::unique_ptr<render::IRenderDevice> render_device_;
	std::unique_ptr<render::ISwapChain> swap_chain_;
	std::unique_ptr<render::IRenderer> renderer_;
	std::unique_ptr<engine::RenderThread> render_thread_;

	// DebugMenu borrows both names while ImGui saves its layout at shutdown.
	std::vector<std::string> scene_names_;
	std::string active_scene_name_;
#ifndef BOREAL_DEPLOY
	// ImGui saves the layout from DebugMenu when its context shuts down.
	std::unique_ptr<engine::DebugMenu> debug_menu_;
	std::unique_ptr<render::ImGuiBackend> imgui_backend_;
#ifdef BOREAL_PROFILING
	std::unique_ptr<engine::EngineProfiler> profiler_;
#endif
	bool shader_reload_requested_ = false;
	engine::IViewportHost* viewport_host_ = nullptr;
	std::unique_ptr<engine::ViewportResize> viewport_resize_;
	render::UniqueTexture viewport_texture_;
	std::unique_ptr<scene::FpsCamera> viewport_camera_;
	std::unique_ptr<scene::Scene> play_scene_;
	std::string play_scene_name_;
	float editor_exposure_ev_ = 0.0f;
	bool play_scene_is_editor_clone_ = false;
	bool fullscreen_play_ = false;
	bool restore_window_after_play_ = false;
#endif

	std::unique_ptr<scene::Scene> current_scene_;
	SceneChangeResult scene_change_result_;
	bool level_reset_requested_ = false;
	std::string loading_scene_name_;
	bool discard_scene_load_ = false;
	std::unique_ptr<scene::Scene> loaded_scene_;
	core::JobHandle scene_load_job_;
	core::JobHandle scene_preparation_job_;
	render::FenceValue scene_upload_fence_ = 0;

	enum class EPreparation { kNone, kEvents, kInput, kSimulated };
	EPreparation preparation_ = EPreparation::kNone;
	bool game_input_captured_ = false;
	bool is_running_ = false;
	bool render_failed_ = false;
	core::Time time_;
};
