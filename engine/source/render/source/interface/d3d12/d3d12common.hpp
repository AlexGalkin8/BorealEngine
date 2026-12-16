#pragma once

#include "interface/common.h"

#include <windows.h>
#include <d3d12.h>
#include <d3d12shader.h>
#include <dxgi1_6.h>
#include <dxcapi.h>
#include <wrl/client.h>

#ifdef BOREAL_PROFILING
#include <wrl/implements.h>
#endif

#if defined(BOREAL_DEBUG)
#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#include <dxgidebug.h>
#endif

#include <cstdarg>
#include <cstdio>
#include <string>


namespace render {

inline constexpr uint32_t kD3D12DSVDescriptorCount = 1024;
inline constexpr uint32_t kD3D12RTVDescriptorCount = 1024;
inline constexpr uint32_t kD3D12SRVDescriptorCount = 2048;
inline constexpr uint32_t kD3D12ShaderVisibleDescriptorCount = 16384;


#define D3D12_SAFE_RELEASE(obj) if (obj) { (obj)->Release(); (obj) = nullptr; }


inline constexpr D3D12_COMMAND_LIST_TYPE translateCommandListType(ECommandListType type)
{
	switch (type)
	{
		case ECommandListType::kDirect:  return D3D12_COMMAND_LIST_TYPE_DIRECT;
		case ECommandListType::kCompute: return D3D12_COMMAND_LIST_TYPE_COMPUTE;
		case ECommandListType::kCopy:    return D3D12_COMMAND_LIST_TYPE_COPY;
		default:                         return D3D12_COMMAND_LIST_TYPE_DIRECT;
	}
}

inline constexpr const char* translateCommandListTypeToString(ECommandListType type)
{
	switch (type)
	{
		case ECommandListType::kDirect:  return "Direct";
		case ECommandListType::kCompute: return "Compute";
		case ECommandListType::kCopy:    return "Copy";
		default:                         return "Direct";
	}
}


namespace internal {

class D3D12Resource
{
protected:

};


inline constexpr DXGI_FORMAT translateTextureFormatToDxgiFormat(ETextureFormat format)
{
	switch (format)
	{
		// Unknown / invalid
		case ETextureFormat::kUnknown:
			return DXGI_FORMAT_UNKNOWN;

		// 8-bit single channel
		//case ETextureFormat::kR8_Snorm:             return DXGI_FORMAT_R8_SNORM;
		//case ETextureFormat::R8_Uint:              return DXGI_FORMAT_R8_UINT;
		//case ETextureFormat::R8_Sint:              return DXGI_FORMAT_R8_SINT;

		// 8-bit two channels
		case ETextureFormat::kRG8_Unorm:          return DXGI_FORMAT_R8G8_UNORM;
		case ETextureFormat::kR8_Unorm:             return DXGI_FORMAT_R8_UNORM;
		case ETextureFormat::kR8_Uint:              return DXGI_FORMAT_R8_UINT;
		case ETextureFormat::kR16_Uint:             return DXGI_FORMAT_R16_UINT;
		case ETextureFormat::kR16_Float:            return DXGI_FORMAT_R16_FLOAT;
		case ETextureFormat::kRGB10A2_Unorm:        return DXGI_FORMAT_R10G10B10A2_UNORM;
		//case ETextureFormat::R8G8_SNORM:          return DXGI_FORMAT_R8G8_SNORM;
		//case ETextureFormat::R8G8_UINT:           return DXGI_FORMAT_R8G8_UINT;
		//case ETextureFormat::R8G8_SINT:           return DXGI_FORMAT_R8G8_SINT;

		// 8-bit four channels
		case ETextureFormat::kRGBA8_Unorm:      return DXGI_FORMAT_R8G8B8A8_UNORM;
		case ETextureFormat::kRGBA8_Unorm_Srgb: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
		case ETextureFormat::kRGBA8_Snorm:      return DXGI_FORMAT_R8G8B8A8_SNORM;
		//case ETextureFormat::R8G8B8A8_UINT:       return DXGI_FORMAT_R8G8B8A8_UINT;
		//case ETextureFormat::R8G8B8A8_SINT:       return DXGI_FORMAT_R8G8B8A8_SINT;

		// BGR(A) variants
		//case ETextureFormat::B8G8R8A8_UNORM:      return DXGI_FORMAT_B8G8R8A8_UNORM;
		//case ETextureFormat::B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
		//case ETextureFormat::B8G8R8X8_UNORM:      return DXGI_FORMAT_B8G8R8X8_UNORM;

		// 16-bit single channel
		//case ETextureFormat::R16_FLOAT:           return DXGI_FORMAT_R16_FLOAT;
		//case ETextureFormat::R16_UNORM:           return DXGI_FORMAT_R16_UNORM;
		//case ETextureFormat::R16_SNORM:           return DXGI_FORMAT_R16_SNORM;
		//case ETextureFormat::R16_UINT:            return DXGI_FORMAT_R16_UINT;
		//case ETextureFormat::R16_SINT:            return DXGI_FORMAT_R16_SINT;

		// 16-bit two channels
		case ETextureFormat::kRG16_Float:        return DXGI_FORMAT_R16G16_FLOAT;
		//case ETextureFormat::R16G16_UNORM:        return DXGI_FORMAT_R16G16_UNORM;
		//case ETextureFormat::R16G16_SNORM:        return DXGI_FORMAT_R16G16_SNORM;
		//case ETextureFormat::R16G16_UINT:         return DXGI_FORMAT_R16G16_UINT;
		//case ETextureFormat::R16G16_SINT:         return DXGI_FORMAT_R16G16_SINT;

		// 16-bit four channels
		case ETextureFormat::kRGBA16_Float:  return DXGI_FORMAT_R16G16B16A16_FLOAT;
		//case ETextureFormat::R16G16B16A16_UNORM:  return DXGI_FORMAT_R16G16B16A16_UNORM;
		case ETextureFormat::kRGBA16_SNorm:  return DXGI_FORMAT_R16G16B16A16_SNORM;
		//case ETextureFormat::R16G16B16A16_UINT:   return DXGI_FORMAT_R16G16B16A16_UINT;
		//case ETextureFormat::R16G16B16A16_SINT:   return DXGI_FORMAT_R16G16B16A16_SINT;

		// 32-bit single channel
		case ETextureFormat::kR32_Float:            return DXGI_FORMAT_R32_FLOAT;
		case ETextureFormat::kR32_Uint:             return DXGI_FORMAT_R32_UINT;
		//case ETextureFormat::R32_SINT:            return DXGI_FORMAT_R32_SINT;

		// 32-bit two channels
		case ETextureFormat::kRG32_Float:        return DXGI_FORMAT_R32G32_FLOAT;
		//case ETextureFormat::R32G32_UINT:         return DXGI_FORMAT_R32G32_UINT;
		//case ETextureFormat::R32G32_SINT:         return DXGI_FORMAT_R32G32_SINT;

		// 32-bit three channels
		case ETextureFormat::kRGB32_Float:       return DXGI_FORMAT_R32G32B32_FLOAT;

		// 32-bit four channels
		case ETextureFormat::kRGBA32_Float:  return DXGI_FORMAT_R32G32B32A32_FLOAT;
		//case ETextureFormat::R32G32B32A32_UINT:   return DXGI_FORMAT_R32G32B32A32_UINT;
		//case ETextureFormat::R32G32B32A32_SINT:   return DXGI_FORMAT_R32G32B32A32_SINT;

		// Depth-stencil
		case ETextureFormat::D16_Unorm:           return DXGI_FORMAT_D16_UNORM;
		case ETextureFormat::D24_Unorm_S8_Uint:   return DXGI_FORMAT_D24_UNORM_S8_UINT;
		case ETextureFormat::D32_Float:           return DXGI_FORMAT_D32_FLOAT;
		//case ETextureFormat::D32_FLOAT_S8X24_UINT:return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;

		// Block compressed formats (BC)
		case ETextureFormat::kBC1_Unorm:        return DXGI_FORMAT_BC1_UNORM;
		case ETextureFormat::kBC1_Unorm_Srgb:   return DXGI_FORMAT_BC1_UNORM_SRGB;
		case ETextureFormat::kBC2_Unorm:        return DXGI_FORMAT_BC2_UNORM;
		case ETextureFormat::kBC2_Unorm_Srgb:   return DXGI_FORMAT_BC2_UNORM_SRGB;
		case ETextureFormat::kBC3_Unorm:        return DXGI_FORMAT_BC3_UNORM;
		case ETextureFormat::kBC3_Unorm_Srgb:   return DXGI_FORMAT_BC3_UNORM_SRGB;
		case ETextureFormat::kBC4_Unorm:        return DXGI_FORMAT_BC4_UNORM;
		case ETextureFormat::kBC4_Snorm:        return DXGI_FORMAT_BC4_SNORM;
		case ETextureFormat::kBC5_Unorm:        return DXGI_FORMAT_BC5_UNORM;
		case ETextureFormat::kBC5_Snorm:        return DXGI_FORMAT_BC5_SNORM;
		case ETextureFormat::kBC6H_Uf16:        return DXGI_FORMAT_BC6H_UF16;
		case ETextureFormat::kBC6H_Sf16:        return DXGI_FORMAT_BC6H_SF16;
		case ETextureFormat::kBC7_Unorm:        return DXGI_FORMAT_BC7_UNORM;
		case ETextureFormat::kBC7_Unorm_Srgb:   return DXGI_FORMAT_BC7_UNORM_SRGB;

		// Fallback for any future/unknown formats
		default:
			return DXGI_FORMAT_UNKNOWN;
	}
}

#ifdef BOREAL_DEBUG

inline std::string translateD3D12ResultToDescription(HRESULT result)
{
	constexpr DWORD kDescriptionCapacity = 512;
	wchar_t description[kDescriptionCapacity];
	const DWORD message_id = HRESULT_FACILITY(result) == FACILITY_WIN32 ? HRESULT_CODE(result) : static_cast<DWORD>(result);
	const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK,
		nullptr, message_id, 0, description, kDescriptionCapacity, nullptr);
	if (length == 0)
	{
		return {};
	}

