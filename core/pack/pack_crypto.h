#pragma once
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <string>

namespace stratum::pack {

enum class BlobCodec : uint16_t {
    Raw        = 0,
    XpressHuff = 1,
    Lzms       = 2
};

// Initialize/shutdown global Windows CNG SHA-256 algorithm provider (thread-safe for concurrent hashing).
bool InitCrypto();
void ShutdownCrypto();

// Hardware-accelerated streaming SHA-256 of any file on disk (constant 256 KB buffer, works on multi-GB files).
bool Sha256File(const std::wstring& path, std::string& outHexLower, uint64_t& outSize);

// SHA-256 of in-memory bytes.
std::string Sha256Bytes(const uint8_t* data, size_t len);

// Canonical signing string for STRATUM OTA release manifests (v1).
std::string BuildOtaCanonicalMessage(const std::string& version,
                                     const std::string& channel,
                                     const std::string& sha256Lower,
                                     uint64_t sizeBytes,
                                     const std::string& downloadUrl);

// Hardware Windows CNG ECDSA P-256 (SHA-256) OTA manifest signature verification.
// When overridePubKeyBlob72 is nullptr, verifies against the official embedded STRATUM OTA public key.
bool VerifyOtaManifestSignature(const std::string& version,
                                const std::string& channel,
                                const std::string& sha256Lower,
                                uint64_t sizeBytes,
                                const std::string& downloadUrl,
                                const std::string& signatureHex,
                                const uint8_t* overridePubKeyBlob72 = nullptr);

// Returns true if extension is already compressed (skipping CPU-heavy compression).
bool IsLikelyIncompressibleExt(const std::wstring& relPath);

// Store a file into CAS object store: compresses in 4 MB chunks using Windows Compression API
// unless incompressible or compression saves < 5%, in which case stores verbatim raw (NTFS-hardlinkable!).
// Returns the chosen codec, stored byte count, and relative blob path ("objects/aa/bb/<sha>.raw" or ".sblob").
bool StoreCasObject(const std::wstring& srcPath,
                    const std::wstring& repoRoot,
                    const std::string& sha256Hex,
                    uint64_t rawSize,
                    bool preferLzms,
                    const std::wstring& relHintForExt,
                    BlobCodec& outCodec,
                    uint64_t& outStoredSize,
                    std::string& outRelBlobPath);

// Materialize a CAS object to dstPath atomically (via .stratum.tmp + MoveFileExW), verifying SHA-256 if verifyHash=true.
// If codec == Raw and allowHardlink == true, tries CreateHardLinkW first (0 disk overhead, instant on same NTFS volume).
bool MaterializeCasObject(const std::wstring& blobFullPath,
                          const std::wstring& dstPath,
                          BlobCodec codec,
                          uint64_t expectedRawSize,
                          const std::string& expectedSha256,
                          bool allowHardlink,
                          bool verifyHash);

// UTF-8 / UTF-16 helpers & filesystem helpers
std::wstring Utf8ToWide(const std::string& s);
std::string  WideToUtf8(const std::wstring& w);
std::wstring ToLongPathW(const std::wstring& path);
bool EnsureDirectoriesW(const std::wstring& dirPath);
std::wstring ParentDirW(const std::wstring& path);
std::wstring ToLowerW(const std::wstring& s);

} // namespace stratum::pack
