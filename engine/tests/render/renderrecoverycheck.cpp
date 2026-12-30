#include "../../source/engine/source/renderrecovery.hpp"

#include <chrono>
#include <cstdio>
#include <stdexcept>


namespace {

using namespace std::chrono_literals;
using engine::EOutputState;
using engine::ESceneUpload;


void check(bool result, const char* message)
{
	if (!result) throw std::runtime_error(message);
}


struct Device
{
	bool failed = false;
	bool idle = true;
	int waits = 0;
	render::FenceValue completed = 0;

	bool hasSubmissionFailure() const { return failed; }
	bool isDirectQueueComplete(render::FenceValue value) const
	{
		check(value != 0 && value != render::kInvalidFenceValue, "Polling an empty or failed upload");
		return value <= completed;
	}
	bool waitGpuIdle()
	{
		++waits;
		return idle;
	}
};


struct Output
{
	uint32_t width = 800;
	uint32_t height = 600;
	int attempts = 0;
	bool unavailable = false;
	bool reject_rollback = false;

	uint32_t getWidth() const { return width; }
	uint32_t getHeight() const { return height; }
	void resize(uint32_t w, uint32_t h)
	{
		++attempts;
		if (reject_rollback && w == 800) return;
		width = unavailable ? 0 : w;
		height = unavailable ? 0 : h;
	}
};


struct Renderer
{
	uint32_t render_width = 800;
	uint32_t render_height = 600;
	int attempts = 0;
	bool refuse = false;

	const Renderer& getRenderSettings() const { return *this; }
	void resize(uint32_t w, uint32_t h)
	{
		++attempts;
		if (refuse) return;
		render_width = w;
		render_height = h;
	}
};


struct Window
{
	engine::WindowResize resize;
	Device device;
	Output output;
	Renderer renderer;

