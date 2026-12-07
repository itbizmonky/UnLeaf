// UnLeaf - Crash-safe file read/write helpers

#include "file_utils.h"
#include <aclapi.h>
#include <sddl.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <vector>

// POSIX rename constants — available since Windows 10 1607 (Build 14393).
#ifndef FILE_RENAME_FLAG_REPLACE_IF_EXISTS
#   define FILE_RENAME_FLAG_REPLACE_IF_EXISTS 0x00000001U
#   define FILE_RENAME_FLAG_POSIX_SEMANTICS   0x00000002U
#endif

// FileRenameInfoEx in FILE_INFO_BY_HANDLE_CLASS (SetFileInformationByHandle) = 22.
#ifndef FileRenameInfoEx
#   define FileRenameInfoEx ((FILE_INFO_BY_HANDLE_CLASS)22)
#endif

namespace unleaf {

namespace {

constexpr int    kTempNameAttempts   = 16;
constexpr int    kRenameAttempts     = 10;   // ~0.5 s in total
constexpr DWORD  kRenameRetryDelayMs = 50;
constexpr size_t kIoChunkBytes       = 1u << 20;

// The target is briefly held open by another program without FILE_SHARE_DELETE
// (an editor, an indexer, antivirus). Worth a few retries.
bool IsTransientRenameError(DWORD err) {
    return err == ERROR_SHARING_VIOLATION ||
           err == ERROR_LOCK_VIOLATION    ||
           err == ERROR_ACCESS_DENIED;
}

struct DaclCopy {
    PSECURITY_DESCRIPTOR sd = nullptr;   // owns the memory `dacl` points into
    PACL dacl = nullptr;                 // may legitimately be NULL (NULL DACL)
    bool isProtected = false;

    DaclCopy() = default;
    DaclCopy(const DaclCopy&) = delete;
    DaclCopy& operator=(const DaclCopy&) = delete;
    ~DaclCopy() { if (sd) LocalFree(sd); }
};

// DACL and its protected flag of an open handle (needs READ_CONTROL)
DWORD ReadHandleDacl(HANDLE h, DaclCopy& copy) {
    DWORD err = GetSecurityInfo(h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                nullptr, nullptr, &copy.dacl, nullptr, &copy.sd);
    if (err != ERROR_SUCCESS) {
        return err;
    }
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(copy.sd, &control, &revision)) {
        return GetLastError();
    }
    copy.isProtected = (control & SE_DACL_PROTECTED) != 0;
    return ERROR_SUCCESS;
}

// Same protection and the same ACEs in the same order (byte for byte). The auto-inherited
// flag is not compared: it records how the DACL was produced, not who may access the file.
bool SameDacl(const DaclCopy& a, const DaclCopy& b) {
    if (a.isProtected != b.isProtected) return false;
    if (a.dacl == nullptr || b.dacl == nullptr) return a.dacl == b.dacl;
    if (a.dacl->AceCount != b.dacl->AceCount) return false;
    for (DWORD i = 0; i < a.dacl->AceCount; ++i) {
        void* aceA = nullptr;
        void* aceB = nullptr;
        if (!GetAce(a.dacl, i, &aceA) || !GetAce(b.dacl, i, &aceB)) return false;
        const auto* headerA = static_cast<const ACE_HEADER*>(aceA);
        const auto* headerB = static_cast<const ACE_HEADER*>(aceB);
        if (headerA->AceSize != headerB->AceSize ||
            memcmp(aceA, aceB, headerA->AceSize) != 0) {
            return false;
        }
    }
    return true;
}

// Copy of `src` holding only its explicit (not inherited) ACEs, in their original order
bool BuildExplicitOnlyAcl(PACL src, std::vector<BYTE>& storage, PACL& out) {
    DWORD size = sizeof(ACL);
    for (DWORD i = 0; i < src->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(src, i, &ace)) return false;
        const auto* header = static_cast<const ACE_HEADER*>(ace);
        if ((header->AceFlags & INHERITED_ACE) == 0) size += header->AceSize;
    }
    try {
        storage.assign(size, 0);
    } catch (...) {
        return false;
    }
    out = reinterpret_cast<PACL>(storage.data());
    if (!InitializeAcl(out, size, src->AclRevision)) return false;
    for (DWORD i = 0; i < src->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(src, i, &ace)) return false;
        const auto* header = static_cast<const ACE_HEADER*>(ace);
        if ((header->AceFlags & INHERITED_ACE) != 0) continue;
        if (!AddAce(out, src->AclRevision, MAXDWORD, ace, header->AceSize)) return false;
    }
    return true;
}

