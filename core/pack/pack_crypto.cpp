#include "pack_crypto.h"

#include <bcrypt.h>
#include <compressapi.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <cwctype>
#include <vector>

namespace stratum::pack {

namespace {

BCRYPT_ALG_HANDLE g_sha256Alg = nullptr;
DWORD g_hashObjLen = 0;

static constexpr uint32_t SBLOB_MAGIC = 0x424C4253u; // "SBLB"
static constexpr uint16_t SBLOB_VERSION = 1u;
static constexpr size_t   CHUNK_BYTES = 4 * 1024 * 1024; // 4 MB streaming blocks

#pragma pack(push, 1)
struct SblobHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t codec;
    uint64_t rawSize;
};
struct SblobChunkHeader {
    uint32_t rawBytes;
    uint32_t compBytes; // if compBytes == 0, chunk is stored uncompressed (rawBytes follow)
};
#pragma pack(pop)

std::string BytesToHexLower(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2, '\0');
    for (size_t i = 0; i < len; ++i) {
        out[i * 2]     = kHex[data[i] >> 4];
        out[i * 2 + 1] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

DWORD ToWinCompressAlgo(BlobCodec c) {
    return (c == BlobCodec::Lzms) ? COMPRESS_ALGORITHM_LZMS : COMPRESS_ALGORITHM_XPRESS_HUFF;
}

bool WriteAll(HANDLE h, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    size_t off = 0;
    while (off < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 16 * 1024 * 1024));
        DWORD wr = 0;
        if (!WriteFile(h, p + off, chunk, &wr, nullptr) || wr == 0) return false;
        off += wr;
    }
    return true;
}

bool ReadExact(HANDLE h, void* data, size_t len) {
    auto* p = static_cast<uint8_t*>(data);
    size_t off = 0;
    while (off < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 16 * 1024 * 1024));
        DWORD rd = 0;
        if (!ReadFile(h, p + off, chunk, &rd, nullptr) || rd == 0) return false;
        off += rd;
    }
    return true;
}

bool StreamCopyFileAtomic(const std::wstring& srcPath, const std::wstring& dstPath, uint64_t* outSize = nullptr) {
    EnsureDirectoriesW(ParentDirW(dstPath));
    std::wstring srcLp = ToLongPathW(srcPath);
    std::wstring dstLp = ToLongPathW(dstPath);
    std::wstring tmpPath = dstLp + L".stratum.tmp";

    HANDLE hSrc = CreateFileW(srcLp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hSrc == INVALID_HANDLE_VALUE) return false;

    HANDLE hDst = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hDst == INVALID_HANDLE_VALUE) {
        CloseHandle(hSrc);
        return false;
    }

    std::vector<uint8_t> buf(256 * 1024);
    DWORD rd = 0;
    uint64_t total = 0;
    bool ok = true;
    while (ReadFile(hSrc, buf.data(), static_cast<DWORD>(buf.size()), &rd, nullptr) && rd > 0) {
        if (!WriteAll(hDst, buf.data(), rd)) { ok = false; break; }
        total += rd;
    }
    CloseHandle(hDst);
    CloseHandle(hSrc);

    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), dstLp.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (outSize) *outSize = total;
    return true;
}

} // namespace

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int need = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) return {};
    std::wstring w(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), need);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string out(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), need, nullptr, nullptr);
    return out;
}

std::wstring ToLowerW(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        else if (c > 127) c = static_cast<wchar_t>(std::towlower(c));
    }
    return out;
}

std::wstring ParentDirW(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    return path.substr(0, pos);
}

std::wstring ToLongPathW(const std::wstring& path) {
    if (path.empty()) return {};
    std::wstring s = path;
    for (wchar_t& c : s) if (c == L'/') c = L'\\';
    if (s.rfind(L"\\\\?\\", 0) == 0) return s;
    if (s.size() >= 3 && ((s[0] >= L'A' && s[0] <= L'Z') || (s[0] >= L'a' && s[0] <= L'z')) && s[1] == L':' && s[2] == L'\\') {
        return L"\\\\?\\" + s;
    }
    return s;
}

