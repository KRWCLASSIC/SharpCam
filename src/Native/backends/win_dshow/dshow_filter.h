#pragma once

#include <string>

#include <guiddef.h>
#include <unknwn.h>

namespace sc {

// New DirectShow source filter object for the device whose CLSID is `clsid` (refcount 1). Caller releases.
IUnknown* create_dshow_filter(const GUID& clsid, const std::string& canonical_uuid);

}  // namespace sc
