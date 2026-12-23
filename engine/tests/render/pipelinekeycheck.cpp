#include "pipelinestatemanager.hpp"

#include <iostream>


namespace {

struct Keys : render::IPipelineStateManager
{
	using IPipelineStateManager::makePipelineStateKey;
};

bool checkGraphics()
{
	using namespace render;
	GraphicsPipelineDesc base{};
	base.shader_state.shader_name = "geometry/gbuffer";
	base.output_merger_state.addRenderTarget(ETextureFormat::kRGBA8_Unorm);
	base.output_merger_state.addRenderTarget(ETextureFormat::kRGBA8_Unorm, EBlendMode::kAlpha);
	base.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 4);
	const auto original = Keys::makePipelineStateKey(base);
	const auto distinct = [&](auto change)
	{
		auto desc = base;
		change(desc);
		return Keys::makePipelineStateKey(desc) != original;
	};
	if (Keys::makePipelineStateKey(GraphicsPipelineDesc(base)) != original ||
		!distinct([](auto& d) { d.output_merger_state.independent_blend_enable = true; }) ||
		!distinct([](auto& d) { d.output_merger_state.render_targets[0].format = ETextureFormat::kRG16_Float; }) ||
		!distinct([](auto& d) { d.output_merger_state.render_targets[0].blend = EBlendMode::kAlpha; }) ||
		!distinct([](auto& d) { d.output_merger_state.depth_stencil.depth_write = false; }) ||
		!distinct([](auto& d) { d.rasterizer_state.front_counter_clockwise = true; }) ||
		!distinct([](auto& d) { d.indirect_draw_index_root_parameter = 0; }) ||
		!distinct([](auto& d) { d.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float); }) ||
		!distinct([](auto& d) { d.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 8); }) ||
		!distinct([](auto& d) { d.resource_layout_state.addStaticClampSampler({ 3, 1, true }); }))
	{
		return false;
	}

	auto a = base;
	auto b = base;
	a.shader_state.addDefine(L"A", L"1|B|2");
	b.shader_state.addDefine(L"A", L"1");
	b.shader_state.addDefine(L"B", L"2");
	return Keys::makePipelineStateKey(a) != Keys::makePipelineStateKey(b);
}


bool checkCompute()
{
	using namespace render;
	ComputePipelineDesc desc{};
	desc.shader_bytecode = { 0, 1, 2 };
	const auto first = Keys::makePipelineStateKey(desc);
	desc.shader_bytecode.back() = 3;
	const auto second = Keys::makePipelineStateKey(desc);
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 4);
	return first != second && second != Keys::makePipelineStateKey(desc);
}

}  // namespace


int main()
{
	if (!checkGraphics() || !checkCompute())
	{
		std::cerr << "Pipeline key mismatch\n";
		return 1;
	}
	return 0;
}
