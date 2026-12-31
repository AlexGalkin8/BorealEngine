// CPU only. Model Direct queue progress independently of submission.
#include "../../source/render/source/interface/submissionretirement.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <utility>


namespace {

using render::FenceValue;


struct Device
{
	bool isDirectQueueComplete(FenceValue fence) const { return fence <= completed; }

	FenceValue completed = 0;
};


struct Lifetime
{
	bool matches(FenceValue expected, bool destroyed) const
	{
		return fence == expected && marks == (expected ? 1u : 0u) && releases == (destroyed ? 1u : 0u);
	}

	FenceValue fence = 0;
	unsigned marks = 0;
	unsigned releases = 0;
};


class Scene final
{
public:
	explicit Scene(Lifetime& lifetime)
		: lifetime_(lifetime)
	{
	}

	~Scene() { ++lifetime_.releases; }

	void markRetired(FenceValue fence)
	{
		lifetime_.fence = fence;
		++lifetime_.marks;
	}

private:
	Lifetime& lifetime_;
};

}  // namespace


int main()
{
	Device device;
	Lifetime first, second, third, fourth;
	std::array<Lifetime, 32> replacements{};
	render::SubmissionRetirement<std::unique_ptr<Scene>> retired;
	retired.retire(nullptr);
	retired.retire(std::make_unique<Scene>(first));
	retired.retire(std::make_unique<Scene>(second));
	retired.recordSubmission(device, 0);
	if (retired.lastSubmission() || !first.matches(0, false) || !second.matches(0, false)) return 1;

	retired.recordSubmission(device, 3);
	if (retired.lastSubmission() != 3 || !first.matches(3, false) || !second.matches(3, false)) return 2;
	retired.retire(std::make_unique<Scene>(third));
	device.completed = 2;
	retired.recordSubmission(device, 7);
	if (retired.lastSubmission() != 7 || !first.matches(3, false) || !second.matches(3, false) || !third.matches(7, false)) return 3;

	// A zero fence still collects completed work, but must leave the new owner untagged.
	retired.retire(std::make_unique<Scene>(fourth));
	device.completed = 3;
	retired.recordSubmission(device, 0);
	if (retired.lastSubmission() != 7 || !first.matches(3, true) || !second.matches(3, true)) return 4;
	if (!third.matches(7, false) || !fourth.matches(0, false)) return 5;
	device.completed = 8;
	retired.recordSubmission(device, 8);
	if (retired.lastSubmission() != 8 || !third.matches(7, true) || !fourth.matches(8, true)) return 6;

	// Replace scenes faster than the queue drains, keeping two submissions in flight.
	std::unique_ptr<Scene> current;
	for (size_t i = 0; i < replacements.size(); ++i)
	{
		retired.retire(std::exchange(current, std::make_unique<Scene>(replacements[i])));
		device.completed = 8 + i;
		retired.recordSubmission(device, 10 + i);
		if (!replacements[i].matches(0, false)) return 7;
		for (size_t j = 0; j < i; ++j)
		{
			if (!replacements[j].matches(11 + j, 11 + j <= device.completed)) return 8;
		}
	}
	retired.retire(std::move(current));
	device.completed = 10 + replacements.size();
	retired.recordSubmission(device, device.completed);
	for (size_t i = 0; i < replacements.size(); ++i)
	{
		if (!replacements[i].matches(11 + i, true)) return 9;
	}
	return 0;
}
