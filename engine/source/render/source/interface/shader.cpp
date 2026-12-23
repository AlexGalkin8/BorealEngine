#include "shader.hpp"
#include <utility>


namespace render {

IShader::IShader(std::vector<uint8_t>&& bytecode)
	: shader_bytecode(std::move(bytecode))
{
}


IShader::~IShader()
{
}

void IShader::setGpuDebugName()
{

}

}  // namespace render