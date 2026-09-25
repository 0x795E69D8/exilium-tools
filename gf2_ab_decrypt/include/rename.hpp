#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <stdexcept>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

using BundleNameMap = std::map<std::string, std::string>;

bool load_bundle_name_map(const std::filesystem::path& catalog_path, BundleNameMap& mapping);
std::string resolve_bundle_filename(const std::vector<uint8_t>& bundle, const BundleNameMap& mapping);
