#pragma once
#include <cstdint>

namespace stratum {

static constexpr uint32_t SHM_MAGIC = 0x5354524Du; // "STRM"
static constexpr uint32_t SHM_VERSION = 3u;

static constexpr uint32_t SHM_FLAG_VERBOSE_LOG = 1u << 0;

// If set on a virtual root, the underlying real base directory is NOT merged
// (ideal for isolated profile Documents/Saves and AppData/plugins.txt).
static constexpr uint32_t ROOT_FLAG_ISOLATE_BASE = 1u << 0;

static constexpr uint32_t INDEX_FLAG_IS_DIR   = 1u << 0;
static constexpr uint32_t INDEX_FLAG_WHITEOUT = 1u << 1;

// Binary Shared-Memory Layout (v3) — zero-copy, zero-rescan metadata & directory tree across parent & child processes:
//   [ShmHeader]
//   [ShmRootEntry      x rootCount]
//   [ShmLayerEntry     x layerCount]
//   [ShmIndexFileEntry x fileIndexCount]   (each root's slice sorted by relPathLower UTF-16 code units + full NTFS stat metadata)
//   [ShmIndexDirEntry  x dirIndexCount]    (each root's slice sorted by relDirLower UTF-16 code units)
//   [uint32_t          x dirLayerRefCount] (layer indices referenced by ShmIndexDirEntry)
//   [uint32_t          x dirChildRefCount] (direct child indices into THIS root's fileIndex[] — 0-syscall merged dir build!)
//   [UTF-16LE string pool (NUL-terminated)]
struct ShmHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;
    uint32_t rootCount;
    uint32_t layerCount;
    uint32_t fileIndexCount;
    uint32_t dirIndexCount;
    uint32_t dirLayerRefCount;
    uint32_t dirChildRefCount;
    uint32_t totalBytes;
};

struct ShmRootEntry {
    uint32_t virtualRootOffset; // byte offset from start of ShmHeader to wchar_t[]
    uint32_t virtualRootChars;  // wchar count (excluding NUL)
    uint32_t overwriteOffset;   // byte offset to wchar_t[] writable CoW layer
    uint32_t overwriteChars;
    uint32_t firstLayerIndex;   // index into ShmLayerEntry array
    uint32_t layerCount;        // layers ordered highest-priority first
    uint32_t firstFileIndex;    // slice into ShmIndexFileEntry[]
    uint32_t fileIndexCount;
    uint32_t firstDirIndex;     // slice into ShmIndexDirEntry[]
    uint32_t dirIndexCount;
    uint32_t rootFlags;
    uint32_t reserved;
};

struct ShmLayerEntry {
    uint32_t pathOffset; // byte offset from start of ShmHeader to wchar_t[]
    uint32_t pathChars;  // wchar count (excluding NUL)
};

// Winning read-only layer entry for a relative path (lowercase, backslash-separated, no leading/trailing \)
// Carries full WIN32_FIND_DATAW stat metadata so NtQueryAttributesFile / NtQueryFullAttributesFile /
// NtQueryDirectoryFile answer 100% from RAM with ZERO disk/NTFS syscalls on read-only mod layers!
struct ShmIndexFileEntry {
    uint32_t relPathOffset;
    uint32_t relPathChars;
    uint32_t origNameOffset;    // original-case basename (points into relPath suffix when already lowercase!)
    uint32_t origNameChars;
    uint32_t winningLayerIndex; // 0-based index within the root's layer slice (0xFFFFFFFF for whiteout)
    uint32_t flags;             // INDEX_FLAG_IS_DIR | INDEX_FLAG_WHITEOUT
    uint32_t fileAttributes;    // WIN32_FIND_DATAW.dwFileAttributes
    uint32_t reserved0;
    uint64_t fileSize;          // (nFileSizeHigh << 32) | nFileSizeLow
    uint64_t creationTime;      // FILETIME as uint64_t
    uint64_t lastAccessTime;    // FILETIME as uint64_t
    uint64_t lastWriteTime;     // FILETIME as uint64_t
};

// Lists which layers contain this relative directory AND direct child file indices for 0-syscall directory listing!
struct ShmIndexDirEntry {
    uint32_t relDirOffset;
    uint32_t relDirChars;
    uint32_t firstLayerRef; // slice into uint32_t dirLayerRefs[]
    uint32_t layerRefCount;
    uint32_t firstChildRef; // slice into uint32_t dirChildRefs[] (0-based indices into root's fileIndex[])
    uint32_t childRefCount;
};

static constexpr wchar_t ENV_SHM_NAME[]    = L"STRATUM_VFS_MAP";
static constexpr wchar_t ENV_DLL_PATH[]    = L"STRATUM_VFS_DLL";
static constexpr wchar_t ENV_LOG_PATH[]    = L"STRATUM_VFS_LOG";
static constexpr wchar_t ENV_HOTSET_PATH[] = L"STRATUM_VFS_HOTSET";

} // namespace stratum
