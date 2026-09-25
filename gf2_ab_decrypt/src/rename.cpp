#include "rename.hpp"


namespace {
using Bytes = std::vector<uint8_t>;
constexpr uint32_t NIL = 0xffffffffu;
constexpr uint32_t NIL_MINUS_ONE = 0xfffffffeu;

struct Reader {
    const Bytes& b;
    uint32_t u32(size_t p) const {
        if (p + 4 > b.size()) throw std::runtime_error("unexpected end of catalog");
        return uint32_t(b[p]) | (uint32_t(b[p + 1]) << 8) |
               (uint32_t(b[p + 2]) << 16) | (uint32_t(b[p + 3]) << 24);
    }
    int32_t i32(size_t p) const { return static_cast<int32_t>(u32(p)); }
    std::vector<uint32_t> offsets(uint32_t encoded) const {
        if (encoded == NIL) return {};
        if (encoded < 4) throw std::runtime_error("invalid catalog offset array");
        int32_t bytes = i32(encoded - 4);
        if (bytes < 0 || bytes % 4 || size_t(encoded) + size_t(bytes) > b.size())
            throw std::runtime_error("invalid catalog offset array size");
        std::vector<uint32_t> out;
        for (int32_t i = 0; i < bytes; i += 4) out.push_back(u32(encoded + i));
        return out;
    }
};

static std::string normalize(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    auto slash = s.find_last_of('/');
    if (slash != std::string::npos) s = s.substr(slash + 1);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

class Catalog {
public:
    explicit Catalog(Bytes data) : data_(std::move(data)), r{data_} {
        version_ = r.i32(4);
        if (version_ < 1 || version_ > 3) throw std::runtime_error("unsupported Addressables catalog version");
        keys_ = r.u32(8);
    }

    std::map<std::string, std::string> bundle_map() {
        std::map<std::string, std::string> result;
        if (keys_ == NIL) return result;
        if (keys_ < 4) throw std::runtime_error("invalid catalog key table");
        int32_t byte_size = r.i32(keys_ - 4);
        if (byte_size < 0 || byte_size % 8 || size_t(keys_) + size_t(byte_size) > data_.size())
            throw std::runtime_error("invalid catalog key table size");

        for (int32_t p = 0; p < byte_size; p += 8) {
            uint32_t key_object = r.u32(keys_ + p);
            uint32_t locations = r.u32(keys_ + p + 4);
            std::string key = object_string(key_object);
            if (key.empty() || key.size() < 7 || key.substr(key.size() - 7) != ".bundle") continue;
            for (uint32_t loc : r.offsets(locations)) {
                uint32_t internal_id = r.u32(loc + 4);
                std::string canonical = encoded_string(internal_id, '/');
                while (!canonical.empty() && (canonical.front() == '/' || canonical.front() == '\\')) canonical.erase(canonical.begin());
                uint32_t object_data = r.u32(loc + 20);
                std::string bundle_name = bundle_options_name(object_data);
                if (!bundle_name.empty() && !canonical.empty())
                    result[normalize(bundle_name)] = canonical;
            }
        }
        return result;
    }

private:
    std::string basic_string(uint32_t offset) const {
        if (offset < 4 || offset > data_.size()) throw std::runtime_error("invalid catalog string offset");
        int32_t n = r.i32(offset - 4);
        if (n < 0 || size_t(offset) + size_t(n) > data_.size()) throw std::runtime_error("invalid catalog string");
        return std::string(reinterpret_cast<const char*>(data_.data() + offset), size_t(n));
    }

    std::string encoded_string(uint32_t encoded, char separator) const {
        if (encoded == NIL || encoded == NIL_MINUS_ONE) return {};
        bool dynamic = (encoded & 0x40000000u) != 0 && separator != '\0';
        bool unicode = (encoded & 0x80000000u) != 0;
        uint32_t offset = encoded & 0x3fffffffu;
        if (!dynamic) {
            if (!unicode) return basic_string(offset);
            if (offset < 4) throw std::runtime_error("invalid unicode catalog string");
            int32_t n = r.i32(offset - 4);
            if (n < 0 || n % 2 || size_t(offset) + size_t(n) > data_.size()) throw std::runtime_error("invalid unicode catalog string");
            std::string out;
            for (int32_t i = 0; i < n; i += 2) out.push_back(char(data_[offset + i]));
            return out;
        }
        std::vector<std::string> parts;
        std::set<uint32_t> visited;
        uint32_t part = offset;
        while (part != NIL) {
            if (!visited.insert(part).second) throw std::runtime_error("catalog dynamic string cycle");
            uint32_t string_offset = r.u32(part);
            uint32_t next = r.u32(part + 4);
            if (string_offset != NIL) parts.push_back(encoded_string(string_offset, '\0'));
            part = next;
        }
        if (parts.size() > 1 && version_ > 1) std::reverse(parts.begin(), parts.end());
        std::string out;
        for (size_t i = 0; i < parts.size(); ++i) { if (i) out += separator; out += parts[i]; }
        return out;
    }

    std::string object_string(uint32_t object) const {
        if (object == NIL) return {};
        uint32_t type = r.u32(object);
        uint32_t payload = r.u32(object + 4);
        uint32_t class_name = r.u32(type + 4);
        std::string type_name = encoded_string(class_name, '.');
        if (type_name == "System.String" || type_name == "mscorlib; System.String") {
            if (payload == NIL) return {};
            if (payload + 5 > data_.size()) throw std::runtime_error("invalid catalog string object");
            return encoded_string(r.u32(payload), char(data_[payload + 4]));
        }
        // Binary catalog keys are normally ASCII/Unicode string objects.
        if (payload != NIL && payload < data_.size() && data_[payload] <= 1) {
            uint8_t kind = data_[payload++];
            int32_t n = r.i32(payload); payload += 4;
            if (n >= 0 && size_t(payload) + size_t(n) <= data_.size()) {
                if (kind == 0) return std::string(reinterpret_cast<const char*>(data_.data() + payload), n);
                std::string out; for (int32_t i = 0; i + 1 < n; i += 2) out.push_back(char(data_[payload + i]));
                return out;
            }
        }
        return {};
    }

    std::string bundle_options_name(uint32_t object) const {
        if (object == NIL) return {};
        uint32_t type = r.u32(object);
        uint32_t payload = r.u32(object + 4);
        if (payload == NIL) return {};
        std::string class_name = encoded_string(r.u32(type + 4), '.');
        if (class_name.find("AssetBundleRequestOptions") == std::string::npos) return {};
        // hash offset, bundle name offset, crc, bundle size, common-info offset
        return encoded_string(r.u32(payload + 4), '_');
    }

    Bytes data_;
    Reader r;
    int version_{};
    uint32_t keys_{};
};

static Bytes read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    auto size = in.tellg(); in.seekg(0);
    Bytes data(static_cast<size_t>(size));
    in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!in && !data.empty()) throw std::runtime_error("cannot read " + path.string());
    return data;
}