// Gives the open temp file the DACL of the file it replaces. Returns ERROR_SUCCESS only when
// the temp file's ACEs and protection then match the original exactly, so a replace never
// changes who may access the file.
DWORD ApplyDacl(HANDLE temp, const std::wstring& tempPath, const DaclCopy& src) {
    DaclCopy result;

    if (!src.isProtected && src.dacl != nullptr) {
        // 1. Explicit ACEs only, by name: the OS recomputes the inherited part from the folder
        //    and keeps the auto-inherited flag, as Explorer and icacls do. (Opening by name for
        //    READ_CONTROL/WRITE_DAC is not subject to the temp handle's share mode.)
        std::vector<BYTE> storage;
        PACL explicitAcl = nullptr;
        if (!BuildExplicitOnlyAcl(src.dacl, storage, explicitAcl)) {
            return ERROR_INVALID_ACL;
        }
        DWORD err = SetNamedSecurityInfoW(const_cast<LPWSTR>(tempPath.c_str()), SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION,
            nullptr, nullptr, explicitAcl, nullptr);
        if (err != ERROR_SUCCESS) {
            return err;
        }
        err = ReadHandleDacl(temp, result);
        if (err != ERROR_SUCCESS) {
            return err;
        }
        if (SameDacl(result, src)) {
            return ERROR_SUCCESS;
        }
        // The folder's inheritance differs from the original (e.g. a permission change that was
        // not propagated to existing files): never take it over, copy the original exactly.
        //
        // 2a. Exact copy for an unprotected DACL. SetSecurityInfo cannot be used here: on some
        //     Windows versions it recomputes the inherited ACEs from the folder as well (the
        //     very thing being avoided). SetKernelObjectSecurity stores the ACEs as given.
        //     The auto-inherited flag is lost on this path: keeping it would need
        //     SE_DACL_AUTO_INHERIT_REQ, which makes the kernel merge the temp file's current
        //     (folder-derived) inherited ACEs back in. Who may access the file is unchanged.
        SECURITY_DESCRIPTOR sd;
        if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&sd, TRUE, src.dacl, FALSE) ||
            !SetKernelObjectSecurity(temp, DACL_SECURITY_INFORMATION, &sd)) {
            const DWORD setErr = GetLastError();
            return setErr != ERROR_SUCCESS ? setErr : ERROR_INVALID_ACL;
        }
    } else {
        // 2b. Protected or NULL DACL: no inheritance is involved; copy it by handle.
        const SECURITY_INFORMATION si = DACL_SECURITY_INFORMATION |
            (src.isProtected ? PROTECTED_DACL_SECURITY_INFORMATION
                             : UNPROTECTED_DACL_SECURITY_INFORMATION);
        const DWORD err = SetSecurityInfo(temp, SE_FILE_OBJECT, si, nullptr, nullptr, src.dacl, nullptr);
        if (err != ERROR_SUCCESS) {
            return err;
        }
    }

    // Whatever path was taken: publish only if the result matches the original.
    DaclCopy copied;
    const DWORD readErr = ReadHandleDacl(temp, copied);
    if (readErr != ERROR_SUCCESS) {
        return readErr;
    }
    return SameDacl(copied, src) ? ERROR_SUCCESS : ERROR_INVALID_ACL;
}

