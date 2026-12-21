#include "IsoProcess.h"
#include <charconv>

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::string_view arg(argv[1]);
  std::uintptr_t value = 0;
  auto [ptr, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), value);
  if (ec != std::errc{} || ptr != arg.data() + arg.size() || value == 0) return 2;
  return corevideo::edge::runIsoProcess(reinterpret_cast<HANDLE>(value));
}
