#include "modules/HelperSignature.h"

#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#endif

namespace corevideo::modules::helper_signature {

#if defined(__APPLE__)
namespace {
std::string fromCFString(CFStringRef value) {
  if (value == nullptr) return {};
  char buffer[256] = {};
  return CFStringGetCString(value, buffer, sizeof(buffer), kCFStringEncodingUTF8) ? std::string(buffer) : std::string();
}
}  // namespace

std::optional<std::string> runningTeamIdentifier() {
  SecCodeRef self = nullptr;
  if (SecCodeCopySelf(kSecCSDefaultFlags, &self) != errSecSuccess || self == nullptr) return std::nullopt;
  SecStaticCodeRef staticCode = nullptr;
  const OSStatus copied = SecCodeCopyStaticCode(self, kSecCSDefaultFlags, &staticCode);
  CFRelease(self);
  if (copied != errSecSuccess || staticCode == nullptr) return std::nullopt;
  CFDictionaryRef info = nullptr;
  const OSStatus got = SecCodeCopySigningInformation(staticCode, kSecCSSigningInformation, &info);
  CFRelease(staticCode);
  if (got != errSecSuccess || info == nullptr) return std::nullopt;
  const auto team = static_cast<CFStringRef>(CFDictionaryGetValue(info, kSecCodeInfoTeamIdentifier));
  std::string result = fromCFString(team);
  CFRelease(info);
  if (result.empty()) return std::nullopt;
  return result;
}

Verdict checkSignature(const std::string& path, const std::string& team) {
  CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(path.c_str()),
                                                         static_cast<CFIndex>(path.size()), false);
  if (url == nullptr) return Verdict::Invalid;
  SecStaticCodeRef code = nullptr;
  const OSStatus created = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code);
  CFRelease(url);
  if (created != errSecSuccess || code == nullptr) return Verdict::Invalid;
  const std::string text = "anchor apple generic and certificate leaf[subject.OU] = \"" + team + "\"";
  CFStringRef requirementText = CFStringCreateWithCString(nullptr, text.c_str(), kCFStringEncodingUTF8);
  SecRequirementRef requirement = nullptr;
  const OSStatus parsed = SecRequirementCreateWithString(requirementText, kSecCSDefaultFlags, &requirement);
  CFRelease(requirementText);
  if (parsed != errSecSuccess || requirement == nullptr) {
    CFRelease(code);
    return Verdict::Invalid;
  }
  const OSStatus status =
      SecStaticCodeCheckValidity(code, kSecCSCheckAllArchitectures | kSecCSStrictValidate, requirement);
  CFRelease(requirement);
  CFRelease(code);
  if (status == errSecSuccess) return Verdict::Valid;
  if (status == errSecCSUnsigned) return Verdict::Unsigned;
  if (status == errSecCSReqFailed) return Verdict::WrongTeam;
  return Verdict::Invalid;
}
#else
std::optional<std::string> runningTeamIdentifier() { return std::nullopt; }
Verdict checkSignature(const std::string&, const std::string&) { return Verdict::Invalid; }
#endif

void prewarm(std::vector<std::pair<std::string, std::string>> pathsAndNames) {
  std::thread([items = std::move(pathsAndNames)] {
    for (const auto& item : items) {
      if (!item.first.empty()) (void)refusalFor(item.first, item.second);
    }
  }).detach();
}

}  // namespace corevideo::modules::helper_signature
