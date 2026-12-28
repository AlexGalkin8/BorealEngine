#include "d3d12pipelinestate.hpp"
#include "d3d12pipelinecache.hpp"
#include "d3d12common.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/shader.hpp"

#include <engine/core/utility/log.h>

#include <array>
#include <vector>
#include <algorithm>
#include <iterator>
#include <utility>


namespace render {

static constexpr D3D12_FILL_MODE translateFillModeToD3D12FillMode(EFillMode fill_mode)
{
	switch (fill_mode)
	{
	case EFillMode::kWireframe: return D3D12_FILL_MODE_WIREFRAME;
	case EFillMode::kSolid:     return D3D12_FILL_MODE_SOLID;
	default:                   return D3D12_FILL_MODE_SOLID;
	}
}


static constexpr D3D12_CULL_MODE translateCullModeToD3D12CullMode(ECullMode cull_mode)
{
	switch (cull_mode)
	{
	case ECullMode::kNone: return D3D12_CULL_MODE_NONE;
	case ECullMode::kFront:return D3D12_CULL_MODE_FRONT;
	case ECullMode::kBack: return D3D12_CULL_MODE_BACK;
	default:               return D3D12_CULL_MODE_NONE;
	}
}


static constexpr D3D12_COMPARISON_FUNC translateDepthFuncToD3D12ComparisonFunc(EDepthFunc depth_func)
{
	switch (depth_func)
	{
	case EDepthFunc::kNone:           return D3D12_COMPARISON_FUNC_NEVER;
	case EDepthFunc::kNever:          return D3D12_COMPARISON_FUNC_NEVER;
	case EDepthFunc::kLess:           return D3D12_COMPARISON_FUNC_LESS;
	case EDepthFunc::kEqual:          return D3D12_COMPARISON_FUNC_EQUAL;
	case EDepthFunc::kLessEqual:      return D3D12_COMPARISON_FUNC_LESS_EQUAL;
	case EDepthFunc::kGreather:       return D3D12_COMPARISON_FUNC_GREATER;
	case EDepthFunc::kNotEqual:       return D3D12_COMPARISON_FUNC_NOT_EQUAL;
	case EDepthFunc::kGreatherEqual:  return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
	case EDepthFunc::kAlways:         return D3D12_COMPARISON_FUNC_ALWAYS;
	default:                          return D3D12_COMPARISON_FUNC_LESS;
	}
}


static constexpr D3D12_PRIMITIVE_TOPOLOGY_TYPE translatePrimitiveTopologyToD3D12PrimitiveTopologyType(EPrimitiveTopology topology)
{
	switch (topology)
	{
	case EPrimitiveTopology::kPoint:    return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
	case EPrimitiveTopology::kLine:     return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
	case EPrimitiveTopology::kTriangle: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	default:                            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	}
}


static constexpr D3D12_INPUT_ELEMENT_DESC translateVertexAttributeToD3D12InputElementDesc(const VertexAttribute& attribute)
{
	D3D12_INPUT_ELEMENT_DESC desc = {};
	desc.SemanticName = "";  // This will be set based on the semantic type
	desc.SemanticIndex = attribute.semantic.index;
	desc.Format = internal::translateTextureFormatToDxgiFormat(attribute.format);
	desc.InputSlot = attribute.input_slot;
	desc.AlignedByteOffset = attribute.aligned_byte_offset;
	desc.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
	desc.InstanceDataStepRate = 0;

	// Set SemanticName based on semantic type
	switch (attribute.semantic.type)
	{
	case ESemanticType::kPosition: desc.SemanticName = "POSITION";  break;
	case ESemanticType::kNormal:   desc.SemanticName = "NORMAL";    break;
	case ESemanticType::kTangent:  desc.SemanticName = "TANGENT";   break;
	case ESemanticType::kBitangent:desc.SemanticName = "BITANGENT"; break;
	case ESemanticType::kColor:    desc.SemanticName = "COLOR";     break;
	case ESemanticType::kTexCoord: desc.SemanticName = "TEXCOORD";  break;
	default:                       desc.SemanticName = "";          break;
	}
	return desc;
}


static D3D12_INPUT_LAYOUT_DESC translateInputLayoutStateToD3D12InputLayoutDesc(
	std::vector<D3D12_INPUT_ELEMENT_DESC>& d3d12_input_elements, const InputAssemblerState& input_layout_state)
{
	std::transform(input_layout_state.vertex_attributes.begin(), input_layout_state.vertex_attributes.end(),
		std::back_inserter(d3d12_input_elements), [](const VertexAttribute& attribute)
	{
		return translateVertexAttributeToD3D12InputElementDesc(attribute);
	});
	D3D12_INPUT_LAYOUT_DESC d3d12_desc = {};
	d3d12_desc.NumElements = static_cast<UINT>(d3d12_input_elements.size());
	d3d12_desc.pInputElementDescs = d3d12_input_elements.data();
	return d3d12_desc;
}


static constexpr D3D12_RENDER_TARGET_BLEND_DESC translateBlendModeToD3D12RenderTargetBlendDesc(EBlendMode blend_mode)
{
	D3D12_RENDER_TARGET_BLEND_DESC desc = {};
	switch (blend_mode)
	{
	case EBlendMode::kDisabled:
		desc.BlendEnable = FALSE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_ONE;
		desc.DestBlend = D3D12_BLEND_ZERO;
		desc.BlendOp = D3D12_BLEND_OP_ADD;
		desc.SrcBlendAlpha = D3D12_BLEND_ONE;
		desc.DestBlendAlpha = D3D12_BLEND_ZERO;
		desc.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	case EBlendMode::kAlpha:
	case EBlendMode::kAlphaRgb:
		desc.BlendEnable = TRUE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_SRC_ALPHA;
		desc.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
		desc.BlendOp = D3D12_BLEND_OP_ADD;
		desc.SrcBlendAlpha = blend_mode == EBlendMode::kAlphaRgb ? D3D12_BLEND_ZERO : D3D12_BLEND_ONE;
		desc.DestBlendAlpha = blend_mode == EBlendMode::kAlphaRgb ? D3D12_BLEND_ONE : D3D12_BLEND_ZERO;
		desc.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	case EBlendMode::kPremultiplied:
		desc.BlendEnable = TRUE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_ONE;
		desc.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
		desc.BlendOp = D3D12_BLEND_OP_ADD;
		desc.SrcBlendAlpha = D3D12_BLEND_ONE;
		desc.DestBlendAlpha = D3D12_BLEND_ZERO;
		desc.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	case EBlendMode::kAdditive:
		desc.BlendEnable = TRUE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_SRC_ALPHA;
		desc.DestBlend = D3D12_BLEND_ONE;
		desc.BlendOp = D3D12_BLEND_OP_ADD;
		desc.SrcBlendAlpha = D3D12_BLEND_ONE;
		desc.DestBlendAlpha = D3D12_BLEND_ZERO;
		desc.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	case EBlendMode::kAdditiveRgb:
		desc.BlendEnable = TRUE;
		desc.SrcBlend = D3D12_BLEND_ONE;
		desc.DestBlend = D3D12_BLEND_ONE;
		desc.BlendOp = D3D12_BLEND_OP_ADD;
		desc.SrcBlendAlpha = D3D12_BLEND_ZERO;
		desc.DestBlendAlpha = D3D12_BLEND_ONE;
		desc.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	case EBlendMode::kMultiply:
		desc.BlendEnable = TRUE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_DEST_COLOR;
		desc.DestBlend = D3D12_BLEND_ZERO;
		desc.BlendOp = D3D12_BLEND_OP_ADD;
		desc.SrcBlendAlpha = D3D12_BLEND_DEST_ALPHA;
		desc.DestBlendAlpha = D3D12_BLEND_ZERO;
		desc.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	case EBlendMode::kSubtract:
		desc.BlendEnable = TRUE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_SRC_ALPHA;
		desc.DestBlend = D3D12_BLEND_ONE;
		desc.BlendOp = D3D12_BLEND_OP_REV_SUBTRACT;
		desc.SrcBlendAlpha = D3D12_BLEND_ONE;
		desc.DestBlendAlpha = D3D12_BLEND_ZERO;
		desc.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	case EBlendMode::kMin:
		desc.BlendEnable = TRUE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_ONE;
		desc.DestBlend = D3D12_BLEND_ONE;
		desc.BlendOp = D3D12_BLEND_OP_MIN;
		desc.SrcBlendAlpha = D3D12_BLEND_ONE;
		desc.DestBlendAlpha = D3D12_BLEND_ONE;
		desc.BlendOpAlpha = D3D12_BLEND_OP_MIN;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	case EBlendMode::kMax:
		desc.BlendEnable = TRUE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_ONE;
		desc.DestBlend = D3D12_BLEND_ONE;
		desc.BlendOp = D3D12_BLEND_OP_MAX;
		desc.SrcBlendAlpha = D3D12_BLEND_ONE;
		desc.DestBlendAlpha = D3D12_BLEND_ONE;
		desc.BlendOpAlpha = D3D12_BLEND_OP_MAX;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	default:
		// Default to disabled blending
		desc.BlendEnable = FALSE;
		desc.LogicOpEnable = FALSE;
		desc.SrcBlend = D3D12_BLEND_ONE;
		desc.DestBlend = D3D12_BLEND_ZERO;
		desc.BlendOp = D3D12_BLEND_OP_ADD;
		desc.SrcBlendAlpha = D3D12_BLEND_ONE;
		desc.DestBlendAlpha = D3D12_BLEND_ZERO;
		desc.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		desc.LogicOp = D3D12_LOGIC_OP_NOOP;
		desc.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		break;
	}
	return desc;
}


static D3D12_BLEND_DESC translateOutputMergerStateToD3D12BlendDesc(const OutputMergerState& output_merger_state)
{
	D3D12_BLEND_DESC blend_desc = {};
	blend_desc.IndependentBlendEnable = output_merger_state.independent_blend_enable;
	for (uint32_t i = 0; i < output_merger_state.render_target_count; ++i)
	{
		const RenderTargetDesc& rt_desc = output_merger_state.render_targets[i];
		blend_desc.RenderTarget[i] = translateBlendModeToD3D12RenderTargetBlendDesc(rt_desc.blend);
	}
	return blend_desc;
}


static constexpr D3D12_RASTERIZER_DESC translateRasterizerStateToD3D12RasterizerDesc(const RasterizerState& rasterizer_state)
{
	D3D12_RASTERIZER_DESC rasterizer_desc = {};
	rasterizer_desc.FillMode = translateFillModeToD3D12FillMode(rasterizer_state.fill_mode);
	rasterizer_desc.CullMode = translateCullModeToD3D12CullMode(rasterizer_state.cull_mode);
	rasterizer_desc.DepthClipEnable = rasterizer_state.depth_clip_enable ? TRUE : FALSE;
	rasterizer_desc.FrontCounterClockwise = rasterizer_state.front_counter_clockwise;
	rasterizer_desc.DepthBias = 0;
	rasterizer_desc.DepthBiasClamp = 0.0f;
	rasterizer_desc.SlopeScaledDepthBias = 0.0f;
	rasterizer_desc.MultisampleEnable = FALSE;
	rasterizer_desc.AntialiasedLineEnable = FALSE;
	rasterizer_desc.ForcedSampleCount = 0;
	rasterizer_desc.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
	return rasterizer_desc;
}


static constexpr D3D12_DEPTH_STENCIL_DESC translateDepthStencilDescToD3D12DepthStencilDesc(const DepthStencilDesc& depth_stencil_desc)
{
	D3D12_DEPTH_STENCIL_DESC d3d12_desc = {};
	d3d12_desc.DepthEnable = depth_stencil_desc.depth_enable ? TRUE : FALSE;
	d3d12_desc.DepthWriteMask = depth_stencil_desc.depth_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
	d3d12_desc.DepthFunc = translateDepthFuncToD3D12ComparisonFunc(depth_stencil_desc.depth_func);
	d3d12_desc.StencilEnable = depth_stencil_desc.stencil_enable ? TRUE : FALSE;
	d3d12_desc.StencilReadMask = 0xFF;  // Default read mask
	d3d12_desc.StencilWriteMask = 0xFF; // Default write mask
	// FrontFace and BackFace can be set to default since stencil is disabled by default
	d3d12_desc.FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
	d3d12_desc.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
	d3d12_desc.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
	d3d12_desc.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	d3d12_desc.BackFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
	d3d12_desc.BackFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
	d3d12_desc.BackFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
	d3d12_desc.BackFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	return d3d12_desc;
}


static constexpr D3D12_DESCRIPTOR_RANGE translateDescriptorRangeToD3D12DescriptorRange(const DescriptorRange& range)
{
	D3D12_DESCRIPTOR_RANGE d3d12_range = {};
	switch (range.descriptors_type)
	{
	case DescriptorType::kCBV: d3d12_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV; break;
	case DescriptorType::kSRV: d3d12_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; break;
	case DescriptorType::kUAV: d3d12_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; break;
	default:                   d3d12_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV; break;
	}
	d3d12_range.NumDescriptors = range.num_descriptors;
	d3d12_range.BaseShaderRegister = range.base_shader_register;
	d3d12_range.RegisterSpace = range.register_space;
	d3d12_range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
	return d3d12_range;
}


static D3D12_ROOT_PARAMETER translateRootParameterToD3D12RootParameter(
	const RootParameter& root_parameter,
	std::array<D3D12_DESCRIPTOR_RANGE, kMaxDescriptorRangesPerTable>& d3d12_ranges)
{
	D3D12_ROOT_PARAMETER d3d12_param = {};
	if (auto* table = std::get_if<RootParameter::DescriptorTable>(&root_parameter.getVariant()))
	{
		for (uint32_t r = 0; r < table->num_ranges; ++r)
			d3d12_ranges[r] = translateDescriptorRangeToD3D12DescriptorRange(table->ranges[r]);
		d3d12_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		d3d12_param.DescriptorTable.NumDescriptorRanges = table->num_ranges;
		d3d12_param.DescriptorTable.pDescriptorRanges = d3d12_ranges.data();
	}
	else if (auto* constants = std::get_if<RootParameter::Constants32Bits>(&root_parameter.getVariant()))
	{
		d3d12_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		d3d12_param.Constants.ShaderRegister = constants->shader_register;
		d3d12_param.Constants.Num32BitValues = constants->num_32bit_constants;
		d3d12_param.Constants.RegisterSpace = constants->register_space;
	}
	else if (auto* descriptor = std::get_if<RootParameter::Descriptor>(&root_parameter.getVariant()))
	{
		switch (descriptor->type)
		{
		case DescriptorType::kCBV: d3d12_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; break;
		case DescriptorType::kSRV: d3d12_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; break;
		case DescriptorType::kUAV: d3d12_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; break;
		default:                  d3d12_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; break;
		}
		d3d12_param.Descriptor.ShaderRegister = descriptor->shader_register;
		d3d12_param.Descriptor.RegisterSpace = descriptor->register_space;
	}
	return d3d12_param;
}


using DescriptorRangesStorage = std::array<std::array<D3D12_DESCRIPTOR_RANGE, kMaxDescriptorRangesPerTable>, kMaxRootParameters>;
using RootParametersStorage = std::array<D3D12_ROOT_PARAMETER, kMaxRootParameters>;

enum class EStaticSamplerSlot : uint32_t
{
	kPointWrap = 0,
	kPointClamp,
	kLinearWrap,
	kLinearClamp,
	kAnisotropicWrap,
	kAnisotropicClamp,
	kShadow,
	kLinearClampU,
	kCount
};

static constexpr uint32_t kStaticSamplerCount = static_cast<uint32_t>(EStaticSamplerSlot::kCount);

static const std::array<D3D12_STATIC_SAMPLER_DESC, kStaticSamplerCount> kStaticSamplers = []
{
	std::array<D3D12_STATIC_SAMPLER_DESC, kStaticSamplerCount> samplers = {};

	auto slotIndex = [](EStaticSamplerSlot slot)
	{
		return static_cast<size_t>(slot);
	};

	auto makeSampler = [](
		UINT shader_register,
		D3D12_FILTER filter,
		D3D12_TEXTURE_ADDRESS_MODE address_mode,
		UINT max_anisotropy,
		D3D12_COMPARISON_FUNC comparison_func)
	{
		D3D12_STATIC_SAMPLER_DESC sampler = {};
		sampler.Filter = filter;
		sampler.AddressU = address_mode;
		sampler.AddressV = address_mode;
		sampler.AddressW = address_mode;
		sampler.MipLODBias = 0.0f;
		sampler.MaxAnisotropy = max_anisotropy;
		sampler.ComparisonFunc = comparison_func;
		sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
		sampler.MinLOD = 0.0f;
		sampler.MaxLOD = D3D12_FLOAT32_MAX;
		sampler.ShaderRegister = shader_register;
		sampler.RegisterSpace = 0;
		sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		return sampler;
	};

	samplers[slotIndex(EStaticSamplerSlot::kPointWrap)] =
		makeSampler(0, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_WRAP, 1, D3D12_COMPARISON_FUNC_ALWAYS);

	samplers[slotIndex(EStaticSamplerSlot::kPointClamp)] =
		makeSampler(1, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 1, D3D12_COMPARISON_FUNC_ALWAYS);

	samplers[slotIndex(EStaticSamplerSlot::kLinearWrap)] =
		makeSampler(2, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP, 1, D3D12_COMPARISON_FUNC_ALWAYS);

	samplers[slotIndex(EStaticSamplerSlot::kLinearClamp)] =
		makeSampler(3, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 1, D3D12_COMPARISON_FUNC_ALWAYS);

	samplers[slotIndex(EStaticSamplerSlot::kAnisotropicWrap)] =
		makeSampler(4, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, 16, D3D12_COMPARISON_FUNC_ALWAYS);

	samplers[slotIndex(EStaticSamplerSlot::kAnisotropicClamp)] =
		makeSampler(5, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 16, D3D12_COMPARISON_FUNC_ALWAYS);

	samplers[slotIndex(EStaticSamplerSlot::kShadow)] =
		makeSampler(6, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL);

	samplers[slotIndex(EStaticSamplerSlot::kLinearClampU)] =
		makeSampler(7, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP, 1, D3D12_COMPARISON_FUNC_ALWAYS);
	samplers[slotIndex(EStaticSamplerSlot::kLinearClampU)].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;

	return samplers;
}();

static_assert(kStaticSamplerCount == 8, "Update HLSL static_samplers.hlsli registers when changing static sampler count");
static_assert(kStaticSamplers.size() == kStaticSamplerCount, "Static sampler array size mismatch");

static D3D12_ROOT_SIGNATURE_DESC translateResourceLayoutStateToD3D12RootSignatureDesc(
	RootParametersStorage& d3d12_root_parameters,
	DescriptorRangesStorage& d3d12_descriptor_ranges,
	const ResourceLayoutState& resource_layout_state)
{
	const uint32_t num_params = static_cast<uint32_t>(resource_layout_state.getNumRootParameters());
	for (uint32_t i = 0; i < num_params; ++i)
	{
		d3d12_root_parameters[i] = translateRootParameterToD3D12RootParameter(
			resource_layout_state[i], d3d12_descriptor_ranges[i]);
	}

	D3D12_ROOT_SIGNATURE_DESC root_signature_desc = {};
	root_signature_desc.NumParameters = num_params;
	root_signature_desc.pParameters = d3d12_root_parameters.data();
	root_signature_desc.NumStaticSamplers = static_cast<UINT>(kStaticSamplers.size());
	root_signature_desc.pStaticSamplers = kStaticSamplers.data();
	return root_signature_desc;
}


static bool checkPipelineCreation(HRESULT result, [[maybe_unused]] bool hot_reload, [[maybe_unused]] const std::string& shader_name,
	[[maybe_unused]] const char* operation)
{
#ifndef BOREAL_DEPLOY
	if (hot_reload && FAILED(result))
	{
		LOG_ERROR("ShaderReload", "{} failed for '{}' (HRESULT 0x{:08X}).", operation, shader_name, static_cast<uint32_t>(result));
		return false;
	}
#endif
	D3D12_ASSERT_RETURN(result, false, operation);
	return true;
}


static Microsoft::WRL::ComPtr<ID3D12RootSignature> createRootSignature(D3D12PipelineCache& cache, uint64_t& key, const ResourceLayoutState& layout,
	D3D12_ROOT_SIGNATURE_FLAGS flags, bool hot_reload, const std::string& shader_name)
{
	DescriptorRangesStorage descriptor_ranges = {};
	RootParametersStorage root_parameters = {};
	D3D12_ROOT_SIGNATURE_DESC desc = translateResourceLayoutStateToD3D12RootSignatureDesc(root_parameters, descriptor_ranges, layout);
	desc.Flags = flags;
	std::vector<D3D12_STATIC_SAMPLER_DESC> custom_samplers;
	for (const StaticSampler& sampler : layout.getStaticClampSamplers())
	{
		D3D12_STATIC_SAMPLER_DESC native = kStaticSamplers[static_cast<size_t>(
			sampler.linear ? EStaticSamplerSlot::kLinearClamp : EStaticSamplerSlot::kPointClamp)];
		native.ShaderRegister = sampler.shader_register;
		native.RegisterSpace = sampler.register_space;
		custom_samplers.push_back(native);
	}
	if (!custom_samplers.empty())
	{
		desc.NumStaticSamplers = static_cast<UINT>(custom_samplers.size());
		desc.pStaticSamplers = custom_samplers.data();
	}

	Microsoft::WRL::ComPtr<ID3DBlob> serialized_root_signature;
	Microsoft::WRL::ComPtr<ID3DBlob> error_blob;
	const HRESULT serialize_result = D3D12SerializeRootSignature(
		&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized_root_signature, &error_blob);
	if (!checkPipelineCreation(serialize_result, hot_reload, shader_name, "D3D12SerializeRootSignature"))
	{
		return {};
	}

	Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature;
	const HRESULT root_result = cache.rootSignature(*serialized_root_signature.Get(), root_signature, key);
	if (!checkPipelineCreation(root_result, hot_reload, shader_name, "CreateRootSignature"))
	{
		return {};
	}
	return root_signature;
}


namespace internal {

D3D12PipelineState::D3D12PipelineState(ID3D12PipelineState* pipeline_state, ID3D12RootSignature* root_signature,
	ID3D12CommandSignature* indirect_draw)
	: pipeline_state_(pipeline_state)
	, root_signature_(root_signature)
	, indirect_draw_(indirect_draw)
{
}


D3D12PipelineState::~D3D12PipelineState()
{
	D3D12_SAFE_RELEASE(indirect_draw_);
	D3D12_SAFE_RELEASE(root_signature_);
	D3D12_SAFE_RELEASE(pipeline_state_);
}


#ifndef BOREAL_DEPLOY
void D3D12PipelineState::swapNativeState(D3D12PipelineState& replacement)
{
#ifdef BOREAL_PROFILING
	profiles.swap(replacement.profiles);
#endif
	std::swap(pipeline_state_, replacement.pipeline_state_);
	std::swap(root_signature_, replacement.root_signature_);
	std::swap(indirect_draw_, replacement.indirect_draw_);
}
#endif


void D3D12PipelineState::setGpuDebugNameImpl(const std::string& name)
{
	SET_D3D12_RESOURCE_DEBUG_NAME(pipeline_state_, name);
}

}  // namespace internal


#pragma region GraphicsPipelineState

std::unique_ptr<D3D12GraphicsPipelineState> D3D12GraphicsPipelineState::create(
	ID3D12Device9* device, D3D12PipelineCache& cache, const GraphicsPipelineDesc& desc, const GraphicsCompiledShaders& shaders, bool hot_reload)
{
	D3D12_GRAPHICS_PIPELINE_STATE_DESC d3d12_desc = {};

	const EGraphicsShaderStage stages = desc.shader_state.shader_stages;
	const auto missing_stage = [stages](EGraphicsShaderStage stage, const std::unique_ptr<IShader>& shader)
	{
		return (stages & stage) != EGraphicsShaderStage::kNone && (!shader || shader->empty());
	};
	if (!shaders.vertex_shader || shaders.vertex_shader->empty() ||
		missing_stage(EGraphicsShaderStage::kPixel, shaders.pixel_shader) ||
		missing_stage(EGraphicsShaderStage::kHull, shaders.hull_shader) ||
		missing_stage(EGraphicsShaderStage::kDomain, shaders.domain_shader) ||
		missing_stage(EGraphicsShaderStage::kGeometry, shaders.geometry_shader))
	{
		return nullptr;
	}
	d3d12_desc.VS = { shaders.vertex_shader->getBytecodeData(), shaders.vertex_shader->getBytecodeSize() };

	if (shaders.pixel_shader)
	{
		d3d12_desc.PS = { shaders.pixel_shader->getBytecodeData(), shaders.pixel_shader->getBytecodeSize() };
	}
	if (shaders.hull_shader || shaders.domain_shader)
	{
		ASSERT_MSG_RETURN_NULL(shaders.hull_shader && shaders.domain_shader,
			"Hull shader and domain shader must both be provided for tessellation");

		d3d12_desc.HS = { shaders.hull_shader->getBytecodeData(), shaders.hull_shader->getBytecodeSize() };
		d3d12_desc.DS = { shaders.domain_shader->getBytecodeData(), shaders.domain_shader->getBytecodeSize() };
	}
	if (shaders.geometry_shader)
	{
		d3d12_desc.GS = { shaders.geometry_shader->getBytecodeData(), shaders.geometry_shader->getBytecodeSize() };
	}

	d3d12_desc.BlendState = translateOutputMergerStateToD3D12BlendDesc(desc.output_merger_state);
	d3d12_desc.SampleMask = UINT_MAX;  // Default to allowing all samples
	d3d12_desc.RasterizerState = translateRasterizerStateToD3D12RasterizerDesc(desc.rasterizer_state);
	d3d12_desc.DepthStencilState = translateDepthStencilDescToD3D12DepthStencilDesc(desc.output_merger_state.depth_stencil);
	std::vector<D3D12_INPUT_ELEMENT_DESC> input_elements;
	d3d12_desc.InputLayout = translateInputLayoutStateToD3D12InputLayoutDesc(input_elements, desc.input_layout_state);
	d3d12_desc.PrimitiveTopologyType = translatePrimitiveTopologyToD3D12PrimitiveTopologyType(desc.input_layout_state.topology);
	d3d12_desc.NumRenderTargets = desc.output_merger_state.render_target_count;
	for (uint32_t i = 0; i < desc.output_merger_state.render_target_count; ++i)
		d3d12_desc.RTVFormats[i] = internal::translateTextureFormatToDxgiFormat(desc.output_merger_state.render_targets[i].format);
	d3d12_desc.DSVFormat = internal::translateTextureFormatToDxgiFormat(desc.output_merger_state.depth_stencil.format);
	d3d12_desc.SampleDesc = { 1, 0 };  // Default to no multisampling

	uint64_t root_key = 0;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature = createRootSignature(cache, root_key, desc.resource_layout_state,
		D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT, hot_reload, desc.shader_state.shader_name);
	if (!root_signature)
	{
		return nullptr;
	}

	d3d12_desc.pRootSignature = root_signature.Get();

	Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_state;
	const HRESULT pipeline_result = cache.create(d3d12_desc, root_key, pipeline_state);
	if (!checkPipelineCreation(pipeline_result, hot_reload, desc.shader_state.shader_name, "CreateGraphicsPipelineState"))
	{
		return nullptr;
	}

	Microsoft::WRL::ComPtr<ID3D12CommandSignature> indirect_draw;
	if (desc.indirect_draw_index_root_parameter != UINT32_MAX)
	{
		std::array<D3D12_INDIRECT_ARGUMENT_DESC, 4> arguments{};
		arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
		arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW;
		arguments[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
		arguments[2].Constant.RootParameterIndex = desc.indirect_draw_index_root_parameter;
		arguments[2].Constant.DestOffsetIn32BitValues = desc.indirect_draw_index_root_offset;
		arguments[2].Constant.Num32BitValuesToSet = 1;
		arguments[3].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
		const D3D12_COMMAND_SIGNATURE_DESC signature{ sizeof(IndexedGeometryDraw), static_cast<UINT>(arguments.size()), arguments.data(), 0 };
		const HRESULT result = device->CreateCommandSignature(&signature, root_signature.Get(), IID_PPV_ARGS(&indirect_draw));
		if (!checkPipelineCreation(result, hot_reload, desc.shader_state.shader_name, "CreateCommandSignature"))
		{
			return nullptr;
		}
	}
	auto result = std::unique_ptr<D3D12GraphicsPipelineState>(
		new D3D12GraphicsPipelineState(desc, pipeline_state.Detach(), root_signature.Detach(), indirect_draw.Detach()));
#ifdef BOREAL_PROFILING
	for (const auto* shader : { shaders.vertex_shader.get(), shaders.pixel_shader.get(), shaders.hull_shader.get(),
		shaders.domain_shader.get(), shaders.geometry_shader.get() })
		if (shader && shader->diagnostics) result->profiles.push_back(shader->diagnostics);
#endif
	return result;
}


D3D12GraphicsPipelineState::D3D12GraphicsPipelineState(
	const GraphicsPipelineDesc& desc, ID3D12PipelineState* pipeline_state, ID3D12RootSignature* root_signature, ID3D12CommandSignature* indirect_draw)
	: internal::D3D12PipelineState(pipeline_state, root_signature, indirect_draw)
	, IGraphicsPipelineState(desc)
{
}

#pragma endregion GraphicsPipelineState


#pragma region ComputePipelineState

std::unique_ptr<D3D12ComputePipelineState> D3D12ComputePipelineState::create(
	ID3D12Device9*, D3D12PipelineCache& cache, const ComputePipelineDesc& desc, const ComputeCompiledShaders& shaders, bool hot_reload)
{
	if (hot_reload && (!shaders.compute_shader || shaders.compute_shader->empty()))
	{
		return nullptr;
	}
	ASSERT_MSG_RETURN_NULL(shaders.compute_shader && !shaders.compute_shader->empty(), "Compute pipeline requires a compiled shader");

	uint64_t root_key = 0;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature = createRootSignature(cache, root_key, desc.resource_layout_state,
		D3D12_ROOT_SIGNATURE_FLAG_NONE, hot_reload, desc.shader_state.shader_name);
	if (!root_signature)
	{
		return nullptr;
	}

	D3D12_COMPUTE_PIPELINE_STATE_DESC native_desc = {};
	native_desc.pRootSignature = root_signature.Get();
	native_desc.CS = { shaders.compute_shader->getBytecodeData(), shaders.compute_shader->getBytecodeSize() };
	Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_state;
	const HRESULT pipeline_result = cache.create(native_desc, root_key, pipeline_state);
	if (!checkPipelineCreation(pipeline_result, hot_reload, desc.shader_state.shader_name, "CreateComputePipelineState"))
	{
		return nullptr;
	}
	auto result = std::unique_ptr<D3D12ComputePipelineState>(new D3D12ComputePipelineState(desc, pipeline_state.Detach(), root_signature.Detach()));
#ifdef BOREAL_PROFILING
	if (shaders.compute_shader->diagnostics) result->profiles.push_back(shaders.compute_shader->diagnostics);
#endif
	return result;
}


D3D12ComputePipelineState::D3D12ComputePipelineState(
	const ComputePipelineDesc& desc, ID3D12PipelineState* pipeline_state, ID3D12RootSignature* root_signature)
	: internal::D3D12PipelineState(pipeline_state, root_signature)
	, IComputePipelineState(desc)
{
}

#pragma endregion ComputePipelineState


#pragma region MeshPipelineState

std::unique_ptr<D3D12MeshPipelineState> D3D12MeshPipelineState::create(
	ID3D12Device9* device, const MeshPipelineDesc& desc, const MeshCompiledShaders& shaders)
{
	return std::unique_ptr<D3D12MeshPipelineState>();
}


D3D12MeshPipelineState::D3D12MeshPipelineState(
	const MeshPipelineDesc& desc, ID3D12PipelineState* pipeline_state, ID3D12RootSignature* root_signature)
	: internal::D3D12PipelineState(pipeline_state, root_signature)
	, IMeshPipelineState(desc)
{
}

#pragma endregion MeshPipelineState

}  // namespace render
