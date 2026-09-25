#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>

#include "file_io.hpp"
#include "rename.hpp"
#include "verify.hpp"

namespace fs = std::filesystem;

namespace {
using Clock = std::chrono::steady_clock;

void print_duration(const char* label, Clock::time_point start) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - start).count();
    const auto minutes = elapsed / 60000;
    const auto remainder_ms = elapsed % 60000;
    std::cout << label << ": " << minutes << " min "
              << remainder_ms / 1000.0 << " sec\n";
}
}

int main(int argc, char* argv[]) {
    fs::path p(argv[0]);
    if (argc < 2) {
        std::cerr << "Usage: \"" << p.filename().string() << " <input_dir> [--out <output_dir>] [--parallel] [--rename <catalog.bin>] [--verify]\" or \"" << p.filename().string() << " <input_dir> --verify-only\"\n";
        return 1;
    }

    fs::path input_folder = argv[1];
    fs::path output_folder = "./AssetBundles_Decrypted";
    fs::path catalog_path;
    bool custom_out = false, do_parallel = false, do_verify = false, verify_only = false, do_rename = false;
    
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            custom_out = true; output_folder = argv[++i];
        }
        else if (arg == "--parallel")
            do_parallel = true;
        else if (arg == "--rename" && i + 1 < argc) {
            do_rename = true;
            catalog_path = argv[++i];
        }
        else if (arg == "--verify")
            do_verify = true;
        else if (arg == "--verify-only")
            verify_only = true;
        else {
            std::cerr << "Unknown option: " << arg << "\n";
            return 1;
        }
    }

    if (!fs::exists(input_folder) || !fs::is_directory(input_folder)) {
        std::cerr << "Input folder does not exist or is not a directory.\n";
        return 1;
    }
    
    if (verify_only && (custom_out || do_parallel || do_rename || do_verify)) {
        std::cerr << "Can't use --verify-only with other options\n";
        return 1;
    }
    
    auto start_time = Clock::now();
    
    if (verify_only) {
        std::cout << "Verifying files... (this might take a while)\n";
        verify(input_folder);
        print_duration("Verification duration", start_time);
        return 0;
    }

    BundleNameMap rename_map;
    if (do_rename && !load_bundle_name_map(catalog_path, rename_map))
        return 1;

    process_directory(input_folder, output_folder, do_parallel, do_rename ? &rename_map : nullptr);
    
    print_duration("Decryption duration", start_time);

    if (do_verify) {
        start_time = Clock::now();
        std::cout << "Verifying output files... (this might take a while)\n";
        verify(output_folder);
        print_duration("Verification duration", start_time);
    }
    
    return 0;
}
