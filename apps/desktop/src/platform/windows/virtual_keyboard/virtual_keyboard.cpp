#include "virtual_keyboard.h"

#include <SetupAPI.h>
#include <cfgmgr32.h>
#include <newdev.h>
#include <wincrypt.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace crossdesk::virtual_keyboard {
namespace {

constexpr wchar_t kHardwareId[] = L"Root\\FarlinkKeyboard";
constexpr wchar_t kInf[] = L"FarlinkKeyboard.inf";
constexpr wchar_t kCertificate[] = L"FarlinkKeyboard.cer";
// The subject of every certificate a release signs the package with.
constexpr wchar_t kCertificateName[] = L"Farlink Virtual Keyboard Driver";
// The HID class driver names the keyboard's collections after its hardware
// ID. The second one takes the key states.
constexpr wchar_t kControlId[] = L"HID\\FarlinkKeyboard&Col02";
constexpr GUID kHidClass = {
    0x745a17a0, 0x74d3, 0x11d0, {0xb6, 0xfe, 0x00, 0xa0, 0xc9, 0x0f, 0x57, 0xda}};
constexpr GUID kHidInterface = {
    0x4d1e55b2, 0xf16f, 0x11cf, {0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};

struct DeviceList {
  HDEVINFO set;
  ~DeviceList() {
    if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set);
  }
};

bool HasHardwareId(HDEVINFO devices, SP_DEVINFO_DATA* device, const wchar_t* id) {
  wchar_t ids[256] = {};
  return SetupDiGetDeviceRegistryPropertyW(
             devices, device, SPDRP_HARDWAREID, nullptr,
             reinterpret_cast<BYTE*>(ids), sizeof(ids) - 2 * sizeof(wchar_t),
             nullptr) &&
         _wcsicmp(ids, id) == 0;
}

// The device paths of the control collections that are running.
std::vector<std::wstring> ControlPaths() {
  std::vector<std::wstring> paths;
  const DeviceList devices{SetupDiGetClassDevsW(
      &kHidInterface, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE)};
  if (devices.set == INVALID_HANDLE_VALUE) return paths;
  SP_DEVICE_INTERFACE_DATA entry{};
  entry.cbSize = sizeof(entry);
  for (DWORD index = 0; SetupDiEnumDeviceInterfaces(
           devices.set, nullptr, &kHidInterface, index, &entry); ++index) {
    DWORD size = 0;
    SetupDiGetDeviceInterfaceDetailW(devices.set, &entry, nullptr, 0, &size, nullptr);
    if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
    std::vector<BYTE> buffer(size);
    auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    if (SetupDiGetDeviceInterfaceDetailW(devices.set, &entry, detail, size,
                                         nullptr, &device) &&
        HasHardwareId(devices.set, &device, kControlId))
      paths.emplace_back(detail->DevicePath);
  }
  return paths;
}

bool IsKeyboard(HDEVINFO devices, SP_DEVINFO_DATA* device) {
  return HasHardwareId(devices, device, kHardwareId);
}

bool FindKeyboard(HDEVINFO devices, SP_DEVINFO_DATA* device) {
  for (DWORD index = 0; SetupDiEnumDeviceInfo(devices, index, device); ++index)
    if (IsKeyboard(devices, device)) return true;
  return false;
}

bool Working(const SP_DEVINFO_DATA& device) {
  ULONG status = 0;
  ULONG problem = 0;
  return CM_Get_DevNode_Status(&status, &problem, device.DevInst, 0) == CR_SUCCESS &&
         (status & DN_STARTED) && problem == 0;
}

std::wstring InstalledVersion(HDEVINFO devices, SP_DEVINFO_DATA* device) {
  const HKEY key = SetupDiOpenDevRegKey(devices, device, DICS_FLAG_GLOBAL, 0,
                                        DIREG_DRV, KEY_QUERY_VALUE);
  if (key == INVALID_HANDLE_VALUE) return {};
  wchar_t version[64] = {};
  DWORD size = sizeof(version);
  const LSTATUS status = RegGetValueW(key, nullptr, L"DriverVersion", RRF_RT_REG_SZ,
                                      nullptr, version, &size);
  RegCloseKey(key);
  return status == ERROR_SUCCESS ? version : L"";
}

std::wstring PackageVersion(const std::filesystem::path& inf) {
  const HINF file = SetupOpenInfFileW(inf.c_str(), nullptr, INF_STYLE_WIN4, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  INFCONTEXT line{};
  wchar_t version[64] = {};
  const bool found = SetupFindFirstLineW(file, L"Version", L"DriverVer", &line) &&
                     SetupGetStringFieldW(&line, 2, version, ARRAYSIZE(version), nullptr);
  SetupCloseInfFile(file);
  return found ? version : L"";
}

PCCERT_CONTEXT PackageCertificate(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> bytes{std::istreambuf_iterator<char>(file), {}};
  if (bytes.empty()) {
    SetLastError(ERROR_FILE_NOT_FOUND);
    return nullptr;
  }
  return CertCreateCertificateContext(
      X509_ASN_ENCODING, reinterpret_cast<const BYTE*>(bytes.data()),
      static_cast<DWORD>(bytes.size()));
}

template <typename Use>
DWORD ForEachStore(Use use) {
  for (const wchar_t* name : {L"ROOT", L"TrustedPublisher"}) {
    const HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                           CERT_SYSTEM_STORE_LOCAL_MACHINE, name);
    if (!store) return GetLastError();
    const DWORD error = use(store);
    CertCloseStore(store, 0);
    if (error != ERROR_SUCCESS) return error;
  }
  return ERROR_SUCCESS;
}

// Windows installs a driver package without asking only when its signer is a
// trusted publisher whose chain ends in a trusted root. The certificate is
// for code signing alone and signs nothing but this package: the release
// build deletes its key once the package is signed.
DWORD Trust(PCCERT_CONTEXT certificate) {
  return ForEachStore([certificate](HCERTSTORE store) -> DWORD {
    return CertAddCertificateContextToStore(store, certificate,
                                            CERT_STORE_ADD_REPLACE_EXISTING, nullptr)
               ? ERROR_SUCCESS : GetLastError();
  });
}

// Each release signs with a certificate of its own. Forgets those of other
// releases, or every one of them when `keep` is null.
void ForgetCertificates(PCCERT_CONTEXT keep) {
  ForEachStore([keep](HCERTSTORE store) -> DWORD {
    PCCERT_CONTEXT found = nullptr;
    while ((found = CertFindCertificateInStore(
                store, X509_ASN_ENCODING, 0, CERT_FIND_SUBJECT_STR_W,
                kCertificateName, found)) != nullptr) {
      if (keep && CertCompareCertificate(X509_ASN_ENCODING, found->pCertInfo,
                                         keep->pCertInfo))
        continue;
      CertDeleteCertificateFromStore(CertDuplicateCertificateContext(found));
    }
    return ERROR_SUCCESS;
  });
}

DWORD CreateKeyboard(HDEVINFO devices, SP_DEVINFO_DATA* device) {
  // A multi-string: the hardware ID and the terminator of the list.
  wchar_t ids[ARRAYSIZE(kHardwareId) + 1] = {};
  std::copy(std::begin(kHardwareId), std::end(kHardwareId), ids);
  if (!SetupDiCreateDeviceInfoW(devices, L"FarlinkKeyboard", &kHidClass, nullptr, nullptr,
                                DICD_GENERATE_ID, device) ||
      !SetupDiSetDeviceRegistryPropertyW(devices, device, SPDRP_HARDWAREID,
                                         reinterpret_cast<const BYTE*>(ids), sizeof(ids)) ||
      !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devices, device))
    return GetLastError();
  return ERROR_SUCCESS;
}

