#pragma once

#include "win32handle.hpp"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>


namespace editor {

class LevelPackager
{
public:
	explicit LevelPackager(const std::filesystem::path& project);

	LevelPackager(const LevelPackager&) = delete;
	LevelPackager& operator=(const LevelPackager&) = delete;

	bool isAvailable() const;
	bool isRunning() const;
	bool hasPackage() const;
	bool hasLog() const;
	const std::string& getStatus() const;

	void start(std::string_view startup_level, std::span<const std::string> levels = {});
	void update();
	void openPackageFolder();
	void openLog();
	void runPackage();

private:
	void launchBuild(const std::filesystem::path& msbuild);

private:
	std::filesystem::path project_directory_;
	std::filesystem::path solution_;
	std::filesystem::path executable_name_;
	std::filesystem::path package_directory_;
	std::filesystem::path relative_log_path_;
	std::wstring level_name_;
	std::wstring scene_list_;
	std::string status_;
	Win32Handle process_;
	Win32Handle discovery_output_;
	bool succeeded_ = false;
};

} // namespace editor
