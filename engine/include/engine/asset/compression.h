#pragma once

#include <cstdint>


namespace asset {

// A build policy, not a file format. Each chunk records its actual codec.
enum class ECompressionPolicy
{
	kStore,
	kFast,
	kBalanced,
	kMaximum,
	kAuto,
};

}  // namespace asset