DWORD RemoveKeyboards() {
  const DeviceList devices{SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES)};
  if (devices.set == INVALID_HANDLE_VALUE) return GetLastError();
  DWORD error = ERROR_SUCCESS;
  SP_DEVINFO_DATA device{};
  device.cbSize = sizeof(device);
  for (DWORD index = 0; SetupDiEnumDeviceInfo(devices.set, index, &device); ++index) {
    if (!IsKeyboard(devices.set, &device)) continue;
    BOOL reboot = FALSE;
    if (!DiUninstallDevice(nullptr, devices.set, &device, 0, &reboot))
      error = GetLastError();
  }
  return error;
}

// The keyboard's collections arrive a moment after its driver is installed.
DWORD AwaitKeyboard() {
  for (int attempt = 0; attempt < 40; ++attempt) {
    if (!ControlPaths().empty()) return ERROR_SUCCESS;
    Sleep(250);
  }
  return ERROR_DEVICE_NOT_CONNECTED;
}

}  // namespace

DWORD Install(const std::filesystem::path& package) {
  const auto inf = package / kInf;
  const std::wstring version = PackageVersion(inf);
  if (version.empty()) return ERROR_FILE_NOT_FOUND;

  const DeviceList devices{SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES)};
  if (devices.set == INVALID_HANDLE_VALUE) return GetLastError();
  SP_DEVINFO_DATA device{};
  device.cbSize = sizeof(device);
  const bool present = FindKeyboard(devices.set, &device);
  if (present && Working(device) && InstalledVersion(devices.set, &device) == version)
    return ERROR_SUCCESS;

  const PCCERT_CONTEXT certificate = PackageCertificate(package / kCertificate);
  if (!certificate) return GetLastError();
  DWORD error = Trust(certificate);
  if (error == ERROR_SUCCESS && !present) {
    device = {};
    device.cbSize = sizeof(device);
    error = CreateKeyboard(devices.set, &device);
  }
  if (error == ERROR_SUCCESS) {
    BOOL reboot = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(
            nullptr, kHardwareId, inf.c_str(),
            INSTALLFLAG_FORCE | INSTALLFLAG_NONINTERACTIVE, &reboot))
      error = GetLastError();
  }
  if (error == ERROR_SUCCESS) error = AwaitKeyboard();
  if (error == ERROR_SUCCESS) {
    ForgetCertificates(certificate);
  } else if (!present) {
    // Never leave behind a device without a working driver.
    Remove(package);
  }
  CertFreeCertificateContext(certificate);
  return error;
}

