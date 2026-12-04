// Windows specific helpers shared between the installer (win_platform.cpp) and the backends.
#pragma once

#include <string>

#include "sharpcam/sharpcam.h"

namespace sc {

// Loads the Media Foundation virtual camera API. Returns false and fills `why` when this machine lacks it.
bool mf_virtual_camera_available(std::string& why);

// "{XXXXXXXX-XXXX-...}" upper case, as used under HKLM\SOFTWARE\Classes\CLSID.
std::wstring clsid_text(const std::string& canonical_uuid);

// DirectShow: rewrites the FriendlyName of an installed device (HKLM, needs elevation).
sharpcam_result dshow_set_friendly_name(const std::string& canonical_uuid, const std::string& name);

// True when sharpcam_install registered this device (HKLM\SOFTWARE\SharpCam\Devices\<uuid>). Guards DllGetClassObject.
bool device_registered(const std::string& canonical_uuid);

// regsvr32 support: registers / removes the shared Media Foundation source class for the DLL's current location.
sharpcam_result com_register_self();
sharpcam_result com_unregister_self();

}  // namespace sc
