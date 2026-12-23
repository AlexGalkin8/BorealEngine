#pragma once

#include "interface/common.h"

#include <vector>
#include <memory>


namespace render {

class IShader : public internal::RenderObject
{
public:
	explicit IShader(std::vector<uint8_t>&& bytecode);
	~IShader();

	const uint8_t* getBytecodeData() const { return shader_bytecode.data(); }
	const size_t getBytecodeSize() const { return shader_bytecode.size(); }

	bool empty() const { return shader_bytecode.empty(); }

private:
	void setGpuDebugName() override;

private:
	std::vector<uint8_t> shader_bytecode;
};

}  // namespace render
