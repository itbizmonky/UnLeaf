#pragma once
// UnLeaf - Crash-safe file read/write helpers (shared by Service and Manager)

#include "scoped_handle.h"
#include <cstddef>
#include <set>
#include <string>
#include <vector>

namespace unleaf {

enum class AtomicWriteResult {
    Ok,             // path now holds exactly `bytes`
    AlreadyExists,  // createOnly was set and path already existed (nothing written)
    Failed          // nothing replaced; the previous file (if any) is untouched
};

enum class ReadFileResult {
    Ok,        // `out` holds the whole file
    NotFound,  // the file (or its directory) does not exist
    Retry,     // another process is writing the file; try again later
    Failed     // unreadable (access denied, larger than maxBytes, I/O error)
};

// One access-allowed/other ACE of a file's DACL, as read by ReadWholeFile.
struct FileAceInfo {
    BYTE         type = 0;     // ACCESS_ALLOWED_ACE_TYPE etc.
    BYTE         flags = 0;    // ACE_HEADER::AceFlags (inheritance bits)
    DWORD        mask = 0;
    std::wstring sid;          // string SID; empty for ACE types other than access-allowed
};

// Owner and DACL of the file that was read, taken from the same handle as its contents.
struct FileSecurityInfo {
    bool         aclsSupported = false;   // the volume keeps persistent ACLs (not FAT32/exFAT)
    bool         valid = false;           // owner and DACL could be read
    std::wstring ownerSid;
    bool         daclPresent = false;     // false: NULL DACL (everyone has full access)
    bool         daclProtected = false;   // SE_DACL_PROTECTED
    std::vector<FileAceInfo> aces;
};

enum class AclSupport { Yes, No, Unknown };

// String SIDs that the access-allowed ACEs of `security` give a way to change the content of the
// file (write data, append, delete, change permissions, take ownership, and the generic write /
// all rights). A NULL DACL gives everyone (S-1-1-0). Deny ACEs are not
// taken into account (the result can only be larger than the truth).
std::set<std::wstring> WriterSidsOf(const FileSecurityInfo& security);

// The same for the file at `path`. False if its DACL cannot be read (a missing file included).
bool WriterSids(const std::wstring& path, std::set<std::wstring>& sids);

// Whether the volume of directory `dirPath` keeps persistent ACLs (FILE_PERSISTENT_ACLS).
AclSupport VolumeAclSupport(const std::wstring& dirPath);

// Writes `bytes` to `path` without ever exposing a truncated or partial file.
//  - Writes to a new uniquely named temp file in the same directory, flushes it, and
//    renames it over `path` by handle (POSIX semantics where available).
//  - When replacing, the existing file's DACL (including its protected flag) is copied to
//    the temp file first; if that fails, nothing is replaced. Volumes without persistent
//    ACLs (FAT32/exFAT) have no DACL, so the copy is skipped there.
//  - createOnly: never replaces; returns AlreadyExists if `path` exists.
//  - protectedDaclSddl: when given, the new file gets exactly this DACL, marked protected
//    (no inheritance), instead of a copy of the replaced file's DACL. If that DACL cannot be
//    applied (e.g. a volume without ACLs), nothing is written and Failed is returned.
//  - flushRename: after the rename, flush the file once more under its final name, so that the
//    rename itself is on disk before the caller relies on it (the registry manifest is written
//    before the registry changes it describes). A failure then means "replaced, but not known
//    to be durable": Failed is returned although `path` already holds the new content. Callers
//    that only need atomic replacement (the INI) leave it off.
//  - On failure the temp file is deleted. *lastError receives the Win32 error.
AtomicWriteResult WriteFileAtomically(const std::wstring& path, const std::string& bytes,
                                      bool createOnly, DWORD* lastError = nullptr,
                                      const wchar_t* protectedDaclSddl = nullptr,
                                      bool flushRename = false);

// Reads the whole file. The file is opened without write sharing, so a concurrent writer
// yields Retry instead of a half-written snapshot. Readers still allow DELETE sharing so an
// atomic replace by WriteFileAtomically is not blocked.
// `security`, when given, receives the owner and DACL of the file that was read (same handle).
ReadFileResult ReadWholeFile(const std::wstring& path, size_t maxBytes, std::string& out,
                             DWORD* lastError = nullptr, FileSecurityInfo* security = nullptr);

} // namespace unleaf