static bool lz4_decode(const uint8_t* src, size_t src_size, Bytes& dst, size_t expected) {
    dst.clear(); dst.reserve(expected);
    size_t p = 0;
    auto extend_length = [&](size_t& length) {
        uint8_t next;
        do {
            if (p >= src_size) return false;
            next = src[p++];
            length += next;
        } while (next == 255);
        return true;
    };
    while (p < src_size) {
        uint8_t token = src[p++]; size_t literals = token >> 4;
        if (literals == 15 && !extend_length(literals)) return false;
        if (p + literals > src_size) return false;
        dst.insert(dst.end(), src + p, src + p + literals); p += literals;
        if (p == src_size) break;
        if (p + 2 > src_size) return false;
        size_t offset = src[p] | (size_t(src[p + 1]) << 8); p += 2;
        if (!offset || offset > dst.size()) return false;
        size_t match = token & 15;
        if (match == 15 && !extend_length(match)) return false;
        match += 4;
        for (size_t i = 0; i < match; ++i) dst.push_back(dst[dst.size() - offset]);
    }
    return expected == 0 || dst.size() == expected;
}

static size_t align_up(size_t value, size_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

static uint32_t be32(const Bytes& b, size_t p) {
    if (p + 4 > b.size()) throw std::runtime_error("truncated UnityFS metadata");
    return uint32_t(b[p]) << 24 | uint32_t(b[p + 1]) << 16 |
           uint32_t(b[p + 2]) << 8 | b[p + 3];
}

static uint64_t be64(const Bytes& b, size_t p) {
    if (p + 8 > b.size()) throw std::runtime_error("truncated UnityFS metadata");
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) value = (value << 8) | b[p + i];
    return value;
}

static uint32_t le32(const Bytes& b, size_t p) {
    if (p + 4 > b.size()) throw std::runtime_error("truncated SerializedFile metadata");
    return uint32_t(b[p]) | uint32_t(b[p + 1]) << 8 |
           uint32_t(b[p + 2]) << 16 | uint32_t(b[p + 3]) << 24;
}

static std::string read_cstring(const Bytes& b, size_t& p) {
    size_t start = p;
    while (p < b.size() && b[p] != 0) ++p;
    if (p == b.size()) throw std::runtime_error("unterminated Unity string");
    std::string value(reinterpret_cast<const char*>(b.data() + start), p - start);
    ++p;
    return value;
}

