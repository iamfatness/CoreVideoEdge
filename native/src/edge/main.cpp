// corevideo-edge: headless CoreVideo Edge node.
//
//   corevideo-edge.exe [--config <edge.json>] [--engine <path> | --fake]
//
// stdin : JSON-line commands      (docs/PROTOCOL.md)
// stdout: JSON-line state/results (docs/PROTOCOL.md) - nothing else is written here
// stderr: diagnostics log
//
// The operator app runs this as a child process. Scripts and tests drive it the
// same way (scripts/validate-edge-iso.mjs).

#include "core/BoundedAsyncLog.h"
#include "edge/EdgeConfig.h"
#include "edge/ControlPipe.h"
#include "edge/EdgeController.h"

#include <windows.h>

#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace {

std::filesystem::path exeDir() {
  wchar_t buffer[MAX_PATH * 4];
  const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
  return std::filesystem::path(std::wstring(buffer, n)).parent_path();
}

void usage() {
  std::cerr << "usage: corevideo-edge [--config <edge.json>] [--engine <path> | --fake] [--version]\n";
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  using namespace corevideo::edge;
  if (argc == 3 && std::wstring_view(argv[1]) == L"--relay-worker") {
    wchar_t* end = nullptr;
    const auto channel = std::wcstoull(argv[2], &end, 10);
    if (!channel || *end) return 2;
    return FeedSender::runChild(channel);
  }
  EdgeOptions options;
  const auto dir = exeDir();
  options.enginePath = utf8Path(dir / "corevideo-zoom-engine.exe");
  for (int i = 1; i < argc; ++i) {
    const std::wstring arg = argv[i];
    if (arg == L"--config" && i + 1 < argc) {
      options.configPath = utf8Path(argv[++i]);
    } else if (arg == L"--engine" && i + 1 < argc) {
#ifdef EDGE_STALL_LAB
      return 2;
#endif
      options.enginePath = utf8Path(argv[++i]);
    } else if (arg == L"--fake") {
      options.fakeEngine = true;
      options.enginePath = utf8Path(dir / "corevideo-zoom-engine-fake.exe");
    } else if (arg == L"--version") {
      std::cout << "corevideo-edge " << EDGE_VERSION << "\n";
      return 0;
    } else {
      usage();
      return 2;
    }
  }
#ifdef EDGE_STALL_LAB
  if (!options.fakeEngine) return 2;
#endif
  if (!options.configPath.empty()) {
    options.config = loadEdgeConfig(options.configPath, options.configErrors);
  } else {
    options.config.displayName = defaultDisplayName();
  }
  for (const auto& error : options.configErrors) corevideo::core::nativeLogf("[config] %s\n", error.c_str());
  corevideo::core::nativeLogf("[edge] corevideo-edge %s engine=%s\n", EDGE_VERSION, options.enginePath.c_str());

  ControlPipe pipe;
  EdgeController controller(std::move(options), [&pipe](std::string line, bool state) {
    pipe.post(std::move(line), state);
  });
  pipe.start([&controller](std::string line) { controller.postCommand(std::move(line)); },
             [&controller] { controller.postEndOfInput(); });
  const int result = controller.run();
  pipe.close();
  return result;
}
