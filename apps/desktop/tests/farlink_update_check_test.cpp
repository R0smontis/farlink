#include "release_check.h"

#include <cstdlib>
#include <iostream>
#include <string_view>

#include <nlohmann/json.hpp>

namespace {

using crossdesk::updates::CheckError;
using crossdesk::updates::SelectRelease;
using nlohmann::json;

constexpr std::string_view kReleasePage = "https://github.com/R0smontis/farlink/releases/tag/";

json Release(std::string_view tag, bool prerelease = false, bool draft = false) {
  return {{"tag_name", tag}, {"prerelease", prerelease}, {"draft", draft},
          {"html_url", std::string(kReleasePage) + std::string(tag)}};
}

void Require(bool condition, const char* expectation) {
  if (!condition) {
    std::cerr << expectation << '\n';
    std::exit(1);
  }
}

void CheckSelection() {
  const auto betas = json::array({Release("v1.7.7-beta.9", true),
      Release("v1.7.7-beta.10", true), Release("v1.7.7-beta.6", true),
      Release("v1.7.7-beta.5", true)}).dump();
  const auto update = SelectRelease("1.7.7-beta.6", betas);
  Require(update.error == CheckError::none && update.tag == "v1.7.7-beta.10" &&
          update.release_url == std::string(kReleasePage) + "v1.7.7-beta.10",
          "Beta.10 must outrank beta.9 and beta.6 and carry its exact release page");
  const auto same = SelectRelease("v1.7.7-beta.10+local.012", betas);
  Require(same.error == CheckError::none && same.tag.empty() && same.release_url.empty(),
          "Same version with build metadata must not be reported as a newer release");
  const auto stable = SelectRelease("1.7.6", betas);
  Require(stable.error == CheckError::none && stable.tag.empty(),
          "Stable installations must not see beta releases, even on a newer base version");

  const auto mixed = json::array({Release("v2.10.0-beta.1"),
      Release("v2.9.0", true), Release("v2.11.0", false, true),
      Release("v1.8.0"), Release("v2.1.1"), Release("v2.1.0")}).dump();
  Require(SelectRelease("v1.7.7", mixed).tag == "v2.1.1",
          "Stable builds must see the highest stable tag and ignore prerelease flags and drafts");
  Require(SelectRelease("v2.1.1-beta.9", json::array({Release("v2.1.1")}).dump()).tag == "v2.1.1",
          "The corresponding stable version replaces a beta");

  auto unsafe_host = Release("v3.1.0");
  unsafe_host["html_url"] = "https://github.com.evil.example/R0smontis/farlink/releases/tag/v3.1.0";
  auto unsafe_path = Release("v3.2.0");
  unsafe_path["html_url"] = "https://github.com/R0smontis/farlink/releases/download/v3.2.0/installer.exe";
  auto wrong_tag = Release("v3.3.0");
  wrong_tag["html_url"] = std::string(kReleasePage) + "v3.2.0";
  auto encoded = Release("v1.8.0+build.1");
  encoded["html_url"] = std::string(kReleasePage) + "v1.8.0%2Bbuild.1";
  const auto malformed = json::array({unsafe_host, unsafe_path, wrong_tag,
      Release("v4.0.0-beta.01", true), Release("v4.00.0"), Release("v4.0.0+"),
      Release("v4.0.0/evil"), Release("v4.0.0-beta."),
      json{{"tag_name", "v4.0.0"}, {"draft", "false"}}, nullptr, encoded}).dump();
  const auto safe = SelectRelease("1.7.7-beta.6", malformed);
  Require(safe.tag == "v1.8.0+build.1" &&
          safe.release_url == encoded["html_url"].get_ref<const std::string&>(),
          "Unsafe URLs and malformed rows must not displace a valid release");
  Require(SelectRelease("1.7.7-beta.6", "{\"message\":\"unexpected\"}").error ==
              CheckError::invalid_response &&
          SelectRelease("1.7.7-beta.6", "[}").error == CheckError::invalid_response,
          "A response other than a valid GitHub releases array is an error");
  Require(SelectRelease("1.7.7.0", betas).error == CheckError::invalid_version,
          "A malformed build version must not report up to date");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--live") {
    const auto result = crossdesk::updates::CheckForUpdate(argv[2]);
    if (result.error != CheckError::none) {
      std::cerr << "Check error " << static_cast<int>(result.error)
                << ", HTTP status " << result.http_status << '\n';
      return 1;
    }
    if (result.tag.empty()) std::cout << "Up to date\n";
    else std::cout << result.tag << '\n' << result.release_url << '\n';
    return 0;
  }
  CheckSelection();
}
