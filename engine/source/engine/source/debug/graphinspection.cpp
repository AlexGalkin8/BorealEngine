#include "graphinspection.hpp"
#include "passcontrols.hpp"
#include "passprofile.hpp"

#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/buffer.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <format>
#include <set>


namespace engine {

namespace {

constexpr ImU32 kQueueColors[] = { IM_COL32(78, 172, 246, 255), IM_COL32(79, 206, 162, 255), IM_COL32(236, 182, 85, 255) };

double milliseconds(std::chrono::steady_clock::duration duration)
{
	return std::chrono::duration<double, std::milli>(duration).count();
}


void interval(float start, float end, ImU32 color)
{
	const ImVec2 pos = ImGui::GetCursorScreenPos();
	const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
	const float height = ImGui::GetTextLineHeight();
	auto& draw = *ImGui::GetWindowDrawList();
	draw.AddRectFilled(pos, { pos.x + width, pos.y + height }, IM_COL32(37, 44, 51, 255), 2.f);
	const float left = pos.x + width * std::clamp(start, 0.f, 1.f);
	draw.AddRectFilled({ left, pos.y }, { std::max(left + 1.f, pos.x + width * std::clamp(end, 0.f, 1.f)), pos.y + height }, color, 2.f);
	ImGui::Dummy({ width, height });
}


bool table(const char* name, std::initializer_list<const char*> headers)
{
	if (!ImGui::BeginTable(name, static_cast<int>(headers.size()), ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg |
		ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV)) return false;
	ImGui::TableSetupScrollFreeze(0, 1);
	size_t index = 0;
	for (const auto* title : headers) ImGui::TableSetupColumn(title, ImGuiTableColumnFlags_WidthStretch, index++ ? 1.f : 2.4f);
	ImGui::TableHeadersRow();
	return true;
}


#ifdef BOREAL_PROFILING
void shaderRow(const char* label, const std::string& value)
{
	ImGui::TableNextRow();
	ImGui::TableNextColumn();
	ImGui::TextColored({ .68f,.76f,.85f,1.f }, "%s", label);
	ImGui::TableNextColumn();
	ImGui::TextWrapped("%s", value.c_str());
}
#endif

}  // namespace


void drawGraphSchedule(const render::GraphRecording& graph)
{
	using Clock = render::CommandRecording::Clock;
	auto first = Clock::time_point::max();
	auto last = Clock::time_point::min();
	for (const auto& node : graph.nodes)
		for (const auto& lane : node.recordings)
		{
			first = std::min(first, lane.begin);
			last = std::max(last, lane.end);
		}
	if (last <= first)
	{
		ImGui::TextDisabled("Waiting for recorded CPU work.");
		return;
	}
	const double span = milliseconds(last - first);
	ImGui::TextWrapped("CPU recording %.3f ms   |   Waits refer to compiled schedule slots. They do not measure GPU stalls.", span);
	if (!table("Schedule", { "Slot / pass", "Thread", "CPU span", "CPU ms", "Queue", "Wait for", "Signal" })) return;
	for (const auto& node : graph.nodes)
	{
		for (const auto& lane : node.recordings)
		{
			const size_t q = static_cast<size_t>(node.queue);
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::Text("%03zu  %s", node.schedule_position + 1, node.name.c_str());
			ImGui::TableSetColumnIndex(1);
			ImGui::TextUnformatted(lane.thread.c_str());
			ImGui::TableSetColumnIndex(2);
			interval(float(milliseconds(lane.begin - first) / span), float(milliseconds(lane.end - first) / span), kQueueColors[q]);
			ImGui::SetItemTooltip("%.3f - %.3f ms", milliseconds(lane.begin - first), milliseconds(lane.end - first));
			ImGui::TableSetColumnIndex(3);
			ImGui::Text("%.3f", milliseconds(lane.end - lane.begin));
			ImGui::TableSetColumnIndex(4);
			ImGui::TextUnformatted(kGraphQueues[q]);
			ImGui::TableSetColumnIndex(5);
			for (size_t i = 0; i < node.waits.size(); ++i)
				if (node.waits[i]) ImGui::Text("%s #%zu", kGraphQueues[i], node.waits[i]);
			ImGui::TableSetColumnIndex(6);
			if (node.signal) ImGui::TextUnformatted("Yes");
		}
	}
	ImGui::EndTable();
}


namespace {

const char* shaderStage(const std::string& profile)
{
	if (profile.starts_with("vs_")) return "Vertex";
	if (profile.starts_with("ps_")) return "Pixel";
	if (profile.starts_with("cs_")) return "Compute";
	return "Other";
}


std::string shortSource(const std::string& source)
{
	return source.substr(source.find_last_of("/\\") + 1);
}


void drawShaderSlots(const render::GraphRecording::Node& node)
{
	ImGui::TextDisabled("DXIL declarations by shader stage. Slots can be rebound between draws.");
	std::set<std::string_view> stages;
	for (const auto& lane : node.recordings)
		for (const auto& binding : lane.shaders) stages.emplace(shaderStage(binding.shader->profile));
	if (stages.empty())
	{
		ImGui::TextDisabled("No shader bindings recorded for this pass.");
		return;
	}
	std::string_view selected = *stages.begin();
	if (stages.size() > 1)
	{
		auto* storage = ImGui::GetStateStorage();
		const auto key = ImGui::GetID("Resource stage");
		constexpr const char* names[] = { "Vertex", "Pixel", "Compute", "Other" };
		const int current = storage->GetInt(key);
		selected = stages.contains(names[current]) ? names[current] : *stages.begin();
		bool first = true;
		for (int i = 0; i < 4; ++i)
		{
			if (!stages.contains(names[i])) continue;
			if (!first) ImGui::SameLine();
			if (ImGui::RadioButton(names[i], selected == names[i]))
			{
				selected = names[i];
				storage->SetInt(key, i);
			}
			first = false;
		}
	}
	std::set<uint64_t> seen;
	for (const auto& lane : node.recordings)
		for (const auto& binding : lane.shaders)
		{
			const auto& s = *binding.shader;
			if (selected != shaderStage(s.profile) || !seen.insert(s.bytecode_id).second) continue;
			const auto header = std::format("{}   /   {}   /   {}   ({})##{}", shaderStage(s.profile),
				shortSource(s.source), s.entry, s.profile, s.bytecode_id);
			if (!ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) continue;
			if (!s.defines.empty()) ImGui::TextWrapped("%s", s.defines.c_str());
			if (s.slots.empty())
			{
				ImGui::TextDisabled("%s", s.reflected ? "No declared bindings" : "Reflection unavailable");
				continue;
			}
			if (!ImGui::BeginTable(header.c_str(), 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) continue;
			ImGui::TableSetupColumn("Shader resource", 0, 3.f);
			ImGui::TableSetupColumn("Type", 0, 2.f);
			ImGui::TableSetupColumn("Register");
			ImGui::TableSetupColumn("Space");
			ImGui::TableSetupColumn("Count");
			ImGui::TableHeadersRow();
			for (const auto& slot : s.slots)
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(slot.name.c_str());
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(slot.type.c_str());
				ImGui::TableNextColumn();
				ImGui::Text("%c%u", slot.prefix, slot.index);
				ImGui::TableNextColumn();
				ImGui::Text("%u", slot.space);
				ImGui::TableNextColumn();
				if (!slot.count || slot.count == UINT32_MAX) ImGui::TextUnformatted("Unbounded");
				else ImGui::Text("%u", slot.count);
			}
			ImGui::EndTable();
		}
}


const char* textureFormat(render::ETextureFormat format)
{
	switch (format)
	{
	case render::ETextureFormat::kRG8_Unorm: return "RG8_Unorm";
	case render::ETextureFormat::kRGBA8_Unorm: return "RGBA8_Unorm";
	case render::ETextureFormat::kRGBA8_Unorm_Srgb: return "RGBA8_Unorm_Srgb";
	case render::ETextureFormat::kRGBA8_Snorm: return "RGBA8_Snorm";
	case render::ETextureFormat::kRG16_Float: return "RG16_Float";
	case render::ETextureFormat::kRGBA16_Float: return "RGBA16_Float";
	case render::ETextureFormat::kRGBA16_SNorm: return "RGBA16_SNorm";
	case render::ETextureFormat::kRG32_Float: return "RG32_Float";
	case render::ETextureFormat::kRGB32_Float: return "RGB32_Float";
	case render::ETextureFormat::kRGBA32_Float: return "RGBA32_Float";
	case render::ETextureFormat::D16_Unorm: return "D16_Unorm";
	case render::ETextureFormat::D24_Unorm_S8_Uint: return "D24_Unorm_S8_Uint";
	case render::ETextureFormat::D32_Float: return "D32_Float";
	case render::ETextureFormat::kR32_Float: return "R32_Float";
	case render::ETextureFormat::kBC1_Unorm: return "BC1_Unorm";
	case render::ETextureFormat::kBC1_Unorm_Srgb: return "BC1_Unorm_Srgb";
	case render::ETextureFormat::kBC2_Unorm: return "BC2_Unorm";
	case render::ETextureFormat::kBC2_Unorm_Srgb: return "BC2_Unorm_Srgb";
	case render::ETextureFormat::kBC3_Unorm: return "BC3_Unorm";
	case render::ETextureFormat::kBC3_Unorm_Srgb: return "BC3_Unorm_Srgb";
	case render::ETextureFormat::kBC4_Unorm: return "BC4_Unorm";
	case render::ETextureFormat::kBC4_Snorm: return "BC4_Snorm";
	case render::ETextureFormat::kBC5_Unorm: return "BC5_Unorm";
	case render::ETextureFormat::kBC5_Snorm: return "BC5_Snorm";
	case render::ETextureFormat::kBC6H_Uf16: return "BC6H_Uf16";
	case render::ETextureFormat::kBC6H_Sf16: return "BC6H_Sf16";
	case render::ETextureFormat::kBC7_Unorm: return "BC7_Unorm";
	case render::ETextureFormat::kBC7_Unorm_Srgb: return "BC7_Unorm_Srgb";
	case render::ETextureFormat::kR8_Unorm: return "R8_Unorm";
	case render::ETextureFormat::kR8_Uint: return "R8_Uint";
	case render::ETextureFormat::kR16_Uint: return "R16_Uint";
	case render::ETextureFormat::kR16_Float: return "R16_Float";
	case render::ETextureFormat::kRGB10A2_Unorm: return "RGB10A2_Unorm";
	case render::ETextureFormat::kR32_Uint: return "R32_Uint";
	default: return "Unknown";
	}
}


std::string sizeText(size_t bytes, int unit)
{
	constexpr const char* units[] = { "B", "KB", "MB", "GB" };
	int scale = unit ? unit - 1 : 0;
	while (!unit && scale < 3 && bytes >= (size_t(1024) << (10 * scale))) ++scale;
	if (!scale) return std::format("{} B", bytes);
	return std::format("{:.3g} {}", double(bytes) / (size_t(1) << (10 * scale)), units[scale]);
}


const char* stateName(const render::GraphRecording::Access& binding)
{
	using State = render::EResourceState;
	if (!binding.state) return "--";
	switch (*binding.state)
	{
	case State::kCommon: return "Common";
	case State::kRenderTarget: return "RTV";
	case State::kPresent: return "Present";
	case State::kCopyDest: return "Copy dst";
	case State::kCopySrc: return "Copy src";
	case State::kGenericRead: return "Generic read";
	case State::kDepthWrite: return "DSV write";
	case State::kDepthRead: return "DSV read";
	case State::kShaderResource: return "SRV";
	case State::kUnorderedAccess: return "UAV";
	case State::kIndirectArgument: return "Indirect";
	case State::kShaderResourceIndirectArgument: return "SRV + Indirect";
	}
	return "--";
}


const char* bufferType(render::EBufferUsage usage)
{
	using Usage = render::EBufferUsage;
	const auto has = [usage](Usage flag) { return (usage & flag) != Usage(0); };
	if (has(Usage::kConstant)) return "CBV";
	if (has(Usage::kIndex)) return "Index";
	if (has(Usage::kVertex)) return "Vertex";
	if (has(Usage::kStructured)) return "Structured";
	if (has(Usage::kTypedUint32)) return "Uint32";
	if (has(Usage::kRaw)) return "Raw";
	return "Buffer";
}


void resourceHeaders(int group)
{
	struct Header { const char* name; float weight; const char* hint; int group = -1; };
	constexpr Header headers[] = {
		{ "Resource", 2.8f, "Hover for writers, readers and live texture preview." },
		{ "Access", .8f, "How the selected pass uses this resource. R/W means read and write." },
		{ "Type", 1.f, "Texture dimension, buffer type or graph value." },
		{ "Format", 1.65f, "Storage format of the texture.", 0 },
		{ "Mips", .65f, "Number of mip levels.", 0 },
		{ "Stride", .8f, "Bytes per element when declared.", 1 },
		{ "Elements", 1.f, "Buffer capacity divided by element stride.", 1 },
		{ "Size", 1.25f, "Texture dimensions, GPU allocation (including alignment and mips), or requested buffer size." },
		{ "State", 1.05f, "Last state requested inside this pass or the declared entry state. -- means unknown." },
		{ "Storage", 1.f, "Pool: temporary graph resource. External: owned outside the pool. Logical: no GPU allocation." }
	};
	for (const auto& h : headers)
		if (h.group < 0 || h.group == group) ImGui::TableSetupColumn(h.name, ImGuiTableColumnFlags_WidthStretch, h.weight);
	ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
	for (const auto& h : headers)
	{
		if (h.group >= 0 && h.group != group) continue;
		ImGui::TableNextColumn();
		ImGui::TableHeader(h.name);
		ImGui::SetItemTooltip("%s", h.hint);
	}
}

}  // namespace


void drawGraphLinkResource(const render::GraphRecording::Resource& resource,
	const render::GraphRecording::Access& producer, const render::GraphRecording::Access& consumer)
{
	ImGui::SeparatorText(resource.name.c_str());
	ImGui::Text("%s -> %s", stateName(producer), stateName(consumer));
	if (resource.width)
		ImGui::Text("%s   %u x %u", textureFormat(resource.format), resource.width, resource.height);
	else if (resource.bytes) ImGui::TextUnformatted(bufferType(resource.usage));
	if (resource.bytes)
	{
		ImGui::SameLine();
		ImGui::TextDisabled("  %s", sizeText(resource.bytes, 0).c_str());
	}
}


void drawGraphResources(const render::GraphRecording& graph, const render::GraphRecording::Node& selected,
	render::IRenderer& renderer, bool frozen)
{
	auto* storage = ImGui::GetStateStorage();
	const auto stage_key = ImGui::GetID("Stage view");
	bool by_stage = storage->GetBool(stage_key);
	if (ImGui::Checkbox("By shader stage", &by_stage)) storage->SetBool(stage_key, by_stage);
	if (by_stage)
	{
		drawShaderSlots(selected);
		return;
	}
	ImGui::SameLine();
	const auto size_key = ImGui::GetID("Texture size");
	int texture_size = storage->GetInt(size_key);
	ImGui::SetNextItemWidth(120);
	if (ImGui::Combo("Texture size", &texture_size, "Pixels\0GPU memory\0")) storage->SetInt(size_key, texture_size);
	ImGui::SameLine();
	ImGui::SetNextItemWidth(90);
	const auto unit_key = ImGui::GetID("Size units");
	int unit = storage->GetInt(unit_key);
	if (ImGui::Combo("Units", &unit, "Auto\0B\0KB\0MB\0GB\0")) storage->SetInt(unit_key, unit);
	if (selected.accesses.empty())
	{
		ImGui::TextDisabled("No resources recorded for this pass.");
		return;
	}
	constexpr const char* groups[] = { "Textures", "Buffers", "Graph values" };
	for (int group = 0; group < 3; ++group)
	{
		const auto matches = [&](const auto& access)
		{
			const auto& r = graph.resources[access.resource];
			return group == (r.width ? 0 : r.id != render::internal::kInvalidResourceID ? 1 : 2);
		};
		const auto total = std::ranges::count_if(selected.accesses, matches);
		if (!total) continue;
		size_t bytes = 0;
		std::set<render::internal::ResourceID> counted;
		for (const auto& access : selected.accesses)
		{
			const auto& resource = graph.resources[access.resource];
			if (matches(access) && counted.insert(resource.id).second) bytes += resource.bytes;
		}
		ImGui::SeparatorText(std::format("{} ({})   {}", groups[group], total, bytes ? sizeText(bytes, unit) : "").c_str());
		if (!ImGui::BeginTable(groups[group], group == 2 ? 6 : 8, ImGuiTableFlags_Resizable |
			ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) continue;
		resourceHeaders(group);
		for (const auto& binding : selected.accesses)
		{
			if (!matches(binding)) continue;
			const auto& resource = graph.resources[binding.resource];
			const bool physical = resource.id != render::internal::kInvalidResourceID;
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(resource.name.c_str());
			if (ImGui::BeginItemTooltip())
			{
				ImGui::TextUnformatted(resource.name.c_str());
				if (resource.width && resource.transient && !frozen)
				{
					if (const auto* image = renderer.requestGraphThumbnail(resource.name))
						ImGui::Image(reinterpret_cast<ImTextureID>(image), { 320, 180 });
					else ImGui::TextDisabled("Live preview pending or unavailable");
				}
				if (physical) ImGui::Text("State: %s", stateName(binding));
				for (bool writers : { true, false })
				{
					ImGui::SeparatorText(writers ? "Producers" : "Consumers");
					bool found = false;
					for (const auto& node : graph.nodes)
						for (const auto& access : node.accesses)
							if (access.resource == binding.resource && (writers ? access.write : access.read))
							{
								ImGui::Text("%s%s", node.name.c_str(), &node == &selected ? "  (selected)" : "");
								found = true;
							}
					if (!found) ImGui::TextDisabled("--");
				}
				ImGui::EndTooltip();
			}
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(binding.write ? (binding.read ? "R/W" : "Write") : "Read");
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(resource.width ? (resource.cube ? "Cube" : resource.depth > 1 ? "3D" : "2D") :
				physical ? bufferType(resource.usage) : "Value");
			if (resource.width)
			{
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(textureFormat(resource.format));
				ImGui::SetItemTooltip("%s", textureFormat(resource.format));
				ImGui::TableNextColumn();
				ImGui::Text("%u", resource.mips);
			}
			else if (physical)
			{
				const size_t stride = resource.stride ? resource.stride :
					(resource.usage & render::EBufferUsage::kTypedUint32) != render::EBufferUsage(0) ? 4 : 0;
				ImGui::TableNextColumn();
				if (stride) ImGui::Text("%zu B", stride);
				else ImGui::TextDisabled("--");
				ImGui::TableNextColumn();
				if (stride) ImGui::Text("%zu", resource.bytes / stride);
				else ImGui::TextDisabled("--");
			}
			ImGui::TableNextColumn();
			if (resource.width && !texture_size)
			{
				if (!resource.cube && resource.depth > 1) ImGui::Text("%ux%ux%u", resource.width, resource.height, resource.depth);
				else ImGui::Text("%u x %u", resource.width, resource.height);
			}
			else if (resource.width && !resource.bytes) ImGui::TextDisabled("N/A");
			else if (physical)
			{
				ImGui::TextUnformatted(sizeText(resource.bytes, unit).c_str());
				ImGui::SetItemTooltip("%zu bytes", resource.bytes);
			}
			else ImGui::TextDisabled("--");
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(stateName(binding));
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(resource.transient ? "Pool" : physical ? "External" : "Logical");
		}
		ImGui::EndTable();
	}
}


void drawGraphShaders(const render::GraphRecording& graph, const PassControls* pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& status, const render::GraphRecording::Node* selected)
{
#ifdef BOREAL_PROFILING
	std::vector<const render::CommandRecording::Binding*> shaders;
	std::set<uint64_t> seen;
	for (const auto& node : graph.nodes)
	{
		if ((selected && selected != &node) || node.group || (pass && !matchesGraphPass(*pass, settings, status, node.name))) continue;
		for (const auto& lane : node.recordings)
			for (const auto& binding : lane.shaders)
			{
				const auto& [shader, zone] = binding;
				if (pass && pass->pass == Pass::kGpuSorting && node.name == "Forward translucency" &&
					zone != "Sort visible translucent draws") continue;
				if (pass && pass->pass == Pass::kForwardTranslucency && zone == "Sort visible translucent draws") continue;
				if (pass && pass->pass == Pass::kToneMapping && zone != "Tone mapping") continue;
				const auto& s = *shader;
				if (!seen.insert(s.bytecode_id).second) continue;
				shaders.push_back(&binding);
			}
	}
	if (shaders.empty())
	{
		ImGui::TextDisabled("No shader bindings recorded in this frame.");
		return;
	}

	auto* storage = ImGui::GetStateStorage();
	const auto key = ImGui::GetID("Selected shader");
	int current = std::clamp(storage->GetInt(key), 0, int(shaders.size())-1);
	const auto label = [&](int i)
	{
		const auto& s = *shaders[i]->shader;
		return std::format("{}   /   {}   /   {}   [{}]", shaderStage(s.profile), shortSource(s.source), s.entry, i+1);
	};
	ImGui::SetNextItemWidth(-1);
	if (ImGui::BeginCombo("##Shader", label(current).c_str()))
	{
		for (int i = 0; i < int(shaders.size()); ++i)
		{
			const auto& variant = *shaders[i]->shader;
			if (ImGui::Selectable(label(i).c_str(), current == i))
			{
				current = i;
				storage->SetInt(key, i);
			}
			if (!variant.defines.empty()) ImGui::SetItemTooltip("%s", variant.defines.c_str());
		}
		ImGui::EndCombo();
	}
	const auto& s = *shaders[current]->shader;
	const auto beginRows = [](const char* id)
	{
		if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_RowBg)) return false;
		ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed, 164.f);
		ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
		return true;
	};
	if (beginRows("Shader details"))
	{
		shaderRow("Shader", s.source);
		shaderRow("Stage", std::format("{}  /  {}  /  {}", shaderStage(s.profile), s.profile, s.entry));
		if (s.threads[0]) shaderRow("Thread group", std::format("{} x {} x {}", s.threads[0], s.threads[1], s.threads[2]));
		if (!s.defines.empty()) shaderRow("Permutation", s.defines);
		ImGui::EndTable();
	}
	if (!s.reflected) ImGui::TextDisabled("DXC reflection unavailable");
	else if (ImGui::CollapsingHeader("DXC statistics") && beginRows("Compiler metrics"))
	{
		shaderRow("Instructions", std::to_string(s.instructions));
		shaderRow("Texture operations", std::to_string(s.texture_ops));
		shaderRow("Dynamic branches", std::to_string(s.branches));
		shaderRow("Bindings", std::to_string(s.resources));
		shaderRow("Constant buffers", std::to_string(s.constant_buffers));
		ImGui::EndTable();
	}
