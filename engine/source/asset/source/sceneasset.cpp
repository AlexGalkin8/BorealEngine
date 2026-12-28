#include <engine/asset/sceneasset.h>

#include "assetfile.hpp"
#include <engine/core/asset/package.h>

#include "../../../third_party/tinygltf/source/json.hpp"

#include <windows.h>


namespace asset {

namespace {

constexpr uint32_t kScene = 4;
constexpr uint32_t kEnvironment = 5;
// Type 6 belonged to the retired imported hierarchy format.
constexpr uint32_t kModel = 7;
constexpr uint32_t kModelSchema = 1;
constexpr uint32_t kSceneSchema = 3;
constexpr uint32_t kEnvironmentSchema = 1;
constexpr size_t kMaxDocument = 64 * 1024 * 1024;

// The CBOR DOM reader can throw for impossible container lengths even in non-throwing
// mode. Reject these and invalid UTF-8 before a document reaches the editor or loader.
class DocumentValidator final : public nlohmann::json_sax<nlohmann::json>
{
public:
	explicit DocumentValidator(size_t bytes)
		: bytes_(bytes)
	{}

	bool null() override { return true; }
	bool boolean(bool) override { return true; }
	bool number_integer(number_integer_t) override { return true; }
	bool number_unsigned(number_unsigned_t) override { return true; }
	bool number_float(number_float_t, const string_t&) override { return true; }
	bool binary(binary_t&) override { return true; }
	bool string(string_t& value) override
	{
		return value.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0) > 0;
	}
	bool key(string_t& value) override { return string(value); }
	bool start_object(size_t count) override { return enter(count); }
	bool start_array(size_t count) override { return enter(count); }
	bool end_object() override { return leave(); }
	bool end_array() override { return leave(); }
	bool parse_error(size_t, const std::string&, const nlohmann::json::exception&) override { return false; }

private:
	bool enter(size_t count)
	{
		// Indefinite-length CBOR containers report size_t(-1).
		return (count == size_t(-1) || count <= bytes_) && ++depth_ <= 256;
	}

	bool leave()
	{
		--depth_;
		return true;
	}

private:
	size_t bytes_;
	size_t depth_ = 0;
};


struct Dimensions
{
	uint32_t width;
	uint32_t height;
};


bool validDimensions(Dimensions size)
{
	return size.width && size.height && size.width <= 16384 && size.height <= 16384 &&
		uint64_t(size.width) * size.height <= 64 * 1024 * 1024;
}


bool openProduct(file::Reader& reader, const std::filesystem::path& path, uint32_t type, size_t count)
{
	const auto schema = type == kScene ? kSceneSchema : (type == kModel ? kModelSchema : kEnvironmentSchema);
	if (!reader.open(path, type, schema, type == kScene ? 1 : 0) || reader.version() != 2 || reader.id().sub_id || reader.chunks().size() != count)
	{
		return false;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const auto& chunk = reader.chunks()[i];
		if (chunk.type != i + 1 || chunk.index || chunk.flags != file::EChunkFlags::kNone) return false;
	}
	return true;
}


bool openEnvironment(file::Reader& reader, const std::filesystem::path& path, Dimensions& size)
{
	return openProduct(reader, path, kEnvironment, 2) && reader.read(0, std::as_writable_bytes(std::span(&size, 1))) &&
		validDimensions(size) && reader.chunks()[1].size == size_t(size.width) * size.height * 4 * sizeof(float);
}

}  // namespace


std::filesystem::path sceneRelativePath(const std::filesystem::path& root, const std::filesystem::path& name)
{
	namespace fs = std::filesystem;
	const auto flat = fs::path("scenes") / (name.wstring() + L".bscene");
	const auto nested = flat.parent_path() / name / flat.filename();
	if (Package::required(root))
	{
		const auto package = Package::open(root / kPackageName);
		if (package && !package->entries().contains(flat) && package->entries().contains(nested)) return nested;
	}
	else
	{
		std::error_code error;
		if (!fs::is_regular_file(root / flat, error) && fs::is_regular_file(root / nested, error)) return nested;
	}
	return flat;
}