	const std::wstring_view message(description, length);
	std::wstring_view first_line = message.substr(0, message.find_first_of(L"\r\n"));
	while (!first_line.empty() && (first_line.back() == L' ' || first_line.back() == L'\t'))
	{
		first_line.remove_suffix(1);
	}
	return utility::translateWStringToString(first_line);
}


inline void checkD3D12CallImpl(HRESULT result, const char* expression, const std::source_location& location, std::string_view operation)
{
	const DWORD last_error = GetLastError();
	const std::string description = translateD3D12ResultToDescription(result);
	const std::string_view call = operation.empty() ? expression : operation;
	const std::string expression_detail = operation.empty() ? std::string{} : std::format(" [expression: {}]", expression);
	logging::write(logging::ELogLevel::kError, "D3D12",
		std::format("{} failed (HRESULT 0x{:08X}){}{}{} [function: {}]", call, static_cast<uint32_t>(result),
			description.empty() ? "" : ": ", description, expression_detail, location.function_name()), location);
	SetLastError(last_error);
	DebugBreak();
}

#endif // BOREAL_DEBUG

}  // namespace internal


#ifdef BOREAL_DEBUG

#define D3D12_ASSERT(expr, ...) \
	do \
	{ \
		const HRESULT call_result = (expr); \
		if (FAILED(call_result)) \
		{ \
			::render::internal::checkD3D12CallImpl(call_result, #expr, ::std::source_location::current(), ::std::string_view{__VA_ARGS__}); \
		} \
	} while (0)

#define D3D12_ASSERT_RETURN(expr, return_value, ...) \
	do \
	{ \
		const HRESULT call_result = (expr); \
		if (FAILED(call_result)) \
		{ \
			::render::internal::checkD3D12CallImpl(call_result, #expr, ::std::source_location::current(), ::std::string_view{__VA_ARGS__}); \
			return (return_value); \
		} \
	} while (0)

#define D3D12_ASSERT_RETURN_VOID(expr, ...) \
	do \
	{ \
		const HRESULT call_result = (expr); \
		if (FAILED(call_result)) \
		{ \
			::render::internal::checkD3D12CallImpl(call_result, #expr, ::std::source_location::current(), ::std::string_view{__VA_ARGS__}); \
			return; \
		} \
	} while (0)

#define D3D12_ASSERT_RETURN_NULL(expr, ...) \
	do \
	{ \
		const HRESULT call_result = (expr); \
		if (FAILED(call_result)) \
		{ \
			::render::internal::checkD3D12CallImpl(call_result, #expr, ::std::source_location::current(), ::std::string_view{__VA_ARGS__}); \
			return nullptr; \
		} \
	} while (0)

#else

#define D3D12_ASSERT(expr, ...) ((void)(expr))
#define D3D12_ASSERT_RETURN(expr, return_value, ...) do { if (FAILED(expr)) { return (return_value); } } while (0)
#define D3D12_ASSERT_RETURN_VOID(expr, ...) do { if (FAILED(expr)) { return; } } while (0)
#define D3D12_ASSERT_RETURN_NULL(expr, ...) do { if (FAILED(expr)) { return nullptr; } } while (0)

#endif // BOREAL_DEBUG

#ifdef USE_DEBUG_NAMES

namespace {
template<class DxObject>
inline void setD3D12ResourceDebugNameImpl(DxObject* resource, const char* fmt, ...)
{
	if (resource && fmt)
	{
		char buf[256];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
		va_end(ap);

		std::wstring toWCharStr(buf, buf + strlen(buf));
		resource->SetName(toWCharStr.c_str());
	}
}

template<class DxObject>
inline void setD3D12ResourceDebugNameImpl(DxObject* resource, std::string_view name)
{
	if (!name.empty() && resource)
	{
		std::wstring toWCharStr(name.begin(), name.end());
		resource->SetName(toWCharStr.c_str());
	}
}

}  // namespace

#define SET_D3D12_RESOURCE_DEBUG_NAME(obj, ...) ::render::setD3D12ResourceDebugNameImpl((obj), __VA_ARGS__)

#else

#define SET_D3D12_RESOURCE_DEBUG_NAME(obj, ...) ((void)(obj))

#endif // USE_DEBUG_NAMES

}  // namespace render