#else
	ImGui::TextDisabled("Shader diagnostics require profiling.");
#endif
}

#ifdef BOREAL_PROFILING

static void resolveFrame(PassMapFrameSnapshot& frame)
{
	if (!frame.graph.gpu || frame.timings_ready) return;
	if (const auto* snapshot = frame.graph.gpu->tryRead())
	{
		updatePassMapGpuTimings(frame.gpu_timings, *snapshot, frame.graph.settings, frame.statuses);
		frame.timings_ready = true;
	}
}


void collectInspectionFrame(PassMapFrameState& state, const render::IRenderer& renderer)
{
	if (state.baseline) resolveFrame(*state.baseline);
	if (state.frozen)
	{
		resolveFrame(*state.frozen);
		return;
	}
	const auto& graph = renderer.getPassMapFrameGraph();
	if (!graph.frame_id || (!state.history.empty() && state.history.back().graph.frame_id == graph.frame_id)) return;
	auto& sample = state.history.emplace_back(renderer.getPassFrameStatus(), renderer.getPassMapResourceInfos(), graph);
	const auto cpu = core::CpuTimeline::getLatestFrame();
	if (cpu && cpu->number == graph.frame_id) sample.cpu = cpu;
	if (state.history.size() > 32) state.history.pop_front();
}