bool EnsureDirectoriesW(const std::wstring& dirPath) {
    if (dirPath.empty()) return true;
    std::wstring lp = ToLongPathW(dirPath);
    DWORD attr = GetFileAttributesW(lp.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return true;

    std::wstring p = dirPath;
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    if (p.size() <= 3) return true;

    std::wstring parent = ParentDirW(p);
    if (!parent.empty() && parent != p) EnsureDirectoriesW(parent);

    std::wstring pLp = ToLongPathW(p);
    if (CreateDirectoryW(pLp.c_str(), nullptr)) return true;
    DWORD err = GetLastError();
    return err == ERROR_ALREADY_EXISTS;
}

bool InitCrypto() {
    if (g_sha256Alg) return true;
    if (BCryptOpenAlgorithmProvider(&g_sha256Alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return false;
    }
    DWORD resLen = 0;
    if (BCryptGetProperty(g_sha256Alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&g_hashObjLen),
                          sizeof(g_hashObjLen), &resLen, 0) != 0) {
        BCryptCloseAlgorithmProvider(g_sha256Alg, 0);
        g_sha256Alg = nullptr;
        return false;
    }
    return true;
}

void ShutdownCrypto() {
    if (g_sha256Alg) {
        BCryptCloseAlgorithmProvider(g_sha256Alg, 0);
        g_sha256Alg = nullptr;
    }
}

bool Sha256File(const std::wstring& path, std::string& outHexLower, uint64_t& outSize) {
    if (!g_sha256Alg) return false;
    std::wstring lp = ToLongPathW(path);
    HANDLE h = CreateFileW(lp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    std::vector<uint8_t> hashObj(g_hashObjLen);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptCreateHash(g_sha256Alg, &hHash, hashObj.data(), g_hashObjLen, nullptr, 0, 0) != 0) {
        CloseHandle(h);
        return false;
    }

    std::vector<uint8_t> buf(256 * 1024);
    DWORD rd = 0;
    uint64_t total = 0;
    bool ok = true;
    while (ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &rd, nullptr)) {
        if (rd == 0) break;
        if (BCryptHashData(hHash, buf.data(), rd, 0) != 0) {
            ok = false;
            break;
        }
        total += rd;
    }

    uint8_t digest[32]{};
    if (ok && BCryptFinishHash(hHash, digest, 32, 0) != 0) ok = false;
    BCryptDestroyHash(hHash);
    CloseHandle(h);

    if (!ok) return false;
    outHexLower = BytesToHexLower(digest, 32);
    outSize = total;
    return true;
}

std::string Sha256Bytes(const uint8_t* data, size_t len) {
    if (!g_sha256Alg) return {};
    std::vector<uint8_t> hashObj(g_hashObjLen);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptCreateHash(g_sha256Alg, &hHash, hashObj.data(), g_hashObjLen, nullptr, 0, 0) != 0) return {};
    if (len > 0) BCryptHashData(hHash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0);
    uint8_t digest[32]{};
    BCryptFinishHash(hHash, digest, 32, 0);
    BCryptDestroyHash(hHash);
    return BytesToHexLower(digest, 32);
}

