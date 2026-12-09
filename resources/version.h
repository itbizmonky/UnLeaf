// UnLeaf - Shared numeric/string version fields for the .rc resource files
// (app.rc / service.rc). Both FILEVERSION/PRODUCTVERSION (numeric) and the
// "FileVersion"/"ProductVersion" string values are derived from here, so a
// version bump only needs one edit instead of drifting silently per-file.
//
// Keep UNLEAF_VER_MAJOR/MINOR/PATCH in sync with src/common/types.h's
// VERSION constant on every version bump.

#define UNLEAF_VER_MAJOR 2
#define UNLEAF_VER_MINOR 0
#define UNLEAF_VER_PATCH 0
#define UNLEAF_VER_BUILD 0

#define UNLEAF_FILEVERSION UNLEAF_VER_MAJOR,UNLEAF_VER_MINOR,UNLEAF_VER_PATCH,UNLEAF_VER_BUILD

#define UNLEAF_STR2(x) #x
#define UNLEAF_STR(x) UNLEAF_STR2(x)
#define UNLEAF_FILEVERSION_STR \
    UNLEAF_STR(UNLEAF_VER_MAJOR) "." UNLEAF_STR(UNLEAF_VER_MINOR) "." UNLEAF_STR(UNLEAF_VER_PATCH)