static double cpuDuration(const PassMapFrameSnapshot& frame)
{
	return frame.cpu ? milliseconds(frame.cpu->end - frame.cpu->begin) : 0;
}


static void drawComparison(PassMapFrameSnapshot& current, PassMapFrameSnapshot& baseline)
{
	resolveFrame(current);
	resolveFrame(baseline);
	ImGui::TextDisabled("A #%llu   B #%llu", static_cast<unsigned long long>(baseline.graph.frame_id),
		static_cast<unsigned long long>(current.graph.frame_id));
	if (baseline.cpu && current.cpu)
	{
		ImGui::SameLine();
		ImGui::Text("CPU %+.2f ms", cpuDuration(current) - cpuDuration(baseline));
	}
	if (!baseline.timings_ready || !current.timings_ready)
	{
		ImGui::TextDisabled("GPU comparison requires completed queries in both frames.");
		return;
	}
	const auto totals = [](const auto& frame)
	{
		std::array<double, 3> sums{};
		if (frame.graph.recording.list_timings)
			for (const auto& list : *frame.graph.recording.list_timings)
			{
				auto& sum = sums[static_cast<size_t>(list.queue)];
				if (sum >= 0) sum = list.milliseconds < 0 ? -1 : sum + list.milliseconds;
			}
		return sums;
	};
	const auto a = totals(baseline);
	const auto b = totals(current);
	for (size_t i = 0; i < a.size(); ++i)
	{
		if (a[i] < 0 || b[i] < 0 || (a[i] == 0 && b[i] == 0)) continue;
		ImGui::SameLine();
		ImGui::Text("%s %+.3f ms", kGraphQueues[i], b[i] - a[i]);
	}
}