static std::string read_serialized_assetbundle_name(const Bytes& file) {
    // GF2 uses SerializedFile version 21, generated by Unity 2019.4.
    if (file.size() < 20) return {};
    const uint32_t metadata_size = be32(file, 0);
    const uint32_t file_size = be32(file, 4);
    const uint32_t version = be32(file, 8);
    const uint32_t data_offset = be32(file, 12);
    if (version != 21 || file_size > file.size() || data_offset >= file.size()) return {};

    // SerializedFile headers are big-endian; the metadata endianness is explicit.
    const bool metadata_big_endian = file[16] != 0;
    auto u32 = [&](size_t p) {
        return metadata_big_endian ? be32(file, p) : le32(file, p);
    };
    auto i32 = [&](size_t p) { return static_cast<int32_t>(u32(p)); };

    if (20 + metadata_size > file.size()) return {};
    size_t p = 20;
    (void)read_cstring(file, p); // Unity version string
    if (p + 5 > file.size()) return {};
    p += 4; // target platform
    const bool enable_type_tree = file[p++] != 0;
    const int32_t type_count = i32(p); p += 4;
    if (type_count < 1 || type_count > 10000) return {};

    auto read_name = [&](uint64_t object_start, uint32_t object_size) -> std::string {
        if (object_start + 4 > file.size() || object_size < 4) return {};
        const uint32_t name_size = u32(static_cast<size_t>(object_start));
        if (name_size > 0 && name_size <= object_size - 4 &&
            object_start + 4 + name_size <= file.size()) {
            std::string name(reinterpret_cast<const char*>(file.data() + object_start + 4), name_size);
            // Unity's aligned string payload in this build can contain NUL
            // padding at either edge of the serialized field.
            const auto first = name.find_first_not_of('\0');
            if (first == std::string::npos) return {};
            const auto last = name.find_last_not_of('\0');
            return name.substr(first, last - first + 1);
        }
        return {};
    };

    const size_t metadata_end = size_t(20) + metadata_size;
    std::vector<int32_t> class_ids;
    class_ids.reserve(static_cast<size_t>(type_count));

    // SerializedFile v21 stores a dependency array after every non-reference
    // serialized type. It must be skipped before reading the next type entry.
    for (int32_t type_index = 0; type_index < type_count; ++type_index) {
        if (p + 7 > metadata_end) return {};
        const int32_t class_id = i32(p); p += 4;
        ++p;    // is stripped
        p += 2; // script type index
        if (class_id == 114) {
            if (p + 16 > metadata_end) return {};
            p += 16; // script ID
        }
        if (p + 16 > metadata_end) return {};
        p += 16; // old type hash

        if (enable_type_tree) {
            if (p + 8 > metadata_end) return {};
            const int32_t node_count = i32(p);
            const int32_t string_size = i32(p + 4);
            p += 8;
            if (node_count < 0 || string_size < 0 || node_count > 100000 ||
                size_t(node_count) > (metadata_end - p) / 32 ||
                size_t(node_count) * 32 + size_t(string_size) > metadata_end - p)
                return {};
            p += size_t(node_count) * 32 + size_t(string_size);
        }

        if (p + 4 > metadata_end) return {};
        const int32_t dependency_count = i32(p); p += 4;
        if (dependency_count < 0 ||
            size_t(dependency_count) > (metadata_end - p) / 4)
            return {};
        p += size_t(dependency_count) * 4;
        class_ids.push_back(class_id);
    }

    // In v21, type_id indexes the type table and byte_start is relative to
    // data_offset. This locates AssetBundle even when it is not object zero.
    if (p + 4 > metadata_end) return {};
    const int32_t object_count = i32(p); p += 4;
    if (object_count < 1 || object_count > 100000) return {};
    for (int32_t i = 0; i < object_count; ++i) {
        p = align_up(p, 4);
        if (p + 20 > metadata_end) return {};
        p += 8; // path ID
        const uint32_t relative_start = u32(p); p += 4;
        const uint32_t object_size = u32(p); p += 4;
        const int32_t object_type = i32(p); p += 4;
        if (object_type < 0 || size_t(object_type) >= class_ids.size()) return {};
        if (class_ids[object_type] == 142) {
            std::string name = read_name(uint64_t(data_offset) + relative_start, object_size);
            if (!name.empty()) return name;
        }
    }
    return {};
}

static BundleNameMap::const_iterator
find_catalog_name(std::string key, const BundleNameMap& map) {
    auto found = map.find(key);
    if (found != map.end()) return found;

    if (key.size() > 7 && key.compare(key.size() - 7, 7, ".bundle") == 0)
        key.resize(key.size() - 7);

    return map.find(key);
}

