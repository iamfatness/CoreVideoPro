#ifdef _WIN32
#include <windows.h>

#include <fstream>
#include <cstdio>
#include <string>

namespace {
// The pid goes to a temporary name first, then is renamed into place, so a
// reader never sees the file before it holds the whole pid (#1672).
void writePidFile(const std::string& path) {
  const std::string temporary = path + ".tmp";
  {
    std::ofstream output(temporary, std::ios::trunc);
    output << ::GetCurrentProcessId();
  }
  // A reader holding an older copy open blocks the replace for a moment; retry briefly.
  for (int attempt = 0; attempt < 100; ++attempt) {
    if (::MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
    ::Sleep(10);
  }
}
}  // namespace

// The sender's encoder probe must finish, while its real transport child
// deliberately ignores stdin EOF so the stop path has to terminate it.
//
// #1673: `--hold-stdin-grandchild <pidfile>` is a muxer stand-in that never
// reads stdin and starts a grandchild that inherits stdin and outlives it
// (`--hold-stdin <pidfile>`, 20 s). It replaces `cmd /c ping`, which exited on
// its own (code 1) under a loaded suite before the test reached "live".
int main(int argc, char** argv) {
  if (argc >= 3 && std::string(argv[1]) == "--hold-stdin") {
    writePidFile(argv[2]);
    ::Sleep(20000);
    return 0;
  }
  if (argc >= 3 && std::string(argv[1]) == "--hold-stdin-grandchild") {
    char self[MAX_PATH]{};
    ::GetModuleFileNameA(nullptr, self, MAX_PATH);
    std::string line = std::string("\"") + self + "\" --hold-stdin \"" + argv[2] + "\"";
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = ::GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION grandchild{};
    if (!::CreateProcessA(self, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                          &startup, &grandchild))
      return 3;
    ::CloseHandle(grandchild.hThread);
    ::CloseHandle(grandchild.hProcess);
    ::Sleep(30000);  // never reads stdin; the stop path has to end it
    return 0;
  }
  if (::GetEnvironmentVariableA("COREVIDEO_TEST_SRT_FAULT", nullptr, 0) > 0) {
    const char* input = "";
    for (int i = 1; i + 1 < argc; ++i) {
      if (std::string(argv[i]) == "-i") input = argv[i + 1];
    }
    std::fprintf(stderr, "[h264] error while decoding MB 12 7 %s\n", input);
    std::fprintf(stderr, "[mpegts] Packet corrupt (stream = 0)\n");
    std::fflush(stderr);
    ::Sleep(250);
    return 1;
  }
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "-frames:v") return 0;
  }
  char marker[MAX_PATH]{};
  if (::GetEnvironmentVariableA("COREVIDEO_TEST_FFMPEG_PID_FILE", marker, MAX_PATH) > 0) writePidFile(marker);
  // #1707: a COOPERATIVE transport stand-in: copies everything written to its
  // stdin into a file and exits 0 at EOF, as FFmpeg does after flushing.
  char capture[MAX_PATH]{};
  if (::GetEnvironmentVariableA("COREVIDEO_TEST_FFMPEG_CAPTURE_STDIN", capture, MAX_PATH) > 0) {
    std::ofstream out(capture, std::ios::binary | std::ios::trunc);
    HANDLE in = ::GetStdHandle(STD_INPUT_HANDLE);
    char buffer[65536];
    DWORD got = 0;
    while (::ReadFile(in, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
      out.write(buffer, static_cast<std::streamsize>(got));
      out.flush();
    }
    return 0;
  }
  ::Sleep(30000);
  return 0;
}
#endif