// Official STRATUM OTA Release Signing Public Key (Windows CNG BCRYPT_ECCPUBLIC_BLOB, ECDSA P-256, 72 bytes).
// Private key is non-exportable in Windows CNG ("Stratum.OTA.ReleaseSigning.ECDSA256.v1").
static constexpr uint8_t kStratumOtaPubKeyBlob[72] = {
    0x45, 0x43, 0x53, 0x31, 0x20, 0x00, 0x00, 0x00, 0x7f, 0xad, 0x79, 0xee,
    0xa6, 0x08, 0xcb, 0x50, 0x5f, 0xb4, 0xc8, 0x91, 0xb4, 0xfe, 0x81, 0xb1,
    0xb8, 0x7c, 0x99, 0xc2, 0xfc, 0xac, 0x02, 0x50, 0xe5, 0x17, 0xf5, 0xec,
    0x0b, 0xca, 0x2b, 0xbf, 0x5a, 0x26, 0x9a, 0xbb, 0xc7, 0x00, 0x64, 0xff,
    0x5a, 0x14, 0x40, 0xfb, 0x1a, 0x47, 0x2e, 0x50, 0x1b, 0xcd, 0x4e, 0xeb,
    0x76, 0x76, 0xc1, 0x69, 0xe8, 0xc9, 0x6d, 0x28, 0xe8, 0xe1, 0xd5, 0x21
};

static bool HexToBytesStrict(const std::string& hex, std::vector<uint8_t>& out) {
    out.clear();
    if (hex.empty() || (hex.size() & 1u) != 0) return false;
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = nibble(hex[i]);
        int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

std::string BuildOtaCanonicalMessage(const std::string& version,
                                     const std::string& channel,
                                     const std::string& sha256Lower,
                                     uint64_t sizeBytes,
                                     const std::string& downloadUrl) {
    std::string shaLow = sha256Lower;
    for (char& c : shaLow) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return "STRATUM-OTA-V1\n" + version + "\n" + channel + "\n" + shaLow + "\n" +
           std::to_string(sizeBytes) + "\n" + downloadUrl;
}

bool VerifyOtaManifestSignature(const std::string& version,
                                const std::string& channel,
                                const std::string& sha256Lower,
                                uint64_t sizeBytes,
                                const std::string& downloadUrl,
                                const std::string& signatureHex,
                                const uint8_t* overridePubKeyBlob72) {
    if (!g_sha256Alg) InitCrypto();
    if (!g_sha256Alg || version.empty() || channel.empty() || sha256Lower.size() != 64 || downloadUrl.empty()) {
        return false;
    }
    std::vector<uint8_t> sigBytes;
    if (!HexToBytesStrict(signatureHex, sigBytes) || sigBytes.size() != 64) {
        return false;
    }

    std::string canonical = BuildOtaCanonicalMessage(version, channel, sha256Lower, sizeBytes, downloadUrl);
    std::vector<uint8_t> hashObj(g_hashObjLen);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptCreateHash(g_sha256Alg, &hHash, hashObj.data(), g_hashObjLen, nullptr, 0, 0) != 0) return false;
    if (BCryptHashData(hHash, reinterpret_cast<PUCHAR>(const_cast<char*>(canonical.data())),
                       static_cast<ULONG>(canonical.size()), 0) != 0) {
        BCryptDestroyHash(hHash);
        return false;
    }
    uint8_t digest[32]{};
    bool hashOk = (BCryptFinishHash(hHash, digest, sizeof(digest), 0) == 0);
    BCryptDestroyHash(hHash);
    if (!hashOk) return false;

    BCRYPT_ALG_HANDLE hEcdsa = nullptr;
    if (BCryptOpenAlgorithmProvider(&hEcdsa, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) != 0 || !hEcdsa) {
        return false;
    }
    const uint8_t* pubBlob = overridePubKeyBlob72 ? overridePubKeyBlob72 : kStratumOtaPubKeyBlob;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    NTSTATUS stImp = BCryptImportKeyPair(hEcdsa, nullptr, BCRYPT_ECCPUBLIC_BLOB, &hKey,
                                         const_cast<PUCHAR>(pubBlob), 72, 0);
    bool verified = false;
    if (stImp == 0 && hKey) {
        NTSTATUS stVer = BCryptVerifySignature(hKey, nullptr, digest, sizeof(digest),
                                               sigBytes.data(), static_cast<ULONG>(sigBytes.size()), 0);
        verified = (stVer == 0);
        BCryptDestroyKey(hKey);
    }
    BCryptCloseAlgorithmProvider(hEcdsa, 0);
    return verified;
}

