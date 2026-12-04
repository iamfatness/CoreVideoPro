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

SecRequirementRef makeRequirement(const std::string& text) {
  if (text.empty()) return nullptr;
  CFStringRef cf = CFStringCreateWithCString(nullptr, text.c_str(), kCFStringEncodingUTF8);
  if (cf == nullptr) return nullptr;
  SecRequirementRef requirement = nullptr;
  const OSStatus status = SecRequirementCreateWithString(cf, kSecCSDefaultFlags, &requirement);
  CFRelease(cf);
  return status == errSecSuccess ? requirement : nullptr;
}

Verdict verdictFor(OSStatus status) {
  if (status == errSecSuccess) return Verdict::Valid;
  if (status == errSecCSUnsigned) return Verdict::Unsigned;
  if (status == errSecCSReqFailed) return Verdict::WrongTeam;
  return Verdict::Invalid;
}
}  // namespace

std::optional<std::string> runningTeamIdentifier() {
  SecCodeRef self = nullptr;
  if (SecCodeCopySelf(kSecCSDefaultFlags, &self) != errSecSuccess || self == nullptr) return std::nullopt;
  // The running code's signature must be valid NOW (dynamic check), not just present on disk.
  if (SecCodeCheckValidity(self, kSecCSDefaultFlags, nullptr) != errSecSuccess) {
    CFRelease(self);
    return std::nullopt;
  }
  CFDictionaryRef info = nullptr;
  const OSStatus got =
      SecCodeCopySigningInformation(reinterpret_cast<SecStaticCodeRef>(self), kSecCSSigningInformation, &info);
  CFRelease(self);
  if (got != errSecSuccess || info == nullptr) return std::nullopt;
  std::string team = fromCFString(static_cast<CFStringRef>(CFDictionaryGetValue(info, kSecCodeInfoTeamIdentifier)));
  CFRelease(info);
  if (!plausibleTeam(team)) return std::nullopt;
  return team;
}

Verdict checkPathWithRequirement(const std::string& path, const std::string& requirementText, bool asBundle) {
  const std::string target = asBundle ? enclosingBundleOfExecutable(path) : path;
  if (target.empty()) return Verdict::Invalid;
  CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(target.c_str()),
                                                         static_cast<CFIndex>(target.size()), asBundle);
  if (url == nullptr) return Verdict::Invalid;
  SecStaticCodeRef code = nullptr;
  const OSStatus created = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code);
  CFRelease(url);
  if (created != errSecSuccess || code == nullptr) return Verdict::Invalid;
  SecRequirementRef requirement = requirementText.empty() ? nullptr : makeRequirement(requirementText);
  if (!requirementText.empty() && requirement == nullptr) {
    CFRelease(code);
    return Verdict::Invalid;
  }
  // A bundle: every nested framework and its resources too (no kSecCSDoNotValidateResources).
  SecCSFlags flags = kSecCSCheckAllArchitectures | kSecCSStrictValidate;
  if (asBundle) flags |= kSecCSCheckNestedCode;
  const OSStatus status = SecStaticCodeCheckValidity(code, flags, requirement);
  if (requirement) CFRelease(requirement);
  CFRelease(code);
  return verdictFor(status);
}

Verdict checkSignature(const std::string& path, const std::string& team) {
  const auto requirement = requirementFor(team);
  if (requirement.empty()) return Verdict::Invalid;
  return checkPathWithRequirement(path, requirement, !enclosingBundleOfExecutable(path).empty());
}

Verdict checkPidWithRequirement(pid_t pid, const std::string& requirementText) {
  CFNumberRef number = CFNumberCreate(nullptr, kCFNumberIntType, &pid);
  const void* keys[] = {kSecGuestAttributePid};
  const void* values[] = {number};
  CFDictionaryRef attributes = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                                  &kCFTypeDictionaryValueCallBacks);
  CFRelease(number);
  SecCodeRef code = nullptr;
  const OSStatus found = SecCodeCopyGuestWithAttributes(nullptr, attributes, kSecCSDefaultFlags, &code);
  CFRelease(attributes);
  if (found != errSecSuccess || code == nullptr) return Verdict::Invalid;
  SecRequirementRef requirement = requirementText.empty() ? nullptr : makeRequirement(requirementText);
  if (!requirementText.empty() && requirement == nullptr) {
    CFRelease(code);
    return Verdict::Invalid;
  }
  const OSStatus status = SecCodeCheckValidity(code, kSecCSDefaultFlags, requirement);
  if (requirement) CFRelease(requirement);
  CFRelease(code);
  return verdictFor(status);
}

Verdict checkRunningProcess(pid_t pid, const std::string& team) {
  const auto requirement = requirementFor(team);
  if (requirement.empty()) return Verdict::Invalid;
  return checkPidWithRequirement(pid, requirement);
}
#else
std::optional<std::string> runningTeamIdentifier() { return std::nullopt; }
Verdict checkSignature(const std::string&, const std::string&) { return Verdict::Invalid; }
Verdict checkRunningProcess(pid_t, const std::string&) { return Verdict::Invalid; }
Verdict checkPathWithRequirement(const std::string&, const std::string&, bool) { return Verdict::Invalid; }
Verdict checkPidWithRequirement(pid_t, const std::string&) { return Verdict::Invalid; }
#endif

void prewarm(std::vector<std::pair<std::string, std::string>> pathsAndNames) {
  std::thread([items = std::move(pathsAndNames)] {
    for (const auto& item : items) {
      if (!item.first.empty()) (void)refusalFor(item.first, item.second);
    }
  }).detach();
}

}  // namespace corevideo::modules::helper_signature
