#include <windows.h>

#include <filesystem>
#include <iostream>
#include <string_view>

namespace {
bool CheckImage(const std::filesystem::path& file, ACTCTX_REQUESTED_RUN_LEVEL expected,
                bool expect_utf8) {
  ACTCTXW context{};
  context.cbSize = sizeof(context);
  context.dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID;
  context.lpSource = file.c_str();
  context.lpResourceName = MAKEINTRESOURCEW(1);
  HANDLE activation = CreateActCtxW(&context);
  if (activation == INVALID_HANDLE_VALUE) return false;
  ACTIVATION_CONTEXT_RUN_LEVEL_INFORMATION info{};
  SIZE_T written = 0;
  const bool privileges_ok = QueryActCtxW(0, activation, nullptr,
      RunlevelInformationInActivationContext, &info, sizeof(info), &written) &&
      info.RunLevel == expected && !info.UiAccess;
  ReleaseActCtx(activation);
  if (!privileges_ok) return false;

  HMODULE image = LoadLibraryExW(file.c_str(), nullptr,
      LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
  if (!image) return false;
  HRSRC manifest = FindResourceW(image, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(24));
  HGLOBAL loaded = manifest ? LoadResource(image, manifest) : nullptr;
  auto* bytes = loaded ? static_cast<const char*>(LockResource(loaded)) : nullptr;
  bool settings_ok = false;
  if (bytes) {
    const std::string_view xml(bytes, SizeofResource(image, manifest));
    settings_ok = xml.find("PerMonitorV2") != xml.npos &&
        (!expect_utf8 || xml.find(">UTF-8</activeCodePage>") != xml.npos);
  }
  FreeLibrary(image);
  return settings_ok;
}
}  // namespace

int wmain(int, wchar_t** argv) {
  const auto directory = std::filesystem::absolute(argv[0]).parent_path();
#if CROSSDESK_PORTABLE
  const bool app_ok = CheckImage(directory / L"farlink.exe", ACTCTX_RUN_LEVEL_AS_INVOKER, true);
#elif defined(CROSSDESK_DEBUG)
  const bool app_ok = CheckImage(directory / L"farlink.exe", ACTCTX_RUN_LEVEL_AS_INVOKER, false);
#else
  const bool app_ok = CheckImage(directory / L"farlink.exe", ACTCTX_RUN_LEVEL_REQUIRE_ADMIN, false);
#endif
  const bool helper_ok = CheckImage(directory / L"farlink_session_helper.exe",
                                    ACTCTX_RUN_LEVEL_AS_INVOKER, false);
  if (!app_ok || !helper_ok) {
    std::cerr << "Windows manifest mismatch: application=" << app_ok << " helper=" << helper_ok << '\n';
    return 1;
  }
  std::cout << "windows_manifest_resource_test: passed\n";
  return 0;
}
