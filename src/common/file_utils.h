#pragma once
// UnLeaf - Crash-safe file read/write helpers (shared by Service and Manager)

#include "scoped_handle.h"
#include <cstddef>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace unleaf {

enum class AtomicWriteResult {
    Ok,             // path now holds exactly `bytes`
    AlreadyExists,  // createOnly was set and path already existed (nothing written)
    Failed,         // nothing replaced; the previous file (if any) is untouched
    Rejected        // the guard refused the new file before the rename (nothing replaced)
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
    // Mandatory integrity label: writes from below `writeLevel` are refused (no-write-up). An
    // object without a label is Medium with no-write-up; a label without that policy gives 0.
    bool         labelKnown = true;       // false: the label could not be read
    DWORD        writeLevel = 0x2000;     // SECURITY_MANDATORY_MEDIUM_RID
    bool         volumeKnown = false;     // the volume could be queried (aclsSupported is from it)
    // "\\?\Volume{GUID}" of the volume the file is on (the same text only for the same volume of
    // this computer); empty when it could not be read (a network share, for example)
    std::wstring volumeId;
};

// True only when both files are on one volume, known by its volume GUID, that keeps no ACLs.
bool SameVolumeWithoutAcls(const FileSecurityInfo& a, const FileSecurityInfo& b);

enum class AclSupport { Yes, No, Unknown };

// String SIDs that the access-allowed ACEs of `security` give a way to change the content of the
// file (write data, append, delete, change permissions, take ownership, and the generic write /
// all rights). A NULL DACL gives everyone (S-1-1-0). Deny ACEs are not
// taken into account (the result can only be larger than the truth).
std::set<std::wstring> WriterSidsOf(const FileSecurityInfo& security);

// The same for the file at `path`. False if its DACL cannot be read (a missing file included).
bool WriterSids(const std::wstring& path, std::set<std::wstring>& sids);

// Owner and DACL of the file or folder at `path` (opened for READ_CONTROL only). False unless
// `info.valid` (a missing file included); on a volume without ACLs `info.aclsSupported` is false.
bool ReadFileSecurityOf(const std::wstring& path, FileSecurityInfo& info);

// The same for a file or folder the caller has opened (with READ_CONTROL).
bool ReadFileSecurityOfHandle(HANDLE h, FileSecurityInfo& info);

// SYSTEM and Administrators: the accounts a file the Service relies on may always be writable by.
const std::set<std::wstring>& TrustedAdminSids();

// Whether `file` is no weaker than `program`: nobody can change the file who could not also
// change the program (the Service's own executable), so the file decides nothing that the
// program's writers do not already decide. `program` is nullptr when it could not be read.
//  - The file's writers (counted generously): its owner, and the SIDs of its access-allowed ACEs
//    that grant a right to change the content or the permissions (WriterSidsOf), inherit-only
//    ACEs left out, OWNER RIGHTS taken as the owner. An unreadable file, a NULL DACL or an ACE of
//    another type than access-allowed / access-denied: not acceptable.
//  - Writers that are all in `trusted`: acceptable whatever the program.
//  - The program's writers (counted strictly): SIDs of access-allowed ACEs that grant a right
//    to rewrite it (write data, change permissions, take ownership, generic write / all), and
//    its owner. An OWNER RIGHTS ACE replaces the owner's implied rights: when it grants no right
//    to write or change permissions, neither the owner nor SIDs that may only take ownership
//    count. A program with ACEs of other types
//    (deny included) has no writers counted; a NULL DACL program can be rewritten by anyone.
//  - A program whose integrity label refuses writes from a level the file accepts (or whose
//    label cannot be read) has only `trusted` writers counted: the same allow entry does not let
//    the same account write both.
//  - Acceptable when every writer of the file is in `trusted` or among the program's writers,
//    by SID (group membership is not inferred). `why`, when not acceptable, names the reason.
bool NoWeakerThanProgram(const FileSecurityInfo& file, const FileSecurityInfo* program,
                         const std::set<std::wstring>& trusted, std::wstring* why = nullptr);

// Optional checks of WriteFileAtomically on the new file before it replaces `path`.
struct AtomicWriteGuard {
    // Try to make Administrators the owner of the new file (ignored when the token cannot), and
    // give it the integrity label of the file it replaces. The label is required: when the new
    // file does not end up with the same label (level and no-write-up) as the file it replaces,
    // or that label cannot be read, nothing is replaced (Failed)
    bool ownerAdministrators = false;
    // Called with the owner, DACL and label of the new file, read from its handle after its DACL
    // is set and its content written; false: the new file is deleted, nothing is replaced
    // (Rejected). Also called on a volume without ACLs (aclsSupported false, volume filled in).
    std::function<bool(const FileSecurityInfo&)> acceptBeforeRename;
};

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
//  - guard: see AtomicWriteGuard.
//  - On failure the temp file is deleted. *lastError receives the Win32 error.
AtomicWriteResult WriteFileAtomically(const std::wstring& path, const std::string& bytes,
                                      bool createOnly, DWORD* lastError = nullptr,
                                      const wchar_t* protectedDaclSddl = nullptr,
                                      bool flushRename = false,
                                      const AtomicWriteGuard* guard = nullptr);

// Reads the whole file. The file is opened without write sharing, so a concurrent writer
// yields Retry instead of a half-written snapshot. Readers still allow DELETE sharing so an
// atomic replace by WriteFileAtomically is not blocked.
// `security`, when given, receives the owner and DACL of the file that was read (same handle).
ReadFileResult ReadWholeFile(const std::wstring& path, size_t maxBytes, std::string& out,
                             DWORD* lastError = nullptr, FileSecurityInfo* security = nullptr);

} // namespace unleaf