bool IsLikelyIncompressibleExt(const std::wstring& relPath) {
    size_t dot = relPath.rfind(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = ToLowerW(relPath.substr(dot));
    static const std::wstring kSkip[] = {
        L".ba2", L".bk2", L".fuz", L".xwm", L".ogg", L".mp3", L".flac",
        L".zip", L".7z", L".rar", L".gz", L".zst", L".png", L".jpg", L".jpeg", L".webp"
    };
    for (const auto& s : kSkip) {
        if (ext == s) return true;
    }
    return false;
}

bool StoreCasObject(const std::wstring& srcPath,
                    const std::wstring& repoRoot,
                    const std::string& sha256Hex,
                    uint64_t rawSize,
                    bool preferLzms,
                    const std::wstring& relHintForExt,
                    BlobCodec& outCodec,
                    uint64_t& outStoredSize,
                    std::string& outRelBlobPath) {
    if (sha256Hex.size() < 4) return false;
    std::string prefix = "objects/" + sha256Hex.substr(0, 2) + "/" + sha256Hex.substr(2, 2) + "/" + sha256Hex;
    std::string rawRel = prefix + ".raw";
    std::string compRel = prefix + ".sblob";

    std::wstring rawFull = repoRoot + L"\\" + Utf8ToWide(rawRel);
    std::wstring compFull = repoRoot + L"\\" + Utf8ToWide(compRel);
    for (wchar_t& c : rawFull) if (c == L'/') c = L'\\';
    for (wchar_t& c : compFull) if (c == L'/') c = L'\\';

    // Incremental CAS reuse: if already stored on disk, skip re-compressing!
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(compFull.c_str(), GetFileExInfoStandard, &fad)) {
        HANDLE h = CreateFileW(compFull.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            SblobHeader hdr{};
            bool valid = ReadExact(h, &hdr, sizeof(hdr)) && hdr.magic == SBLOB_MAGIC && hdr.version == SBLOB_VERSION && hdr.rawSize == rawSize;
            CloseHandle(h);
            if (valid) {
                outCodec = static_cast<BlobCodec>(hdr.codec);
                outStoredSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
                outRelBlobPath = compRel;
                return true;
            }
        }
    }
    if (GetFileAttributesExW(rawFull.c_str(), GetFileExInfoStandard, &fad)) {
        uint64_t sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        if (sz == rawSize) {
            outCodec = BlobCodec::Raw;
            outStoredSize = sz;
            outRelBlobPath = rawRel;
            return true;
        }
    }

    // Small files (< 256 B) or already-compressed game assets (.ba2, .fuz, .bk2, ...) -> store verbatim .raw (instant hardlinkable!)
    if (rawSize < 256 || IsLikelyIncompressibleExt(relHintForExt)) {
        uint64_t copied = 0;
        if (!StreamCopyFileAtomic(srcPath, rawFull, &copied)) return false;
        outCodec = BlobCodec::Raw;
        outStoredSize = copied;
        outRelBlobPath = rawRel;
        return true;
    }

    // Stream-compress in 4 MB chunks via native Windows Compression API
    BlobCodec targetCodec = preferLzms ? BlobCodec::Lzms : BlobCodec::XpressHuff;
    COMPRESSOR_HANDLE hComp = nullptr;
    if (!CreateCompressor(ToWinCompressAlgo(targetCodec), nullptr, &hComp)) {
        // Fallback to raw
        uint64_t copied = 0;
        if (!StreamCopyFileAtomic(srcPath, rawFull, &copied)) return false;
        outCodec = BlobCodec::Raw;
        outStoredSize = copied;
        outRelBlobPath = rawRel;
        return true;
    }

    EnsureDirectoriesW(ParentDirW(compFull));
    std::wstring srcLp = ToLongPathW(srcPath);
    std::wstring compLp = ToLongPathW(compFull);
    std::wstring tmpPath = compLp + L".stratum.tmp";

    HANDLE hSrc = CreateFileW(srcLp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    HANDLE hDst = (hSrc != INVALID_HANDLE_VALUE)
        ? CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)
        : INVALID_HANDLE_VALUE;

    if (hSrc == INVALID_HANDLE_VALUE || hDst == INVALID_HANDLE_VALUE) {
        if (hSrc != INVALID_HANDLE_VALUE) CloseHandle(hSrc);
        if (hDst != INVALID_HANDLE_VALUE) CloseHandle(hDst);
        CloseCompressor(hComp);
        return false;
    }

    SblobHeader hdr{ SBLOB_MAGIC, SBLOB_VERSION, static_cast<uint16_t>(targetCodec), rawSize };
    bool ok = WriteAll(hDst, &hdr, sizeof(hdr));
    uint64_t writtenTotal = sizeof(hdr);

    std::vector<uint8_t> inBuf(CHUNK_BYTES);
    std::vector<uint8_t> outBuf(CHUNK_BYTES + 65536);

    while (ok) {
        DWORD rd = 0;
        if (!ReadFile(hSrc, inBuf.data(), static_cast<DWORD>(inBuf.size()), &rd, nullptr)) { ok = false; break; }
        if (rd == 0) break;

        SIZE_T compSize = 0;
        BOOL cOk = Compress(hComp, inBuf.data(), rd, outBuf.data(), outBuf.size(), &compSize);
        if (!cOk && GetLastError() == ERROR_INSUFFICIENT_BUFFER && compSize > 0) {
            outBuf.resize(compSize);
            cOk = Compress(hComp, inBuf.data(), rd, outBuf.data(), outBuf.size(), &compSize);
        }

        if (cOk && compSize > 0 && compSize < rd) {
            SblobChunkHeader ch{ rd, static_cast<uint32_t>(compSize) };
            ok = WriteAll(hDst, &ch, sizeof(ch)) && WriteAll(hDst, outBuf.data(), compSize);
            writtenTotal += sizeof(ch) + compSize;
        } else {
            SblobChunkHeader ch{ rd, 0u };
            ok = WriteAll(hDst, &ch, sizeof(ch)) && WriteAll(hDst, inBuf.data(), rd);
            writtenTotal += sizeof(ch) + rd;
        }
    }

    CloseHandle(hDst);
    CloseHandle(hSrc);
    CloseCompressor(hComp);

    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    // If compression didn't save at least 5%, keep verbatim .raw instead so hardlinks work!
    if (writtenTotal >= (rawSize * 95) / 100) {
        DeleteFileW(tmpPath.c_str());
        uint64_t copied = 0;
        if (!StreamCopyFileAtomic(srcPath, rawFull, &copied)) return false;
        outCodec = BlobCodec::Raw;
        outStoredSize = copied;
        outRelBlobPath = rawRel;
        return true;
    }

    if (!MoveFileExW(tmpPath.c_str(), compLp.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    outCodec = targetCodec;
    outStoredSize = writtenTotal;
    outRelBlobPath = compRel;
    return true;
}

bool MaterializeCasObject(const std::wstring& blobFullPath,
                          const std::wstring& dstPath,
                          BlobCodec codec,
                          uint64_t expectedRawSize,
                          const std::string& expectedSha256,
                          bool allowHardlink,
                          bool verifyHash) {
    EnsureDirectoriesW(ParentDirW(dstPath));
    std::wstring blobLp = ToLongPathW(blobFullPath);
    std::wstring dstLp  = ToLongPathW(dstPath);

    if (codec == BlobCodec::Raw) {
        if (allowHardlink) {
            if (GetFileAttributesW(dstLp.c_str()) != INVALID_FILE_ATTRIBUTES) {
                SetFileAttributesW(dstLp.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(dstLp.c_str());
            }
            if (CreateHardLinkW(dstLp.c_str(), blobLp.c_str(), nullptr)) {
                if (!verifyHash) return true;
                std::string actualSha;
                uint64_t actualSz = 0;
                return Sha256File(dstPath, actualSha, actualSz) && actualSz == expectedRawSize && actualSha == expectedSha256;
            }
        }
        uint64_t copied = 0;
        if (!StreamCopyFileAtomic(blobFullPath, dstPath, &copied)) return false;
        if (copied != expectedRawSize) return false;
        if (!verifyHash) return true;
        std::string actualSha;
        uint64_t actualSz = 0;
        return Sha256File(dstPath, actualSha, actualSz) && actualSz == expectedRawSize && actualSha == expectedSha256;
    }

    HANDLE hSrc = CreateFileW(blobLp.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hSrc == INVALID_HANDLE_VALUE) return false;

    SblobHeader hdr{};
    if (!ReadExact(hSrc, &hdr, sizeof(hdr)) || hdr.magic != SBLOB_MAGIC || hdr.version != SBLOB_VERSION || hdr.rawSize != expectedRawSize) {
        CloseHandle(hSrc);
        return false;
    }

    DECOMPRESSOR_HANDLE hDec = nullptr;
    if (!CreateDecompressor(ToWinCompressAlgo(static_cast<BlobCodec>(hdr.codec)), nullptr, &hDec)) {
        CloseHandle(hSrc);
        return false;
    }

    std::wstring tmpPath = dstLp + L".stratum.tmp";
    HANDLE hDst = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hDst == INVALID_HANDLE_VALUE) {
        CloseDecompressor(hDec);
        CloseHandle(hSrc);
        return false;
    }

    std::vector<uint8_t> hashObj(g_hashObjLen);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (verifyHash) {
        BCryptCreateHash(g_sha256Alg, &hHash, hashObj.data(), g_hashObjLen, nullptr, 0, 0);
    }

    std::vector<uint8_t> compBuf(CHUNK_BYTES + 65536);
    std::vector<uint8_t> rawBuf(CHUNK_BYTES);
    uint64_t totalOut = 0;
    bool ok = true;

    while (ok && totalOut < hdr.rawSize) {
        SblobChunkHeader ch{};
        if (!ReadExact(hSrc, &ch, sizeof(ch))) { ok = false; break; }
        if (ch.rawBytes > rawBuf.size()) rawBuf.resize(ch.rawBytes);

        if (ch.compBytes == 0) {
            if (!ReadExact(hSrc, rawBuf.data(), ch.rawBytes)) { ok = false; break; }
        } else {
            if (ch.compBytes > compBuf.size()) compBuf.resize(ch.compBytes);
            if (!ReadExact(hSrc, compBuf.data(), ch.compBytes)) { ok = false; break; }
            SIZE_T outLen = 0;
            if (!Decompress(hDec, compBuf.data(), ch.compBytes, rawBuf.data(), ch.rawBytes, &outLen) || outLen != ch.rawBytes) {
                ok = false;
                break;
            }
        }

        if (!WriteAll(hDst, rawBuf.data(), ch.rawBytes)) { ok = false; break; }
        if (hHash && BCryptHashData(hHash, rawBuf.data(), ch.rawBytes, 0) != 0) { ok = false; break; }
        totalOut += ch.rawBytes;
    }

    std::string actualSha;
    if (hHash) {
        uint8_t digest[32]{};
        if (ok && BCryptFinishHash(hHash, digest, 32, 0) == 0) {
            actualSha = BytesToHexLower(digest, 32);
        } else {
            ok = false;
        }
        BCryptDestroyHash(hHash);
    }

    CloseHandle(hDst);
    CloseDecompressor(hDec);
    CloseHandle(hSrc);

    if (!ok || totalOut != expectedRawSize || (verifyHash && actualSha != expectedSha256)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), dstLp.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

} // namespace stratum::pack