// ERROR_SUCCESS: `copy` filled, or `noAcls` set when the volume keeps no ACLs at all
// (FAT32/exFAT), in which case there is nothing to preserve.
// ERROR_FILE_NOT_FOUND: nothing to copy. Otherwise: error.
DWORD ReadDacl(const std::wstring& path, DaclCopy& copy, bool& noAcls) {
    noAcls = false;
    ScopedHandle h = MakeScopedHandle(CreateFileW(
        path.c_str(), READ_CONTROL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) {
        return GetLastError();
    }

    // Skip only when the volume is known to lack persistent ACLs; any other problem
    // reading or applying the DACL still fails the save so permissions are never loosened.
    DWORD fsFlags = 0;
    if (GetVolumeInformationByHandleW(h.get(), nullptr, 0, nullptr, nullptr, &fsFlags, nullptr, 0) &&
        (fsFlags & FILE_PERSISTENT_ACLS) == 0) {
        noAcls = true;
        return ERROR_SUCCESS;
    }

    return ReadHandleDacl(h.get(), copy);
}

// Gives the open temp file exactly the DACL described by `sddl`, protected (not inheriting from
// the folder), and checks the result by reading it back.
DWORD ApplyProtectedSddl(HANDLE temp, const wchar_t* sddl) {
    PSECURITY_DESCRIPTOR psd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &psd, nullptr)) {
        return GetLastError();
    }
    struct LocalFreeGuard {
        PSECURITY_DESCRIPTOR p;
        ~LocalFreeGuard() { if (p) LocalFree(p); }
    } guard{psd};

    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    PACL dacl = nullptr;
    if (!GetSecurityDescriptorDacl(psd, &present, &dacl, &defaulted) || !present || dacl == nullptr) {
        return ERROR_INVALID_ACL;
    }
    const DWORD err = SetSecurityInfo(temp, SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr);
    if (err != ERROR_SUCCESS) {
        return err;
    }

    DaclCopy result;
    const DWORD readErr = ReadHandleDacl(temp, result);
    if (readErr != ERROR_SUCCESS) {
        return readErr;
    }
    return (result.isProtected && result.dacl != nullptr &&
            result.dacl->AceCount == dacl->AceCount) ? ERROR_SUCCESS : ERROR_INVALID_ACL;
}

// "\\?\Volume{GUID}" of the volume an open file is on, or empty
std::wstring VolumeIdOf(HANDLE h) {
    std::vector<wchar_t> buf(MAX_PATH + 64);
    for (int i = 0; i < 2; ++i) {
        const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()),
                                                  FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
        if (n == 0) return L"";
        if (n < buf.size()) {
            const std::wstring path(buf.data(), n);
            static const std::wstring kPrefix = L"\\\\?\\Volume{";
            const size_t end = path.find(L'}');
            if (path.compare(0, kPrefix.size(), kPrefix) != 0 || end == std::wstring::npos) return L"";
            return path.substr(0, end + 1);
        }
        buf.resize(static_cast<size_t>(n) + 1);
    }
    return L"";
}

// Owner, DACL and volume capability of an open file (needs READ_CONTROL).
void ReadFileSecurity(HANDLE h, FileSecurityInfo& info) {
    info = FileSecurityInfo{};

    DWORD fsFlags = 0;
    info.volumeKnown =
        GetVolumeInformationByHandleW(h, nullptr, 0, nullptr, nullptr, &fsFlags, nullptr, 0) != FALSE;
    info.aclsSupported = !info.volumeKnown || (fsFlags & FILE_PERSISTENT_ACLS) != 0;
    info.volumeId = VolumeIdOf(h);
    if (!info.aclsSupported) {
        return;
    }

    PSID owner = nullptr;
    PACL dacl = nullptr;
    PACL sacl = nullptr;   // the label only (LABEL_SECURITY_INFORMATION needs no privilege)
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(h, SE_FILE_OBJECT,
                        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION,
                        &owner, nullptr, &dacl, &sacl, &sd) != ERROR_SUCCESS) {
        info.labelKnown = false;
        sacl = nullptr;
        if (GetSecurityInfo(h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                            &owner, nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS) {
            return;
        }
    }
    struct LocalFreeGuard {
        PSECURITY_DESCRIPTOR p;
        ~LocalFreeGuard() { if (p) LocalFree(p); }
    } guard{sd};

    auto sidToString = [](PSID sid, std::wstring& out) {
        LPWSTR text = nullptr;
        if (sid == nullptr || !ConvertSidToStringSidW(sid, &text)) return false;
        out = text;
        LocalFree(text);
        return true;
    };

    if (owner == nullptr || !sidToString(owner, info.ownerSid)) {
        return;
    }
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(sd, &control, &revision)) {
        return;
    }
    info.daclProtected = (control & SE_DACL_PROTECTED) != 0;
    if (info.labelKnown && sacl != nullptr) {
        for (DWORD i = 0; i < sacl->AceCount; ++i) {
            void* ace = nullptr;
            if (!GetAce(sacl, i, &ace)) { info.labelKnown = false; break; }
            const auto* header = static_cast<const ACE_HEADER*>(ace);
            if (header->AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE ||
                (header->AceFlags & INHERIT_ONLY_ACE) != 0) {
                continue;
            }
            const auto* label = static_cast<const SYSTEM_MANDATORY_LABEL_ACE*>(ace);
            PSID sid = reinterpret_cast<PSID>(const_cast<DWORD*>(&label->SidStart));
            const UCHAR count = *GetSidSubAuthorityCount(sid);
            const DWORD level = count > 0 ? *GetSidSubAuthority(sid, count - 1) : 0;
            info.writeLevel = (label->Mask & SYSTEM_MANDATORY_LABEL_NO_WRITE_UP) != 0 ? level : 0;
            break;
        }
    }
    info.daclPresent = (dacl != nullptr);
    if (dacl != nullptr) {
        for (DWORD i = 0; i < dacl->AceCount; ++i) {
            void* ace = nullptr;
            if (!GetAce(dacl, i, &ace)) return;
            const auto* header = static_cast<const ACE_HEADER*>(ace);
            FileAceInfo item;
            item.type = header->AceType;
            item.flags = header->AceFlags;
            if (header->AceType == ACCESS_ALLOWED_ACE_TYPE) {
                const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(ace);
                item.mask = allowed->Mask;
                if (!sidToString(reinterpret_cast<PSID>(const_cast<DWORD*>(&allowed->SidStart)),
                                 item.sid)) {
                    return;
                }
            }
            info.aces.push_back(std::move(item));
        }
    }
    info.valid = true;
}

