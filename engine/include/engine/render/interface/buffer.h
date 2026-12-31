#pragma once

#include "common.h"

#include <cstdint>


namespace render {


enum class EBufferUsage : uint32_t
{
	kVertex = 1 << 0,
	kIndex = 1 << 1,
	kConstant = 1 << 2,
	kStructured = 1 << 3,
	kRaw = 1 << 4,
	kUnorderedAccess = 1 << 5,
	// Required for CPU writes to vertex and index buffers.
	kCpuWrite = 1 << 6,
	kTypedUint32 = 1 << 7,
	kCpuRead = 1 << 8,
	// CPU-written source for copy commands. Each copied range must be initialized before use.
	kCopyUpload = 1 << 9,
	// Exclusive GPU-only result buffers. Only a top-level structure has a shader view.
	kBottomLevelAS = 1 << 10,
	kTopLevelAS = 1 << 11,
};
ENUM_CLASS_BITWISE_OPERATORS(EBufferUsage);


constexpr bool isAccelerationStructure(EBufferUsage usage)
{
	return (usage & (EBufferUsage::kBottomLevelAS | EBufferUsage::kTopLevelAS)) != EBufferUsage{};
}


class IBuffer : public internal::IResource
{
public:
	struct Desc
	{
		size_t       size = 0;
		uint32_t     alignment = 0;
		uint32_t     stride = 0;
		EBufferUsage usage = EBufferUsage::kVertex;

		bool operator==(const Desc&) const = default;
	};

public:
	const Desc& getDesc() const { return desc_; }

	virtual void upload(const void* data, size_t size, size_t offset = 0) = 0;
	// Reads a CPU readback buffer after the caller observes completion of its GPU copy.
	virtual bool read(void* data, size_t size) const = 0;

	virtual ~IBuffer();

protected:
	IBuffer(const Desc& desc);

protected:
	const Desc desc_;
};

}  // namespace render
