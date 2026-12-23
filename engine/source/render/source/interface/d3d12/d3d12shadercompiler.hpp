#pragma once

#include "shadercompiler.hpp"

#include <filesystem>
#include <string>
#include <memory>
#include <vector>


namespace render {

class D3D12ShaderCompiler final : public IShaderCompiler
{
public:
	static std::unique_ptr<D3D12ShaderCompiler> create(bool generate_debug_info, const std::filesystem::path& project_shaders = {});

	std::unique_ptr<IShader> compile(
		EShaderType type,
		const std::string& source,
		std::wstring_view entry_point,
		std::span<const ShaderDefine> defines,
		ShaderCompileOptions options = {}) const override;

#ifndef BOREAL_DEPLOY
	bool canReloadShaders() const override;
#endif

	~D3D12ShaderCompiler() override;

private:
	struct DxcState;

	D3D12ShaderCompiler(std::unique_ptr<DxcState> state, bool generate_debug_info);
	std::unique_ptr<IShader> compileShader(EShaderType type, const std::string& source, std::wstring_view entry_point,
		std::span<const ShaderDefine> defines, ShaderCompileOptions options, std::string& error) const;

private:
	std::unique_ptr<DxcState> state_;
};

}  // namespace render