// Gives the file at `to` the mandatory integrity label of the file at `from`. When `from` has
// none (Medium, no-write-up) and `to` got one from its folder, `to` is given that Medium label.
// Returns the error of reading or setting it.
DWORD CopyLabel(const std::wstring& from, const std::wstring& to) {
    PACL sacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD err = GetNamedSecurityInfoW(from.c_str(), SE_FILE_OBJECT, LABEL_SECURITY_INFORMATION,
                                      nullptr, nullptr, nullptr, &sacl, &sd);
    if (err != ERROR_SUCCESS) {
        return err;
    }
    if (sacl != nullptr && sacl->AceCount > 0) {
        err = SetNamedSecurityInfoW(const_cast<LPWSTR>(to.c_str()), SE_FILE_OBJECT,
                                    LABEL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, sacl);
        LocalFree(sd);
        return err;
    }
    LocalFree(sd);

    PACL toSacl = nullptr;
    PSECURITY_DESCRIPTOR toSd = nullptr;
    err = GetNamedSecurityInfoW(to.c_str(), SE_FILE_OBJECT, LABEL_SECURITY_INFORMATION,
                                nullptr, nullptr, nullptr, &toSacl, &toSd);
    if (err != ERROR_SUCCESS) {
        return err;
    }
    const bool toHasLabel = toSacl != nullptr && toSacl->AceCount > 0;
    LocalFree(toSd);
    if (!toHasLabel) {
        return ERROR_SUCCESS;
    }
    PSECURITY_DESCRIPTOR medium = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"S:(ML;;NW;;;ME)", SDDL_REVISION_1,
                                                              &medium, nullptr)) {
        return GetLastError();
    }
    BOOL present = FALSE, defaulted = FALSE;
    PACL mediumSacl = nullptr;
    GetSecurityDescriptorSacl(medium, &present, &mediumSacl, &defaulted);
    err = SetNamedSecurityInfoW(const_cast<LPWSTR>(to.c_str()), SE_FILE_OBJECT,
                                LABEL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, mediumSacl);
    LocalFree(medium);
    return err;
}

std::wstring MakeTempPath(const std::wstring& path) {
    static std::atomic<unsigned> counter{0};
    wchar_t suffix[64];
    swprintf_s(suffix, L".%lu-%u.tmp",
               GetCurrentProcessId(), counter.fetch_add(1, std::memory_order_relaxed));
    return path + suffix;
}