	EOutputState update(std::chrono::milliseconds elapsed, bool editor = false)
	{
		return resize.update(engine::WindowResize::Clock::time_point{} + elapsed, editor, device, output, renderer);
	}
};


void checkSceneUpload()
{
	Device device;
	check(engine::pollSceneUpload(device, 0) == ESceneUpload::kReady, "Empty scene upload");
	check(engine::pollSceneUpload(device, render::kInvalidFenceValue) == ESceneUpload::kFailed, "Invalid scene upload");
	check(engine::pollSceneUpload(device, 3) == ESceneUpload::kPending, "In-flight scene upload");
	device.completed = 3;
	check(engine::pollSceneUpload(device, 3) == ESceneUpload::kReady, "Completed scene upload");
	device.failed = true;
	check(engine::pollSceneUpload(device, 4) == ESceneUpload::kFailed, "Accepted upload lost by submission worker");
	check(engine::pollSceneUpload(device, 0) == ESceneUpload::kFailed, "Scene activation on failed device");
}


void checkResize()
{
	Window w;
	w.resize.request(800, 600);
	check(w.update(0ms) == EOutputState::kReady && w.device.waits == 0, "Identical size waited on the GPU");
	w.device.idle = false;
	w.resize.request(1280, 720);
	check(w.update(1ms) == EOutputState::kReady && !w.output.attempts && !w.renderer.attempts, "Resize without GPU idle");
	w.device.idle = true;
	check(w.update(200ms) == EOutputState::kReady && w.device.waits == 1, "Retry before cooldown");
	check(w.update(501ms) == EOutputState::kResized && w.renderer.render_width == 1280, "Retry after failed wait");
	check(w.update(502ms) == EOutputState::kReady && w.device.waits == 2, "Repeated successful resize");

	Window fallback;
	fallback.renderer.refuse = true;
	fallback.resize.request(1920, 1080);
	check(fallback.update(0ms) == EOutputState::kReady && fallback.output.width == 800, "Rollback to previous size");
	fallback.renderer.refuse = false;
	check(fallback.update(500ms) == EOutputState::kResized && fallback.output.width == 1920, "Failed targets never retried");

	Window persistent;
	persistent.renderer.refuse = true;
	persistent.resize.request(3840, 2160);
	for (const auto time : { 0ms, 500ms, 1000ms, 2000ms })
	{
		check(persistent.update(time) == EOutputState::kReady, "Working fallback suppressed");
	}
	check(persistent.renderer.attempts == 2, "Unbounded retries on working output");

	Window mismatch;
	mismatch.output.reject_rollback = true;
	mismatch.renderer.refuse = true;
	mismatch.resize.request(1280, 720);
	check(mismatch.update(0ms) == EOutputState::kUnavailable, "Drawing with incompatible targets");
	mismatch.renderer.refuse = false;
	check(mismatch.update(500ms) == EOutputState::kResized, "Failed rollback never recovered");
}


void checkMissingBuffers(bool editor)
{
	Window w;
	w.output.unavailable = true;
	w.resize.request(1920, 1080);
	check(w.update(0ms, editor) == EOutputState::kUnavailable, "Missing output used for drawing");
	check(w.update(300ms, editor) == EOutputState::kUnavailable && w.device.waits == 1, "Spinning without buffers");
	check(w.update(500ms, editor) == EOutputState::kUnavailable, "Lost request on another failure");
	w.output.unavailable = false;
	w.resize.request(1280, 720);
	w.resize.request(0, 0);
	const auto expected = editor ? EOutputState::kReady : EOutputState::kResized;
	check(w.update(510ms, editor) == expected && w.output.width == 1280, "New size did not supersede pending resize");
	check(w.renderer.attempts == (editor ? 0 : 1), "Editor viewport coupled to window size");
}


void checkPointerMapping()
{
	Window w;
	const Output client{ 1600, 800 };
	w.renderer.refuse = true;
	w.resize.request(client.width, client.height);
	check(w.update(0ms) == EOutputState::kReady, "Missing fallback output");
	const auto scale = engine::windowPointerScale(client, w.output);
	float x = 800.0f;
	float y = 400.0f;
	scale.apply(x, y);
	check(x == 400.0f && y == 300.0f, "Client center missed the fallback back buffer center");

	struct Host
	{
		void getGameViewportOrigin(float& x, float& y) const { x = 100.0f; y = 60.0f; }
		Output getGameViewportSize() const { return { 600, 480 }; }
	};
	const Host host;
	const Output texture{ 300, 120 };
	engine::outputToViewportPosition(host, &texture, x, y);
	check(x == 150.0f && y == 60.0f, "Embedded Play missed the fallback texture center");

	// A release outside the viewport must stay outside after both conversions.
	platform::LeftMouseButtonEvent release{ 150.0f, 64.0f, false };
	scale.apply(release.x, release.y);
	engine::outputToViewportPosition(host, &texture, release.x, release.y);
	check(release.x == -12.5f && release.y == -3.0f, "Viewport release mapped to the wrong pixel");

	w.renderer.refuse = false;
	check(w.update(500ms) == EOutputState::kResized, "Missing recovery after rollback");
	engine::windowPointerScale(client, w.output).apply(x, y);
	engine::windowPointerScale(Output{ 0, 0 }, w.output).apply(x, y);
	check(x == 150.0f && y == 60.0f, "Unexpected scaling after recovery or while minimized");
}


void checkViewportResize()
{
	engine::ViewportResize resize;
	const auto start = engine::ViewportResize::Clock::time_point{};
	const Output* missing = nullptr;
	check(resize.begin(start, 800, 600, missing), "Delayed initial viewport allocation");
	resize.retryLater(start + 10ms);
	check(resize.firstTextureFailure(), "Missing initial viewport warning");
	check(!resize.begin(start + 509ms, 800, 600, missing), "Retried before 500 ms elapsed since the failure");
	check(resize.begin(start + 510ms, 800, 600, missing), "Did not retry initial allocation");
	resize.retryLater(start + 510ms);
	check(!resize.firstTextureFailure(), "Repeated viewport warning");
	check(resize.begin(start + 511ms, 800, 720, missing), "Delayed a different viewport height");
	resize.reset();

	Output current;
	current.height = 720;
	check(!resize.begin(start + 512ms, 800, 720, &current), "Recreated a matching viewport");
	check(resize.begin(start + 513ms, 800, 600, &current), "Stale retry after a successful resize");
	resize.retryLater(start + 513ms);
	check(resize.firstTextureFailure(), "Suppressed warning after recovery");
	check(resize.begin(start + 514ms, 960, 600, &current), "Delayed a different viewport width");
	resize.retryLater(start + 514ms);
	check(!resize.firstTextureFailure(), "Repeated warning during a failed resize drag");
	check(!resize.begin(start + 515ms, 800, 720, &current), "Resized after returning to the current viewport");
	check(resize.begin(start + 516ms, 960, 600, &current), "Stale retry after returning to the current viewport");
	resize.retryLater(start + 516ms);
	check(resize.firstTextureFailure(), "Suppressed warning after cancellation");
	check(!resize.begin(start + 517ms, 0, 600, &current), "Allocated a hidden viewport");
	check(resize.begin(start + 518ms, 960, 600, &current), "Delayed a reopened viewport");
}

}  // namespace


int main()
try
{
	checkSceneUpload();
	checkResize();
	checkMissingBuffers(false);
	checkMissingBuffers(true);
	checkPointerMapping();
	checkViewportResize();
	std::puts("Scene upload, window and viewport recovery checks passed.");
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