DWORD Remove(const std::filesystem::path& package) {
  const DWORD error = RemoveKeyboards();
  BOOL reboot = FALSE;
  // Fails when the package was never installed, which is the state wanted.
  DiUninstallDriverW(nullptr, (package / kInf).c_str(), 0, &reboot);
  ForgetCertificates(nullptr);
  return error;
}

Device::~Device() {
  Close();
  if (key_) BCryptDestroyKey(key_);
  if (ecdsa_) BCryptCloseAlgorithmProvider(ecdsa_, 0);
  if (sha256_) BCryptCloseAlgorithmProvider(sha256_, 0);
}

void Device::Close() {
  if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
  handle_ = INVALID_HANDLE_VALUE;
}

DWORD Device::MakeKey() {
  BYTE blob[FARLINK_KEYBOARD_PUBLIC_KEY_SIZE];
  ULONG size = 0;
  BCRYPT_KEY_HANDLE key = nullptr;
  if ((!ecdsa_ && BCryptOpenAlgorithmProvider(&ecdsa_, BCRYPT_ECDSA_P256_ALGORITHM,
                                              nullptr, 0) < 0) ||
      (!sha256_ && BCryptOpenAlgorithmProvider(&sha256_, BCRYPT_SHA256_ALGORITHM,
                                               nullptr, 0) < 0) ||
      BCryptGenerateKeyPair(ecdsa_, &key, 256, 0) < 0)
    return ERROR_INTERNAL_ERROR;
  DWORD error = ERROR_INTERNAL_ERROR;
  if (BCryptFinalizeKeyPair(key, 0) >= 0 &&
      BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob, sizeof(blob),
                      &size, 0) >= 0 &&
      size == sizeof(blob)) {
    // The driver reads the key here. Only administrators can write it.
    error = RegSetKeyValueW(HKEY_LOCAL_MACHINE, FARLINK_KEYBOARD_REGISTRY_KEY,
                            FARLINK_KEYBOARD_PUBLIC_KEY_VALUE, REG_BINARY, blob,
                            sizeof(blob));
  }
  if (error == ERROR_SUCCESS) {
    key_ = key;
  } else {
    BCryptDestroyKey(key);
  }
  return error;
}

bool Device::Send(const State& state) {
  BYTE report[FARLINK_KEYBOARD_CONTROL_SIZE] = {FARLINK_KEYBOARD_CONTROL_REPORT};
  BYTE* message = report + 1;
  BYTE hash[32];
  ULONG size = 0;
  const uint32_t counter = ++counter_;
  std::copy(state.begin(), state.end(), message);
  std::memcpy(message + FARLINK_KEYBOARD_STATE_SIZE, &counter, sizeof(counter));
  if (BCryptHash(sha256_, nullptr, 0, message, FARLINK_KEYBOARD_SIGNED_SIZE, hash,
                 sizeof(hash)) < 0 ||
      BCryptSignHash(key_, nullptr, hash, sizeof(hash),
                     message + FARLINK_KEYBOARD_SIGNED_SIZE,
                     FARLINK_KEYBOARD_SIGNATURE_SIZE, &size, 0) < 0 ||
      size != FARLINK_KEYBOARD_SIGNATURE_SIZE) {
    SetLastError(ERROR_INTERNAL_ERROR);
    return false;
  }
  DWORD written = 0;
  return WriteFile(handle_, report, sizeof(report), &written, nullptr) != FALSE;
}

DWORD Device::Write(const State& state) {
  if (!key_) {
    if (const DWORD error = MakeKey()) return error;
  }
  if (handle_ != INVALID_HANDLE_VALUE) {
    if (Send(state)) return ERROR_SUCCESS;
    Close();
  }
  // A driver update replaces the keyboard under a new path.
  DWORD error = ERROR_DEVICE_NOT_CONNECTED;
  for (const std::wstring& path : ControlPaths()) {
    handle_ = CreateFileW(path.c_str(), GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          OPEN_EXISTING, 0, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
      error = GetLastError();
      continue;
    }
    if (Send(state)) return ERROR_SUCCESS;
    error = GetLastError();
    Close();
  }
  return error;
}

}  // namespace crossdesk::virtual_keyboard