void DeleteByHandle(HANDLE h) {
    FILE_DISPOSITION_INFO info = {};
    info.DeleteFile = TRUE;
    SetFileInformationByHandle(h, FileDispositionInfo, &info, sizeof(info));
}

// Renames the open file `h` to the absolute path `target`.
// Returns FALSE with GetLastError() set on failure.
BOOL RenameByHandle(HANDLE h, const std::wstring& target, bool replace) {
    const size_t chars = target.size();
    if (chars == 0 || chars >= 32767) {
        SetLastError(ERROR_FILENAME_EXCED_RANGE);
        return FALSE;
    }
    const DWORD nameBytes = static_cast<DWORD>(chars * sizeof(wchar_t));
    const DWORD bufSize   = static_cast<DWORD>(FIELD_OFFSET(FILE_RENAME_INFO, FileName)) +
                            nameBytes + static_cast<DWORD>(sizeof(wchar_t));

    std::vector<BYTE> buf;
    try {
        buf.assign(bufSize, 0);
    } catch (...) {
        SetLastError(ERROR_OUTOFMEMORY);
        return FALSE;
    }

    auto* ri = reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
    ri->RootDirectory  = nullptr;   // absolute path
    ri->FileNameLength = nameBytes;
    wmemcpy(ri->FileName, target.c_str(), chars);
    ri->FileName[chars] = L'\0';

    // POSIX semantics: replacing succeeds even while readers hold the target open with
    // FILE_SHARE_DELETE (ReadWholeFile does), and the name switches atomically.
    ri->Flags = FILE_RENAME_FLAG_POSIX_SEMANTICS |
                (replace ? FILE_RENAME_FLAG_REPLACE_IF_EXISTS : 0U);
    if (SetFileInformationByHandle(h, FileRenameInfoEx, ri, bufSize)) {
        return TRUE;
    }

    const DWORD err = GetLastError();
    if (err != ERROR_INVALID_PARAMETER && err != ERROR_NOT_SUPPORTED &&
        err != ERROR_INVALID_FUNCTION) {
        SetLastError(err);
        return FALSE;
    }

    // File systems without POSIX rename (FAT32/exFAT): classic rename by handle.
    ri->Flags = 0;
    ri->ReplaceIfExists = replace ? TRUE : FALSE;
    return SetFileInformationByHandle(h, FileRenameInfo, ri, bufSize);
}

} // anonymous namespace