std::optional<AssetId> inspectSceneAsset(const std::filesystem::path& path)
{
	file::Reader reader;
	if (!openProduct(reader, path, kScene, 1) || reader.chunks()[0].size > kMaxDocument) return {};
	return reader.id();
}


static std::optional<ObjectDocument> readDocument(const std::filesystem::path& path, uint32_t type)
{
	file::Reader reader;
	if (!openProduct(reader, path, type, 1) || reader.chunks()[0].size > kMaxDocument) return {};
	ObjectDocument scene{ reader.id(), {}, reader.schema() };
	scene.document.resize(reader.chunks()[0].size);
	if (!reader.read(0, std::as_writable_bytes(std::span(scene.document)))) return {};
	DocumentValidator validator(scene.document.size());
	if (!nlohmann::json::sax_parse(scene.document, &validator, nlohmann::json::input_format_t::cbor)) return {};
	return scene;
}


std::optional<SceneAsset> readSceneAsset(const std::filesystem::path& path)
{
	return readDocument(path, kScene);
}


std::optional<AssetId> inspectModelAsset(const std::filesystem::path& path)
{
	file::Reader reader;
	if (!openProduct(reader, path, kModel, 1) || reader.chunks()[0].size > kMaxDocument) return {};
	return reader.id();
}


std::optional<ObjectDocument> readModelAsset(const std::filesystem::path& path)
{
	return readDocument(path, kModel);
}


bool writeModelAsset(const std::filesystem::path& path, AssetId id, std::span<const uint8_t> document)
{
	if (_wcsicmp(path.extension().c_str(), L".bmodel") || id.sub_id || !id.isValid() ||
		document.empty() || document.size() > kMaxDocument) return false;
	const file::Block block{ 1, 0, std::as_bytes(document), ECompressionPolicy::kMaximum };
	return file::write(path, id, kModel, kModelSchema, std::span(&block, 1));
}


bool writeSceneAsset(const std::filesystem::path& path, AssetId id, std::span<const uint8_t> document, ECompressionPolicy policy)
{
	if (_wcsicmp(path.extension().c_str(), L".bscene") || id.sub_id || document.size() > kMaxDocument) return false;
	const file::Block block{ 1, 0, std::as_bytes(document), policy };
	return file::write(path, id, kScene, kSceneSchema, std::span(&block, 1));
}


std::optional<AssetId> inspectEnvironmentAsset(const std::filesystem::path& path)
{
	file::Reader reader;
	Dimensions size{};
	if (!openEnvironment(reader, path, size)) return {};
	return reader.id();
}


LoadedHdrImage loadEnvironmentImage(const std::string& path)
{
	const auto product = assetPath(path);
	if (!isCookedTexture(product)) return loadHdrImage(path);
	file::Reader reader;
	Dimensions size{};
	if (!openEnvironment(reader, product, size)) return {};
	LoadedHdrImage image{ size.width, size.height, {} };
	image.pixels.resize(size_t(size.width) * size.height * 4);
	if (!reader.read(1, std::as_writable_bytes(std::span(image.pixels)))) return {};
	return image;
}


bool writeEnvironmentAsset(const std::filesystem::path& path, AssetId id, const LoadedHdrImage& image, ECompressionPolicy policy)
{
	const Dimensions size{ image.width, image.height };
	if (_wcsicmp(path.extension().c_str(), L".btex") || id.sub_id || !validDimensions(size) ||
		image.pixels.size() != size_t(size.width) * size.height * 4) return false;
	const file::Block blocks[] = {
		{ 1, 0, std::as_bytes(std::span(&size, 1)) },
		{ 2, 0, std::as_bytes(std::span(image.pixels)), policy },
	};
	return file::write(path, id, kEnvironment, kEnvironmentSchema, blocks);
}

}  // namespace asset
