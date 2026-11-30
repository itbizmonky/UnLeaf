#pragma once
// UnLeaf - Crash-safe file read/write helpers (shared by Service and Manager)

#include "scoped_handle.h"
#include <cstddef>
#include <string>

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

// Writes `bytes` to `path` without ever exposing a truncated or partial file.
//  - Writes to a new uniquely named temp file in the same directory, flushes it, and
//    renames it over `path` by handle (POSIX semantics where available).
//  - When replacing, the existing file's DACL (including its protected flag) is copied to
//    the temp file first; if that fails, nothing is replaced. Volumes without persistent
//    ACLs (FAT32/exFAT) have no DACL, so the copy is skipped there.
//  - createOnly: never replaces; returns AlreadyExists if `path` exists.
//  - On failure the temp file is deleted. *lastError receives the Win32 error.
AtomicWriteResult WriteFileAtomically(const std::wstring& path, const std::string& bytes,
                                      bool createOnly, DWORD* lastError = nullptr);

// Reads the whole file. The file is opened without write sharing, so a concurrent writer
// yields Retry instead of a half-written snapshot. Readers still allow DELETE sharing so an
// atomic replace by WriteFileAtomically is not blocked.
ReadFileResult ReadWholeFile(const std::wstring& path, size_t maxBytes, std::string& out,
                             DWORD* lastError = nullptr);

} // namespace unleaf