AtomicWriteResult WriteFileAtomically(const std::wstring& path, const std::string& bytes,
                                      bool createOnly, DWORD* lastError,
                                      const wchar_t* protectedDaclSddl, bool flushRename,
                                      const AtomicWriteGuard* guard) {
    auto fail = [lastError](DWORD err) {
        if (lastError) *lastError = (err != ERROR_SUCCESS) ? err : ERROR_GEN_FAILURE;
        return AtomicWriteResult::Failed;
    };
    if (lastError) *lastError = ERROR_SUCCESS;
    if (path.empty()) {
        return fail(ERROR_INVALID_NAME);
    }

    // Keep the existing file's DACL so that a replace never loosens its permissions
    // (unless the caller asks for a specific protected DACL).
    DaclCopy dacl;
    bool haveDacl = false;
    if (!createOnly && protectedDaclSddl == nullptr) {
        bool noAcls = false;
        const DWORD err = ReadDacl(path, dacl, noAcls);
        if (err == ERROR_SUCCESS) {
            haveDacl = !noAcls;
        } else if (err != ERROR_FILE_NOT_FOUND) {
            return fail(err);
        }
    }

    // New, uniquely named temp file in the same directory (never opens an existing name).
    // READ_CONTROL: ApplyDacl reads the result back to check it.
    ScopedHandle temp;
    std::wstring tempPath;
    DWORD createErr = ERROR_SUCCESS;
    for (int i = 0; i < kTempNameAttempts; ++i) {
        tempPath = MakeTempPath(path);
        temp = MakeScopedHandle(CreateFileW(
            tempPath.c_str(), GENERIC_WRITE | DELETE | WRITE_DAC | READ_CONTROL, 0,
            nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (temp) break;
        createErr = GetLastError();
        if (createErr != ERROR_FILE_EXISTS && createErr != ERROR_ALREADY_EXISTS) break;
    }
    if (!temp) {
        return fail(createErr);
    }

    auto abandon = [&](DWORD err) {
        DeleteByHandle(temp.get());
        temp.reset();
        return fail(err);
    };

    if (haveDacl) {
        const DWORD err = ApplyDacl(temp.get(), tempPath, dacl);
        if (err != ERROR_SUCCESS) {
            return abandon(err);
        }
    }
    if (protectedDaclSddl != nullptr) {
        const DWORD err = ApplyProtectedSddl(temp.get(), protectedDaclSddl);
        if (err != ERROR_SUCCESS) {
            return abandon(err);
        }
    }

    size_t offset = 0;
    while (offset < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min(bytes.size() - offset, kIoChunkBytes));
        DWORD written = 0;
        if (!WriteFile(temp.get(), bytes.data() + offset, chunk, &written, nullptr)) {
            return abandon(GetLastError());
        }
        if (written == 0) {
            return abandon(ERROR_WRITE_FAULT);
        }
        offset += written;
    }
    if (!FlushFileBuffers(temp.get())) {
        return abandon(GetLastError());
    }

    if (guard != nullptr) {
        if (guard->ownerAdministrators) {
            // By name, as for the DACL above (READ_CONTROL/WRITE_OWNER are not subject to the temp
            // handle's share mode). A token that cannot set this owner keeps its default one.
            BYTE sidBuf[SECURITY_MAX_SID_SIZE];
            DWORD sidSize = sizeof(sidBuf);
            if (CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sidBuf, &sidSize)) {
                SetNamedSecurityInfoW(const_cast<LPWSTR>(tempPath.c_str()), SE_FILE_OBJECT,
                                      OWNER_SECURITY_INFORMATION, sidBuf, nullptr, nullptr, nullptr);
            }
        }
        // The label of the file replaced must carry over: a new file with a lower label could be
        // written by more than the old one. Checked on the new file's handle, as read below.
        // (haveDacl: an existing file on a volume with ACLs is replaced)
        FileSecurityInfo original;
        const bool keepLabel = guard->ownerAdministrators && haveDacl;
        if (keepLabel) {
            if (!ReadFileSecurityOf(path, original)) {
                return abandon(ERROR_INVALID_SECURITY_DESCR);   // (no Win32 error is kept)
            }
            if (!original.labelKnown) {
                return abandon(ERROR_INVALID_SECURITY_DESCR);
            }
            const DWORD err = CopyLabel(path, tempPath);
            if (err != ERROR_SUCCESS) {
                return abandon(err);
            }
        }
        FileSecurityInfo security;
        if (keepLabel || guard->acceptBeforeRename) {
            ReadFileSecurity(temp.get(), security);
        }
        if (keepLabel && (!security.labelKnown || security.writeLevel != original.writeLevel)) {
            return abandon(ERROR_INVALID_SECURITY_DESCR);
        }
        if (guard->acceptBeforeRename) {
            if (!guard->acceptBeforeRename(security)) {
                DeleteByHandle(temp.get());
                temp.reset();
                if (lastError) *lastError = ERROR_INVALID_OWNER;
                return AtomicWriteResult::Rejected;
            }
        }
    }

    for (int attempt = 1; ; ++attempt) {
        if (RenameByHandle(temp.get(), path, !createOnly)) {
            // `temp` now refers to `path`
            if (flushRename && !FlushFileBuffers(temp.get())) {
                return fail(GetLastError());   // replaced, but not known to be on disk
            }
            return AtomicWriteResult::Ok;   // closed on return
        }
        const DWORD err = GetLastError();
        if (createOnly && (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS)) {
            DeleteByHandle(temp.get());
            if (lastError) *lastError = err;
            return AtomicWriteResult::AlreadyExists;
        }
        if (!IsTransientRenameError(err) || attempt >= kRenameAttempts) {
            return abandon(err);
        }
        Sleep(kRenameRetryDelayMs);
    }
}

