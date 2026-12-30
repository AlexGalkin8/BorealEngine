#include <engine/render/interface/common.h>

#include <cstdio>
#include <string>


namespace {

class TestObject final : public render::internal::RenderObject
{
public:
	void setGpuDebugName() override { ++updates; }

	int updates = 0;
};

}  // namespace


int main()
{
	TestObject first;
	TestObject second;
	if (first.getID() == 0 || first.getID() == second.getID()) return 1;
	for (const auto* object : { &first, &second })
	{
#ifdef USE_DEBUG_NAMES
		if (object->getName() != "UnnamedRenderObject[id=" + std::to_string(object->getID()) + "]") return 2;
#else
		if (!object->getName().empty()) return 3;
#endif
	}

	int evaluations = 0;
	SET_RENDER_OBJECT_DEBUG_NAME(first, "Resource {}", ++evaluations);
#ifdef USE_DEBUG_NAMES
	if (evaluations != 1 || first.updates != 1 || first.getName() != "Resource 1") return 4;
#else
	if (evaluations != 0 || first.updates != 0 || !first.getName().empty()) return 5;
#endif

	// Explicit names are also used by command list diagnostics.
	second.setName("Direct");
	if (second.getName() != "Direct") return 6;
	std::puts("Render object ID and naming checks passed");
	return 0;
}
