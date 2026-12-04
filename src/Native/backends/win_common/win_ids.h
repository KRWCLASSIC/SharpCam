// GUIDs and registry names shared by the Windows backends and the installer.
#pragma once

#include <guiddef.h>

namespace sc::win {

// The one COM class the Windows 11 FrameServer creates for every SharpCam virtual camera.
inline constexpr GUID kClsidMfSource = {0x5e3b6f52, 0x0c1d, 0x4c7a, {0x9d, 0x2b, 0x8a, 0x4f, 0x1e, 0x6c, 0x7b, 0x30}};
inline constexpr wchar_t kClsidMfSourceText[] = L"{5E3B6F52-0C1D-4C7A-9D2B-8A4F1E6C7B30}";

// IMFAttributes keys set on the IMFVirtualCamera and read back inside the media source (device id + user SID).
inline constexpr GUID kAttrDeviceId = {0x7d3f0a1c, 0x52e4, 0x4b9a, {0x8c, 0x61, 0x2f, 0x9e, 0x0d, 0x4a, 0x7b, 0x15}};
inline constexpr GUID kAttrUserSid = {0x3c9a5e72, 0x81b0, 0x4f3d, {0xa6, 0xc4, 0x0e, 0x7b, 0x2d, 0x91, 0x5f, 0x68}};

// KSCATEGORY_VIDEO_CAMERA / PINNAME_VIDEO_CAPTURE, spelled out so no ks*.lib is needed.
inline constexpr GUID kCategoryVideoCamera = {0xe5323777, 0xf976, 0x4f5b, {0x9b, 0x55, 0xb9, 0x46, 0x99, 0xc4, 0x6e, 0x44}};
inline constexpr GUID kPinNameVideoCapture = {0xfb6c4281, 0x0353, 0x11d1, {0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba}};

inline constexpr wchar_t kRegRoot[] = L"SOFTWARE\\SharpCam";
inline constexpr wchar_t kRegClasses[] = L"SOFTWARE\\Classes\\CLSID\\";
inline constexpr wchar_t kRegDshowInstances[] = L"SOFTWARE\\Classes\\CLSID\\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\\Instance\\";

}  // namespace sc::win
