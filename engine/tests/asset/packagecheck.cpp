#include <engine/core/asset/package.h>

#include <algorithm>
#include <cstdio>
#include <random>


namespace fs = std::filesystem;

int wmain(int argc, wchar_t* argv[])
{
	if (argc != 3) return 1;
	const fs::path source(argv[1]);
	const fs::path output(argv[2]);
	for (const bool encrypted : { false, true })
	{
		const auto root = output / (encrypted ? "encrypted" : "plain");
		fs::create_directories(root);
		const auto path = root / asset::kPackageName;
		if (!asset::Package::create(source, path, encrypted)) return 1;
		const auto package = asset::Package::open(path);
		if (!package || package->entries().empty()) return 1;
		std::mt19937 random(42);
		size_t files = 0;
		for (const auto& entry : fs::recursive_directory_iterator(source))
		{
			if (!entry.is_regular_file()) continue;
			++files;
			const auto relative = entry.path().lexically_relative(source);
			asset::AssetInput packed(path / relative);
			if (packed.size() != static_cast<std::streamoff>(entry.file_size())) return 1;
			std::vector<char> bytes(static_cast<size_t>(packed.size()));
			std::ifstream input(entry.path(), std::ios::binary);
			if (!input.read(bytes.data(), bytes.size())) return 1;
			std::vector<char> actual(bytes.size());
			if (!packed.read(actual.data(), actual.size()) || bytes != actual || packed.read(actual.data(), 1)) return 1;
			for (int i = 0; i < 32; ++i)
			{
				const size_t offset = random() % bytes.size();
				const auto count = std::min<size_t>(bytes.size() - offset, 1 + random() % 300000);
				packed.seekg(offset);
				if (!packed.read(actual.data(), count) || !std::equal(actual.begin(), actual.begin() + count, bytes.begin() + offset)) return 1;
			}
		}
		if (files != package->entries().size()) return 1;
		std::printf("%s: %zu products byte-identical, %zu random reads passed.\n", encrypted ? "Encrypted" : "Plain", files, files * 32);
	}
	return 0;
}
