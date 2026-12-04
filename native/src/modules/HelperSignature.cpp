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

Outcome outcomeFor(OSStatus status) {
  if (status == errSecSuccess) return {Verdict::Valid, 0};
  if (status == errSecCSUnsigned) return {Verdict::Unsigned, static_cast<int>(status)};
  if (status == errSecCSReqFailed) return {Verdict::WrongTeam, static_cast<int>(status)};
  return {Verdict::Invalid, static_cast<int>(status)};
}

// Never touch the network (OCSP/revocation): an offline show Mac must not block or fail a start.
constexpr SecCSFlags kNoNetwork = kSecCSNoNetworkAccess;
}  // namespace

TeamResult runningTeamIdentifier() {
  SecCodeRef self = nullptr;
  const OSStatus copied = SecCodeCopySelf(kSecCSDefaultFlags, &self);
  if (copied != errSecSuccess || self == nullptr) return {std::nullopt, static_cast<int>(copied)};
  // The running code's signature must be valid NOW (dynamic check), not just present on disk.
  const OSStatus valid = SecCodeCheckValidity(self, kNoNetwork, nullptr);
  if (valid != errSecSuccess) {
    CFRelease(self);
    return {std::nullopt, static_cast<int>(valid)};
  }
  CFDictionaryRef info = nullptr;
  const OSStatus got =
      SecCodeCopySigningInformation(reinterpret_cast<SecStaticCodeRef>(self), kSecCSSigningInformation, &info);
  CFRelease(self);
  if (got != errSecSuccess || info == nullptr) return {std::nullopt, static_cast<int>(got)};
  std::string team = fromCFString(static_cast<CFStringRef>(CFDictionaryGetValue(info, kSecCodeInfoTeamIdentifier)));
  CFRelease(info);
  if (!plausibleTeam(team)) return {std::nullopt, static_cast<int>(errSecCSReqFailed)};  // no or odd team
  return {team, 0};
}

std::string securityMessage(int status) {
  if (status == 0) return {};
  CFStringRef text = SecCopyErrorMessageString(static_cast<OSStatus>(status), nullptr);
  if (text == nullptr) return {};
  std::string result = fromCFString(text);
  CFRelease(text);
  return result;
}

Outcome checkPathWithRequirement(const std::string& path, const std::string& requirementText, bool asBundle) {
  const std::string target = asBundle ? enclosingBundleOfExecutable(path) : path;
  if (target.empty()) return {Verdict::Invalid, 0};
  CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(target.c_str()),
                                                         static_cast<CFIndex>(target.size()), asBundle);
  if (url == nullptr) return {Verdict::Invalid, 0};
  SecStaticCodeRef code = nullptr;
  const OSStatus created = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code);
  CFRelease(url);
  if (created != errSecSuccess || code == nullptr) return outcomeFor(created == errSecSuccess ? errSecCSInternalError : created);
  SecRequirementRef requirement = requirementText.empty() ? nullptr : makeRequirement(requirementText);
  if (!requirementText.empty() && requirement == nullptr) {
    CFRelease(code);
    return {Verdict::Invalid, static_cast<int>(errSecCSReqInvalid)};
  }
  // A bundle: every nested framework and its resources too (no kSecCSDoNotValidateResources).
  SecCSFlags flags = kSecCSCheckAllArchitectures | kSecCSStrictValidate | kNoNetwork;
  if (asBundle) flags |= kSecCSCheckNestedCode;
  const OSStatus status = SecStaticCodeCheckValidity(code, flags, requirement);
  if (requirement) CFRelease(requirement);
  CFRelease(code);
  return outcomeFor(status);
}

Outcome checkSignature(const std::string& path, const std::string& team) {
  const auto requirement = requirementFor(team);
  if (requirement.empty()) return {Verdict::Invalid, static_cast<int>(errSecCSReqInvalid)};
  return checkPathWithRequirement(path, requirement, !enclosingBundleOfExecutable(path).empty());
}

Outcome checkPidWithRequirement(pid_t pid, const std::string& requirementText) {
  CFNumberRef number = CFNumberCreate(nullptr, kCFNumberIntType, &pid);
  const void* keys[] = {kSecGuestAttributePid};
  const void* values[] = {number};
  CFDictionaryRef attributes = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                                  &kCFTypeDictionaryValueCallBacks);
  CFRelease(number);
  SecCodeRef code = nullptr;
  const OSStatus found = SecCodeCopyGuestWithAttributes(nullptr, attributes, kSecCSDefaultFlags, &code);
  CFRelease(attributes);
  if (found != errSecSuccess || code == nullptr) return outcomeFor(found == errSecSuccess ? errSecCSInternalError : found);
  SecRequirementRef requirement = requirementText.empty() ? nullptr : makeRequirement(requirementText);
  if (!requirementText.empty() && requirement == nullptr) {
    CFRelease(code);
    return {Verdict::Invalid, static_cast<int>(errSecCSReqInvalid)};
  }
  const OSStatus status = SecCodeCheckValidity(code, kNoNetwork, requirement);
  if (requirement) CFRelease(requirement);
  CFRelease(code);
  return outcomeFor(status);
}

Outcome checkRunningProcess(pid_t pid, const std::string& team) {
  const auto requirement = requirementFor(team);
  if (requirement.empty()) return {Verdict::Invalid, static_cast<int>(errSecCSReqInvalid)};
  return checkPidWithRequirement(pid, requirement);
}
#else
TeamResult runningTeamIdentifier() { return {}; }
Outcome checkSignature(const std::string&, const std::string&) { return {}; }
Outcome checkRunningProcess(pid_t, const std::string&) { return {}; }
Outcome checkPathWithRequirement(const std::string&, const std::string&, bool) { return {}; }
Outcome checkPidWithRequirement(pid_t, const std::string&) { return {}; }
std::string securityMessage(int) { return {}; }
#endif

void prewarm(std::vector<std::pair<std::string, std::string>> pathsAndNames) {
  std::thread([items = std::move(pathsAndNames)] {
    for (const auto& item : items) {
      if (!item.first.empty()) (void)refusalFor(item.first, item.second);
    }
  }).detach();
}

}  // namespace corevideo::modules::helper_signature