void drawFrameSelection(PassMapFrameState& state, bool graph_toolbar)
{
	if (state.history.empty() && !state.frozen) return;
	ImGui::PushID("Shared selection");
	if (!graph_toolbar)
	{
		if (ImGui::SmallButton(state.frozen ? "Resume all" : "Freeze all"))
		{
			if (state.frozen) state.frozen.reset();
			else state.frozen = state.history.back();
		}
		ImGui::SameLine();
	}
	ImGui::SetNextItemWidth(140.f);
	const auto label = state.frozen ? std::format("Frame #{}", state.frozen->graph.frame_id) : std::string("Live");
	if (ImGui::BeginCombo("##Frame", label.c_str()))
	{
		if (ImGui::Selectable("Live", !state.frozen)) state.frozen.reset();
		for (auto it = state.history.rbegin(); it != state.history.rend(); ++it)
		{
			const auto name = it->cpu ? std::format("#{}   {:.2f} ms", it->graph.frame_id, cpuDuration(*it)) :
				std::format("#{}   GPU only", it->graph.frame_id);
			if (ImGui::Selectable(name.c_str(), state.frozen && state.frozen->graph.frame_id == it->graph.frame_id)) state.frozen = *it;
		}
		ImGui::EndCombo();
	}
	ImGui::SetItemTooltip("Shared by Render Graph, CPU Map and Profile Stats / Inspection.");
	if (!state.history.empty() || state.frozen)
	{
		auto& current = state.frozen ? *state.frozen : state.history.back();
		ImGui::SameLine();
		if (ImGui::SmallButton("Set A")) state.baseline = current;
		if (state.baseline)
		{
			ImGui::SameLine();
			if (ImGui::SmallButton("Clear A")) state.baseline.reset();
			else
			{
				auto* comparison = &current;
				if (!state.frozen)
				{
					for (auto it = state.history.rbegin(); it != state.history.rend(); ++it)
					{
						if (!it->graph.gpu || !it->graph.gpu->tryRead()) continue;
						comparison = &*it;
						break;
					}
				}
				drawComparison(*comparison, *state.baseline);
			}
		}
	}
	ImGui::PopID();
}


