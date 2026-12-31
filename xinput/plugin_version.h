#ifndef MKX_PLUGIN_VERSION_H
#define MKX_PLUGIN_VERSION_H

// Shared by the overlay and the Windows DLL resource.
#define MKX_MAJOR 0
#define MKX_MINOR 68
#define MKX_PATCH 0
#define MKX_BUILD 0
#define MKX_STR_IMPL(x) #x
#define MKX_STR(x) MKX_STR_IMPL(x)
#define MKX_VERSION_NUM MKX_MAJOR,MKX_MINOR,MKX_PATCH,MKX_BUILD
#define MKX_VERSION MKX_STR(MKX_MAJOR) "." MKX_STR(MKX_MINOR) "." MKX_STR(MKX_PATCH)
#define MKX_FILE_VERSION MKX_VERSION "." MKX_STR(MKX_BUILD)
#define MKX_AUTHOR "Fai Khozen"

#endif
