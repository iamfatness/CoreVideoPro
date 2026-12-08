#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace corevideo::modules {

struct RecordingEditAsset {
  std::filesystem::path path;
  std::string name;
  int width, height, channels;
  int64_t firstPicture, end; // 100 ns on the shared recording epoch
};

class RecordingCutTimeline {
  struct Cut { int64_t pts; std::string scene, source, composition; };
  std::vector<Cut> cuts_;

  static std::string attribute(const std::string& value) {
    std::string result;
    for (unsigned char c : value) {
      switch (c) {
        case '&': result += "&amp;"; break;
        case '<': result += "&lt;"; break;
        case '>': result += "&gt;"; break;
        case '"': result += "&quot;"; break;
        default: if (c >= 32) result += static_cast<char>(c);
      }
    }
    return result;
  }

  static std::string mediaUrl(const std::filesystem::path& path) {
    const auto bytes = std::filesystem::absolute(path).generic_u8string();
    const bool network = bytes.size() >= 2 && bytes[0] == '/' && bytes[1] == '/';
    std::string url = network ? "file:" : "file://localhost";
    if (!network && bytes[0] != '/') url += '/';
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : bytes) {
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
          c == '-' || c == '_' || c == '.' || c == '~' || c == '/' || c == ':') url += static_cast<char>(c);
      else { url += '%'; url += hex[c >> 4]; url += hex[c & 15]; }
    }
    return url;
  }

 public:
  void observe(int64_t pts, const std::string& scene, const std::string& source, const std::string& composition) {
    if (cuts_.empty() || cuts_.back().scene != scene || cuts_.back().source != source || cuts_.back().composition != composition)
      cuts_.push_back({pts, scene, source, composition});
  }

  bool write(const RecordingEditAsset& program, const std::map<std::string, RecordingEditAsset>& isos, int fps) const {
    if (cuts_.empty() || fps <= 0) return false;
    const auto frame = [fps](int64_t ticks) { return (ticks * fps + 5'000'000) / 10'000'000; };
    const auto time = [fps](int64_t n) { return std::to_string(n) + "/" + std::to_string(fps) + "s"; };
    const auto length = (std::max)(int64_t{1}, frame(program.end));
    const auto path = program.path.parent_path() / "Program cuts.fcpxml";
    const auto temporary = program.path.parent_path() / "Program cuts.fcpxml.tmp";
    try {
      std::ofstream xml;
      xml.exceptions(std::ios::failbit | std::ios::badbit);
      xml.open(temporary, std::ios::binary | std::ios::trunc);
      xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE fcpxml>\n<fcpxml version=\"1.9\">\n<resources>\n";
      std::map<std::string, std::string> ids;
      const auto asset = [&](const RecordingEditAsset& a, const std::string& id, bool video) {
        if (video) xml << "<format id=\"f" << id << "\" name=\"FFVideoFormatRateUndefined\" width=\"" << a.width
                       << "\" height=\"" << a.height << "\" frameDuration=\"1/" << fps << "s\"/>\n";
        xml << "<asset id=\"" << id << "\" name=\"" << attribute(a.name) << "\" start=\"0s\" duration=\""
            << time((std::max)(int64_t{1}, frame(a.end))) << "\"";
        if (video) xml << " hasVideo=\"1\" format=\"f" << id << "\"";
        if (a.channels) xml << " hasAudio=\"1\" audioSources=\"1\" audioChannels=\"" << a.channels << "\"";
        xml << "><media-rep kind=\"original-media\" src=\"" << mediaUrl(a.path) << "\"/></asset>\n";
      };
      asset(program, "pgm", true);
      if (program.channels) asset(program, "mix", false);
      for (const auto& [source, a] : isos) {
        auto id = "iso" + std::to_string(ids.size() + 1);
        ids.emplace(source, id);
        asset(a, id, true);
      }
      const auto title = program.path.parent_path().filename().u8string();
      xml << "</resources>\n<library><event name=\"CoreVideo ISO recording\"><project name=\""
          << attribute(std::string(title.begin(), title.end())) << " - Program cuts\"><sequence format=\"fpgm\" tcStart=\"0s\" tcFormat=\"NDF\" duration=\""
          << time(length) << "\"><spine>\n";
      const auto clip = [&](int64_t begin, int64_t end, const std::string& id, const RecordingEditAsset& a, const std::string& label) {
        if (end <= begin) return;
        xml << "<clip name=\"" << attribute(label) << "\" format=\"fpgm\" offset=\"" << time(begin)
            << "\" start=\"" << time(begin) << "\" duration=\"" << time(end - begin) << "\">"
            << "<video ref=\"" << id << "\" offset=\"0s\" start=\"0s\" duration=\"" << time(frame(a.end)) << "\"/>";
        if (begin == 0 && program.channels)
          xml << "<clip lane=\"1\" name=\"Program mix\" offset=\"0s\" start=\"0s\" duration=\"" << time(length)
              << "\"><audio ref=\"mix\" offset=\"0s\" start=\"0s\" duration=\"" << time(length) << "\"/></clip>";
        xml << "</clip>\n";
      };
      int64_t begin = 0;
      for (size_t i = 0; i < cuts_.size(); ++i) {
        const auto& cut = cuts_[i];
        const auto end = i + 1 == cuts_.size() ? length : (std::min)(length, frame(cuts_[i+1].pts));
        const auto& scene = cut.scene.empty() ? program.name : cut.scene;
        auto iso = isos.find(cut.source);
        if (iso != isos.end() && end > begin) {
          const auto& a = iso->second;
          const auto in = std::clamp(frame(a.firstPicture), begin, end);
          const auto out = std::clamp(frame(a.end), in, end);
          clip(begin, in, "pgm", program, scene);
          clip(in, out, ids.at(cut.source), a, a.name);
          begin = out;
        }
        clip(begin, end, "pgm", program, scene);
        begin = end;
      }
      xml << "</spine></sequence></project></event></library>\n</fcpxml>\n";
      xml.close();
      std::filesystem::rename(temporary, path);
      return true;
    } catch (...) {
      std::error_code ignored;
      std::filesystem::remove(temporary, ignored);
      throw;
    }
  }
};

}  // namespace corevideo::modules