std::set<std::wstring> WriterSidsOf(const FileSecurityInfo& security) {
    // FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE | WRITE_DAC | WRITE_OWNER |
    // GENERIC_WRITE | GENERIC_ALL: what changes the content, or lets the holder get to it.
    // (Extended attributes and attributes alone do not change the content.)
    constexpr DWORD kWriteRights = 0x2 | 0x4 | 0x10000 | 0x40000 | 0x80000 | 0x40000000 | 0x10000000;
    std::set<std::wstring> sids;
    if (!security.daclPresent) {
        sids.insert(L"S-1-1-0");
        return sids;
    }
    for (const FileAceInfo& ace : security.aces) {
        if (ace.type == ACCESS_ALLOWED_ACE_TYPE && (ace.mask & kWriteRights) != 0) {
            sids.insert(ace.sid);
        }
    }
    return sids;
}

bool WriterSids(const std::wstring& path, std::set<std::wstring>& sids) {
    sids.clear();
    FileSecurityInfo info;
    if (!ReadFileSecurityOf(path, info)) return false;
    sids = WriterSidsOf(info);
    return true;
}

bool ReadFileSecurityOf(const std::wstring& path, FileSecurityInfo& info) {
    info = FileSecurityInfo{};
    ScopedHandle h = MakeScopedHandle(CreateFileW(
        path.c_str(), READ_CONTROL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));   // a folder opens too
    if (!h) return false;
    ReadFileSecurity(h.get(), info);
    return info.valid;
}

bool ReadFileSecurityOfHandle(HANDLE h, FileSecurityInfo& info) {
    ReadFileSecurity(h, info);
    return info.valid;
}

bool SameVolumeWithoutAcls(const FileSecurityInfo& a, const FileSecurityInfo& b) {
    return a.volumeKnown && b.volumeKnown && !a.aclsSupported && !b.aclsSupported &&
           !a.volumeId.empty() && a.volumeId == b.volumeId;
}

const std::set<std::wstring>& TrustedAdminSids() {
    static const std::set<std::wstring> sids{ L"S-1-5-18", L"S-1-5-32-544" };
    return sids;
}

bool NoWeakerThanProgram(const FileSecurityInfo& file, const FileSecurityInfo* program,
                         const std::set<std::wstring>& trusted, std::wstring* why) {
    auto refuse = [why](std::wstring reason) {
        if (why) *why = std::move(reason);
        return false;
    };
    constexpr wchar_t kOwnerRights[] = L"S-1-3-4";
    // Content, append, delete, permissions, ownership, generic write / all (as WriterSidsOf)
    constexpr DWORD kFileWriteRights = FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE | WRITE_DAC |
                                       WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
    // What rewrites the program itself (append only or delete only does not)
    constexpr DWORD kRewriteRights = FILE_WRITE_DATA | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
    constexpr DWORD kRewriteNotOwner = kRewriteRights & ~static_cast<DWORD>(WRITE_OWNER);

    // 1. The file's writers
    if (!file.valid) return refuse(L"its owner and permissions cannot be read");
    if (!file.daclPresent) return refuse(L"it has no access control list (everyone can write it)");
    std::set<std::wstring> writers{ file.ownerSid };
    for (const FileAceInfo& ace : file.aces) {
        if (ace.type != ACCESS_ALLOWED_ACE_TYPE && ace.type != ACCESS_DENIED_ACE_TYPE) {
            return refuse(L"its permissions hold an entry of a kind UnLeaf does not evaluate");
        }
        if (ace.type != ACCESS_ALLOWED_ACE_TYPE || (ace.flags & INHERIT_ONLY_ACE) != 0) continue;
        if ((ace.mask & kFileWriteRights) == 0) continue;
        writers.insert(ace.sid == kOwnerRights ? file.ownerSid : ace.sid);
    }

    // 2. Only the trusted accounts can write it
    bool allTrusted = true;
    for (const std::wstring& sid : writers) {
        if (trusted.count(sid) == 0) { allTrusted = false; break; }
    }
    if (allTrusted) return true;

    // 3. The program's writers
    if (program == nullptr || !program->valid) {
        return refuse(L"it can be written by accounts other than SYSTEM and Administrators, and "
                      L"the permissions of the Service program cannot be read to compare");
    }
    // The program's integrity label refuses writes from a level the file accepts: whoever the allow
    // entries name, they do not show who can write both
    const DWORD fileLevel = file.labelKnown ? file.writeLevel : 0;
    const bool labelAllows = program->labelKnown && program->writeLevel <= fileLevel;
    if (!program->daclPresent && labelAllows) return true;   // anyone can rewrite the program
    std::set<std::wstring> programWriters;
    bool countable = labelAllows && program->daclPresent;
    bool ownerRightsAce = false;
    DWORD ownerRightsMask = 0;
    for (const FileAceInfo& ace : program->aces) {
        if (ace.type != ACCESS_ALLOWED_ACE_TYPE) { countable = false; break; }
        if ((ace.flags & INHERIT_ONLY_ACE) != 0) continue;
        if (ace.sid == kOwnerRights) {
            ownerRightsAce = true;
            ownerRightsMask |= ace.mask;
        }
    }
    if (countable) {
        const bool ownerMayRewrite = (ownerRightsMask & kRewriteNotOwner) != 0;
        for (const FileAceInfo& ace : program->aces) {
            if ((ace.flags & INHERIT_ONLY_ACE) != 0 || ace.sid == kOwnerRights) continue;
            DWORD rights = ace.mask & kRewriteRights;
            // Taking ownership gives no more than the owner gets
            if (ownerRightsAce && !ownerMayRewrite) rights &= ~static_cast<DWORD>(WRITE_OWNER);
            if (rights != 0) programWriters.insert(ace.sid);
        }
        if (!ownerRightsAce || ownerMayRewrite) {   // ownership alone gives the owner nothing more
            programWriters.insert(program->ownerSid);
        }
    }

    // 4. Every writer of the file can rewrite the program too
    for (const std::wstring& sid : writers) {
        if (trusted.count(sid) == 0 && programWriters.count(sid) == 0) {
            return refuse(L"it can be written by " + sid +
                          L", who cannot change the Service program in the same folder");
        }
    }
    return true;
}

