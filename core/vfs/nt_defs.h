#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>

namespace stratum {

using NTSTATUS = LONG;

static constexpr NTSTATUS ST_SUCCESS                = 0x00000000L;
static constexpr NTSTATUS ST_NO_MORE_FILES          = static_cast<NTSTATUS>(0x80000006L);
static constexpr NTSTATUS ST_BUFFER_OVERFLOW        = static_cast<NTSTATUS>(0x80000005L);
static constexpr NTSTATUS ST_INVALID_INFO_CLASS     = static_cast<NTSTATUS>(0xC0000003L);
static constexpr NTSTATUS ST_INFO_LENGTH_MISMATCH   = static_cast<NTSTATUS>(0xC0000004L);
static constexpr NTSTATUS ST_NO_SUCH_FILE           = static_cast<NTSTATUS>(0xC000000FL);
static constexpr NTSTATUS ST_ACCESS_DENIED          = static_cast<NTSTATUS>(0xC0000022L);
static constexpr NTSTATUS ST_OBJECT_NAME_NOT_FOUND  = static_cast<NTSTATUS>(0xC0000034L);
static constexpr NTSTATUS ST_OBJECT_NAME_COLLISION  = static_cast<NTSTATUS>(0xC0000035L);
static constexpr NTSTATUS ST_OBJECT_PATH_NOT_FOUND  = static_cast<NTSTATUS>(0xC000003AL);

static constexpr ULONG FILE_SUPERSEDE_VAL    = 0x00000000UL;
static constexpr ULONG FILE_OPEN_VAL         = 0x00000001UL;
static constexpr ULONG FILE_CREATE_VAL       = 0x00000002UL;
static constexpr ULONG FILE_OPEN_IF_VAL      = 0x00000003UL;
static constexpr ULONG FILE_OVERWRITE_VAL    = 0x00000004UL;
static constexpr ULONG FILE_OVERWRITE_IF_VAL = 0x00000005UL;

static constexpr ULONG FILE_DIRECTORY_FILE_VAL          = 0x00000001UL;
static constexpr ULONG FILE_SYNCHRONOUS_IO_NONALERT_VAL = 0x00000020UL;
static constexpr ULONG FILE_NON_DIRECTORY_FILE_VAL      = 0x00000040UL;
static constexpr ULONG FILE_DELETE_ON_CLOSE_VAL         = 0x00001000UL;

static constexpr ULONG SL_RESTART_SCAN_VAL         = 0x00000001UL;
static constexpr ULONG SL_RETURN_SINGLE_ENTRY_VAL  = 0x00000002UL;

static constexpr ULONG FILE_DISPOSITION_DELETE_VAL = 0x00000001UL;

struct NtUnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR  Buffer;
};

struct NtObjectAttributes {
    ULONG            Length;
    HANDLE           RootDirectory;
    NtUnicodeString* ObjectName;
    ULONG            Attributes;
    PVOID            SecurityDescriptor;
    PVOID            SecurityQualityOfService;
};

struct NtIoStatusBlock {
    union {
        NTSTATUS Status;
        PVOID    Pointer;
    };
    ULONG_PTR Information;
};

struct NtFileBasicInfo {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    ULONG         FileAttributes;
};

struct NtFileNetworkOpenInfo {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG         FileAttributes;
};

struct NtFileNameInfo {
    ULONG FileNameLength;
    WCHAR FileName[1];
};

struct NtFileRenameInfo {
    union {
        BOOLEAN ReplaceIfExists;
        ULONG   Flags;
    };
    HANDLE RootDirectory;
    ULONG  FileNameLength;
    WCHAR  FileName[1];
};

struct NtFileDispositionInfo {
    BOOLEAN DeleteFile;
};

struct NtFileDispositionInfoEx {
    ULONG Flags;
};

struct NtObjectNameInfo {
    NtUnicodeString Name;
};

struct NtFileDirectoryInfo {
    ULONG         NextEntryOffset;
    ULONG         FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG         FileAttributes;
    ULONG         FileNameLength;
    WCHAR         FileName[1];
};

struct NtFileFullDirInfo {
    ULONG         NextEntryOffset;
    ULONG         FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG         FileAttributes;
    ULONG         FileNameLength;
    ULONG         EaSize;
    WCHAR         FileName[1];
};

struct NtFileBothDirInfo {
    ULONG         NextEntryOffset;
    ULONG         FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG         FileAttributes;
    ULONG         FileNameLength;
    ULONG         EaSize;
    CCHAR         ShortNameLength;
    WCHAR         ShortName[12];
    WCHAR         FileName[1];
};

struct NtFileNamesInfo {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    ULONG FileNameLength;
    WCHAR FileName[1];
};

struct NtFileIdBothDirInfo {
    ULONG         NextEntryOffset;
    ULONG         FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG         FileAttributes;
    ULONG         FileNameLength;
    ULONG         EaSize;
    CCHAR         ShortNameLength;
    WCHAR         ShortName[12];
    LARGE_INTEGER FileId;
    WCHAR         FileName[1];
};

struct NtFileIdFullDirInfo {
    ULONG         NextEntryOffset;
    ULONG         FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG         FileAttributes;
    ULONG         FileNameLength;
    ULONG         EaSize;
    LARGE_INTEGER FileId;
    WCHAR         FileName[1];
};

