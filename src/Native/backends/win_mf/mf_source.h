#pragma once

#include <unknwn.h>

namespace sc {

// New activator object for the Media Foundation source CLSID (refcount 1). Caller releases.
IUnknown* create_mf_activator();

}  // namespace sc