AclSupport VolumeAclSupport(const std::wstring& dirPath) {
    ScopedHandle h = MakeScopedHandle(CreateFileW(
        dirPath.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!h) {
        return AclSupport::Unknown;
    }
    DWORD fsFlags = 0;
    if (!GetVolumeInformationByHandleW(h.get(), nullptr, 0, nullptr, nullptr, &fsFlags, nullptr, 0)) {
        return AclSupport::Unknown;
    }
    return (fsFlags & FILE_PERSISTENT_ACLS) != 0 ? AclSupport::Yes : AclSupport::No;
}

ReadFileResult ReadWholeFile(const std::wstring& path, size_t maxBytes, std::string& out,
                             DWORD* lastError, FileSecurityInfo* security) {
    auto finish = [lastError](ReadFileResult r, DWORD err) {
        if (lastError) *lastError = err;
        return r;
    };
    out.clear();

    ScopedHandle h = MakeScopedHandle(CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return finish(ReadFileResult::NotFound, err);
        }
        if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) {
            return finish(ReadFileResult::Retry, err);
        }
        return finish(ReadFileResult::Failed, err);
    }

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(h.get(), &size)) {
        return finish(ReadFileResult::Failed, GetLastError());
    }
    if (size.QuadPart < 0 || static_cast<unsigned long long>(size.QuadPart) > maxBytes) {
        return finish(ReadFileResult::Failed, ERROR_FILE_TOO_LARGE);
    }

    std::string buf;
    try {
        buf.resize(static_cast<size_t>(size.QuadPart));
    } catch (...) {
        return finish(ReadFileResult::Failed, ERROR_OUTOFMEMORY);
    }

    size_t offset = 0;
    while (offset < buf.size()) {
        const DWORD want = static_cast<DWORD>(std::min(buf.size() - offset, kIoChunkBytes));
        DWORD got = 0;
        if (!ReadFile(h.get(), &buf[offset], want, &got, nullptr)) {
            const DWORD err = GetLastError();
            return finish(err == ERROR_LOCK_VIOLATION ? ReadFileResult::Retry
                                                      : ReadFileResult::Failed, err);
        }
        if (got == 0) {
            // Shorter than its reported size: changed between open and read.
            return finish(ReadFileResult::Retry, ERROR_HANDLE_EOF);
        }
        offset += got;
    }

    if (security != nullptr) {
        ReadFileSecurity(h.get(), *security);
    }
    out.swap(buf);
    return finish(ReadFileResult::Ok, ERROR_SUCCESS);
}

} // namespace unleaf
