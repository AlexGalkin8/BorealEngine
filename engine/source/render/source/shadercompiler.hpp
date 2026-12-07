#pragma once

#include "interface/common.h"
#include "interface/pipelinestatedesc.hpp"

#include <filesystem>
#include <span>
#include <string>
#include <vector>


namespace render {

class IShaderReflection
{
public:
	virtual ~IShaderReflection() = default;
};

struct ShaderCompileOptions
{
	bool hot_reload = false;
	std::vector<std::filesystem::path>* dependencies = nullptr;
};

class IShaderCompiler
{
public:
	virtual std::unique_ptr<IShader> compile(
		EShaderType type,
		const std::string& source,
		std::wstring_view entry_point,
		std::span<const ShaderDefine> defines,
		ShaderCompileOptions options = {}) const = 0;

	virtual ~IShaderCompiler();

protected:
	IShaderCompiler(bool generate_debug_info);

protected:
	bool generate_debug_info_;
};

}  // namespace render
