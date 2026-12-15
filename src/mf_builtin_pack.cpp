// The SA-X sprite pack built into this EXE (SA-X art by TheMa-X): CMake's
// MF_BUILTIN_SAX_PACK (assets/sprites/sax_builtin.mfs by default) is linked
// in as the Windows resource MF_BUILTIN_SAX. Builds without it have no
// resource and get an empty view.

#include "mf_skin_pack.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

std::string_view mf_builtin_sax_pack_bytes() {
#ifdef _WIN32
    HRSRC res = FindResourceA(nullptr, "MF_BUILTIN_SAX", MAKEINTRESOURCEA(10));  // RT_RCDATA
    if (!res) return {};
    HGLOBAL handle = LoadResource(nullptr, res);
    const DWORD size = SizeofResource(nullptr, res);
    const void* data = handle ? LockResource(handle) : nullptr;
    if (!data || size == 0) return {};
    return {static_cast<const char*>(data), static_cast<std::size_t>(size)};
#else
    return {};
#endif
}
