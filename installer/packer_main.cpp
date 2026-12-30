#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <compressapi.h>

#include "payload_format.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

bool ReadBinaryFile(const wchar_t* path, std::vector<uint8_t>& out) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return false;
    }
    const std::streamsize sz = ifs.tellg();
    if (sz <= 0) {
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    return ifs.read(reinterpret_cast<char*>(out.data()), sz).good();
}

std::string WideToAsciiSafe(const wchar_t* s) {
    std::string out;
    if (!s) return out;
    for (size_t i = 0; s[i] != L'\0' && i < 63; ++i) {
        out.push_back(static_cast<char>(s[i] & 0x7F));
    }
    return out;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 6) {
        std::fprintf(stderr, "Usage: pack_payload <file1> <name1> <file2> <name2> <out.lzms>\n");
        return 1;
    }

    std::vector<uint8_t> data1;
    std::vector<uint8_t> data2;
    if (!ReadBinaryFile(argv[1], data1) || !ReadBinaryFile(argv[3], data2)) {
        std::fprintf(stderr, "ERROR: Failed reading input binary files.\n");
        return 1;
    }

    const std::string name1 = WideToAsciiSafe(argv[2]);
    const std::string name2 = WideToAsciiSafe(argv[4]);

    const size_t totalRawSize =
        sizeof(obslite::pack::ArchiveHeader) +
        sizeof(obslite::pack::FileEntryHeader) + data1.size() +
        sizeof(obslite::pack::FileEntryHeader) + data2.size();

    std::vector<uint8_t> archive(totalRawSize, 0);
    size_t cursor = 0;

    obslite::pack::ArchiveHeader hdr{};
    std::memcpy(hdr.magic, obslite::pack::kMagic, sizeof(hdr.magic));
    hdr.version = obslite::pack::kFormatVersion;
    hdr.fileCount = 2;
    std::memcpy(archive.data() + cursor, &hdr, sizeof(hdr));
    cursor += sizeof(hdr);

    auto appendFile = [&](const std::string& name, const std::vector<uint8_t>& bytes) {
        obslite::pack::FileEntryHeader eh{};
        const size_t copyLen = (name.size() < sizeof(eh.name) - 1) ? name.size() : (sizeof(eh.name) - 1);
        std::memcpy(eh.name, name.data(), copyLen);
        eh.size = static_cast<uint32_t>(bytes.size());
        eh.crc32 = obslite::pack::ComputeCrc32(bytes.data(), bytes.size());
        std::memcpy(archive.data() + cursor, &eh, sizeof(eh));
        cursor += sizeof(eh);
        std::memcpy(archive.data() + cursor, bytes.data(), bytes.size());
        cursor += bytes.size();
    };

    appendFile(name1, data1);
    appendFile(name2, data2);

    COMPRESSOR_HANDLE hComp = nullptr;
    if (!::CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &hComp)) {
        std::fprintf(stderr, "ERROR: CreateCompressor(LZMS) failed: %lu\n", ::GetLastError());
        return 1;
    }

    SIZE_T compressedSize = 0;
    (void)::Compress(hComp, archive.data(), archive.size(), nullptr, 0, &compressedSize);
    if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER || compressedSize == 0) {
        std::fprintf(stderr, "ERROR: Compress size query failed: %lu\n", ::GetLastError());
        ::CloseCompressor(hComp);
        return 1;
    }

    std::vector<uint8_t> compressed(compressedSize);
    SIZE_T actualSize = 0;
    if (!::Compress(hComp, archive.data(), archive.size(), compressed.data(), compressed.size(), &actualSize)) {
        std::fprintf(stderr, "ERROR: Compress failed: %lu\n", ::GetLastError());
        ::CloseCompressor(hComp);
        return 1;
    }
    ::CloseCompressor(hComp);
    compressed.resize(actualSize);

    std::ofstream ofs(argv[5], std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        std::fprintf(stderr, "ERROR: Cannot write output payload.\n");
        return 1;
    }

    const uint64_t rawSize64 = static_cast<uint64_t>(archive.size());
    ofs.write(reinterpret_cast<const char*>(&rawSize64), sizeof(rawSize64));
    ofs.write(reinterpret_cast<const char*>(compressed.data()), static_cast<std::streamsize>(compressed.size()));
    ofs.flush();
    if (!ofs.good()) {
        std::fprintf(stderr, "ERROR: Write failed.\n");
        return 1;
    }

    const double ratio = 100.0 * static_cast<double>(compressed.size()) / static_cast<double>(archive.size());
    std::printf(
        "[PACK] LZMS compressed %zu bytes -> %zu bytes (%.1f%%)\n",
        archive.size(),
        compressed.size(),
        ratio);
    return 0;
}