struct NtFileIdExtdDirInfo {
    ULONG         NextEntryOffset;   // 0x00
    ULONG         FileIndex;         // 0x04
    LARGE_INTEGER CreationTime;      // 0x08
    LARGE_INTEGER LastAccessTime;    // 0x10
    LARGE_INTEGER LastWriteTime;     // 0x18
    LARGE_INTEGER ChangeTime;        // 0x20
    LARGE_INTEGER EndOfFile;         // 0x28
    LARGE_INTEGER AllocationSize;    // 0x30
    ULONG         FileAttributes;    // 0x38
    ULONG         FileNameLength;    // 0x3C
    ULONG         EaSize;            // 0x40
    ULONG         ReparsePointTag;   // 0x44
    BYTE          FileId[16];        // 0x48 (FILE_ID_128)
    WCHAR         FileName[1];       // 0x58
};

struct NtFileIdExtdBothDirInfo {
    ULONG         NextEntryOffset;   // 0x00
    ULONG         FileIndex;         // 0x04
    LARGE_INTEGER CreationTime;      // 0x08
    LARGE_INTEGER LastAccessTime;    // 0x10
    LARGE_INTEGER LastWriteTime;     // 0x18
    LARGE_INTEGER ChangeTime;        // 0x20
    LARGE_INTEGER EndOfFile;         // 0x28
    LARGE_INTEGER AllocationSize;    // 0x30
    ULONG         FileAttributes;    // 0x38
    ULONG         FileNameLength;    // 0x3C
    ULONG         EaSize;            // 0x40
    ULONG         ReparsePointTag;   // 0x44
    BYTE          FileId[16];        // 0x48
    CCHAR         ShortNameLength;   // 0x58
    WCHAR         ShortName[12];     // 0x5A
    WCHAR         FileName[1];       // 0x72 (+align)
};

enum NtFileInfoClass : ULONG {
    ClsFileDirectoryInformation         = 1,
    ClsFileFullDirectoryInformation     = 2,
    ClsFileBothDirectoryInformation     = 3,
    ClsFileBasicInformation             = 4,
    ClsFileNameInformation              = 9,
    ClsFileRenameInformation            = 10,
    ClsFileNamesInformation             = 12,
    ClsFileDispositionInformation       = 13,
    ClsFileIdBothDirectoryInformation   = 37,
    ClsFileIdFullDirectoryInformation   = 38,
    ClsFileNormalizedNameInformation    = 48,
    ClsFileIdExtdDirectoryInformation   = 60,
    ClsFileIdExtdBothDirectoryInfo      = 63,
    ClsFileDispositionInformationEx     = 64,
    ClsFileRenameInformationEx          = 65
};

using FnNtCreateFile = NTSTATUS (NTAPI*)(
    PHANDLE FileHandle,
    ACCESS_MASK DesiredAccess,
    NtObjectAttributes* ObjectAttributes,
    NtIoStatusBlock* IoStatusBlock,
    PLARGE_INTEGER AllocationSize,
    ULONG FileAttributes,
    ULONG ShareAccess,
    ULONG CreateDisposition,
    ULONG CreateOptions,
    PVOID EaBuffer,
    ULONG EaLength);

using FnNtOpenFile = NTSTATUS (NTAPI*)(
    PHANDLE FileHandle,
    ACCESS_MASK DesiredAccess,
    NtObjectAttributes* ObjectAttributes,
    NtIoStatusBlock* IoStatusBlock,
    ULONG ShareAccess,
    ULONG OpenOptions);

using FnNtQueryDirectoryFile = NTSTATUS (NTAPI*)(
    HANDLE FileHandle,
    HANDLE Event,
    PVOID ApcRoutine,
    PVOID ApcContext,
    NtIoStatusBlock* IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    ULONG FileInformationClass,
    BOOLEAN ReturnSingleEntry,
    NtUnicodeString* FileName,
    BOOLEAN RestartScan);

using FnNtQueryDirectoryFileEx = NTSTATUS (NTAPI*)(
    HANDLE FileHandle,
    HANDLE Event,
    PVOID ApcRoutine,
    PVOID ApcContext,
    NtIoStatusBlock* IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    ULONG FileInformationClass,
    ULONG QueryFlags,
    NtUnicodeString* FileName);

using FnNtQueryAttributesFile = NTSTATUS (NTAPI*)(
    NtObjectAttributes* ObjectAttributes,
    NtFileBasicInfo* FileInformation);

using FnNtQueryFullAttributesFile = NTSTATUS (NTAPI*)(
    NtObjectAttributes* ObjectAttributes,
    NtFileNetworkOpenInfo* FileInformation);

using FnNtQueryInformationFile = NTSTATUS (NTAPI*)(
    HANDLE FileHandle,
    NtIoStatusBlock* IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    ULONG FileInformationClass);

using FnNtSetInformationFile = NTSTATUS (NTAPI*)(
    HANDLE FileHandle,
    NtIoStatusBlock* IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    ULONG FileInformationClass);

using FnNtDeleteFile = NTSTATUS (NTAPI*)(
    NtObjectAttributes* ObjectAttributes);

using FnNtQueryObject = NTSTATUS (NTAPI*)(
    HANDLE Handle,
    ULONG ObjectInformationClass,
    PVOID ObjectInformation,
    ULONG ObjectInformationLength,
    PULONG ReturnLength);

using FnNtClose = NTSTATUS (NTAPI*)(HANDLE Handle);

using FnNtResumeThread = NTSTATUS (NTAPI*)(HANDLE ThreadHandle, PULONG PreviousSuspendCount);

using FnCreateProcessInternalW = BOOL (WINAPI*)(
    HANDLE hUserToken,
    LPCWSTR lpApplicationName,
    LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory,
    LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation,
    PHANDLE hNewToken);

} // namespace stratum