static std::string find_bundle_name(const Bytes& archive, const BundleNameMap& map) {
    if (archive.size() < 7 || std::string(reinterpret_cast<const char*>(archive.data()), 7) != "UnityFS\0") return {};
    size_t p = 0;
    (void)read_cstring(archive, p);
    if (p + 4 > archive.size()) return {};
    const uint32_t format = be32(archive, p); p += 4;
    if (format != 7) return {};
    (void)read_cstring(archive, p);
    const std::string engine_version = read_cstring(archive, p);
    if (p + 20 > archive.size()) return {};
    const uint64_t archive_size = be64(archive, p);
    const uint32_t compressed_info_size = be32(archive, p + 8);
    const uint32_t uncompressed_info_size = be32(archive, p + 12);
    const uint32_t flags = be32(archive, p + 16);
    p += 20;
    if (archive_size != archive.size() || compressed_info_size > archive.size()) return {};

    // Unity 2019.4.29f1 aligns the stream to a 16-byte boundary after the header.
    if (engine_version.rfind("2019.4.", 0) == 0) p = align_up(p, 16);
    const bool info_at_end = (flags & 0x80u) != 0;
    const uint32_t info_mode = flags & 0x3fu;
    const size_t info_start = info_at_end ? archive.size() - compressed_info_size : p;
    if (info_start + compressed_info_size > archive.size()) return {};
    Bytes info;
    if (info_mode == 0)
        info.assign(archive.begin() + info_start, archive.begin() + info_start + compressed_info_size);
    else if (info_mode == 2 || info_mode == 3) {
        if (!lz4_decode(archive.data() + info_start, compressed_info_size, info, uncompressed_info_size)) return {};
    } else return {};

    if (info.size() < 20) return {};
    const uint32_t block_count = be32(info, 16);
    size_t q = 20;
    struct Block { uint32_t unpacked, packed; uint16_t flags; };
    std::vector<Block> blocks;
    for (uint32_t i = 0; i < block_count; ++i) {
        if (q + 10 > info.size()) return {};
        const uint16_t block_flags = static_cast<uint16_t>((uint16_t(info[q + 8]) << 8) | info[q + 9]);
        blocks.push_back({be32(info, q), be32(info, q + 4), block_flags});
        q += 10;
    }
    const uint32_t node_count = be32(info, q); q += 4;
    struct Node { uint64_t offset, size; };
    std::vector<Node> nodes;
    for (uint32_t i = 0; i < node_count; ++i) {
        if (q + 20 > info.size()) return {};
        const uint64_t offset = be64(info, q);
        const uint64_t size = be64(info, q + 8);
        q += 20; // offset, size, flags
        (void)read_cstring(info, q);
        nodes.push_back({offset, size});
    }

    size_t data_start = info_at_end ? p : info_start + compressed_info_size;
    if ((flags & 0x200u) != 0) data_start = align_up(data_start, 16);
    Bytes storage;
    for (const auto& block : blocks) {
        if (data_start + block.packed > archive.size()) return {};
        Bytes decoded;
        const uint32_t mode = block.flags & 0x3fu;
        if (mode == 0) decoded.assign(archive.begin() + data_start, archive.begin() + data_start + block.packed);
        else if (mode == 2 || mode == 3) {
            if (!lz4_decode(archive.data() + data_start, block.packed, decoded, block.unpacked)) return {};
        } else return {};
        storage.insert(storage.end(), decoded.begin(), decoded.end());
        data_start += block.packed;
    }

    for (const auto& node : nodes) {
        if (node.offset + node.size > storage.size() || node.size < 20) continue;
        Bytes serialized(storage.begin() + node.offset, storage.begin() + node.offset + node.size);
        std::string internal_name = read_serialized_assetbundle_name(serialized);
        if (internal_name.empty()) continue;
        auto it = find_catalog_name(normalize(internal_name), map);
        if (it != map.end()) return it->second;
    }
    return {};
}
}

bool load_bundle_name_map(const fs::path& catalog_path, BundleNameMap& mapping) {
    try {
        Catalog catalog(read_file(catalog_path));
        mapping = catalog.bundle_map();
        std::cout << "Catalog parsed: " << mapping.size() << " bundle_name -> filename mappings\n";
        return true;
    } catch (const std::exception& e) { std::cerr << "Rename failed: " << e.what() << "\n"; return false; }
}

std::string resolve_bundle_filename(const std::vector<uint8_t>& bundle, const BundleNameMap& mapping) {
    return find_bundle_name(bundle, mapping);
}