void drawThreadActivity(const core::CpuTimeline::Frame& frame, const core::CpuTimeline::Frame* baseline)
{
	const auto span = milliseconds(frame.end - frame.begin);
	if (span <= 0) return;
	ImGui::Text("CPU #%llu   %.2f ms%s", static_cast<unsigned long long>(frame.number), span, frame.truncated ? " (truncated)" : "");
	ImGui::SetItemTooltip("Instrumented intervals include waits. White markers indicate explicit waits. Rows can overlap.");
	const auto coverage = [](const auto& track)
	{
		auto end = core::CpuTimeline::Clock::time_point::min();
		double total = 0;
		for (const auto& zone : track.zones)
		{
			if (zone.end <= end) continue;
			total += milliseconds(zone.end - std::max(end, zone.begin));
			end = zone.end;
		}
		return total;
	};
	const float label_width = ImGui::CalcTextSize("GPU Submission Thread  ").x;
	for (const auto& track : frame.tracks)
	{
		if (track.zones.empty()) continue;
		ImGui::TextUnformatted(track.name.c_str());
		ImGui::SameLine(label_width);
		const double elapsed = coverage(track);
		ImGui::Text("%.2f ms", elapsed);
		if (baseline)
		{
			const auto ref = std::ranges::find(baseline->tracks, track.thread_id, &core::CpuTimeline::Track::thread_id);
			if (ref != baseline->tracks.end())
			{
				ImGui::SameLine();
				ImGui::TextDisabled("%+.2f", elapsed - coverage(*ref));
			}
		}
		ImGui::SameLine(label_width + ImGui::CalcTextSize("000.00 ms  +000.00   ").x);
		const auto pos = ImGui::GetCursorScreenPos();
		const float w = std::max(1.f, ImGui::GetContentRegionAvail().x);
		const float h = ImGui::GetTextLineHeight();
		auto& draw = *ImGui::GetWindowDrawList();
		draw.AddRectFilled(pos, { pos.x + w, pos.y + h }, IM_COL32(35, 43, 50, 255));
		const core::CpuTimeline::Zone* hover = nullptr;
		for (const auto& zone : track.zones)
		{
			const bool wait = zone.kind == core::CpuTimeline::EZoneKind::kJobWait || zone.name.starts_with("Wait ");
			const float x = pos.x + float(milliseconds(zone.begin - frame.begin) / span) * w;
			const float right = std::max(x + 1, pos.x + float(milliseconds(zone.end - frame.begin) / span) * w);
			const ImVec2 a{ x, pos.y + (wait ? h * .65f : 0.f) };
			const ImVec2 b{ right, pos.y + h };
			draw.AddRectFilled(a, b, wait ? IM_COL32_WHITE : kQueueColors[zone.depth % 3]);
			if (ImGui::IsMouseHoveringRect(a, b)) hover = &zone;
		}
		ImGui::Dummy({ w, h });
		if (hover && ImGui::IsItemHovered()) ImGui::SetTooltip("%s   %.3f ms", hover->name.c_str(), milliseconds(hover->end - hover->begin));
	}
}
#endif

}  // namespace engine
