#pragma once

#include <windows.h>
#include <filesystem>
#include <string>
#include <vector>

namespace corevideo::edge {

// Start the child inside its own kill-on-close job atomically with
// CreateProcess. Only the unnamed channel crosses the handle boundary.
// The caller owns these handles, including a job created on partial failure.
inline bool launchIsolatedChild(HANDLE& job, HANDLE& process, HANDLE mapping,
                                const std::filesystem::path& exe, std::wstring args, wchar_t* environment) {
  job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    return false;
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
  std::vector<BYTE> storage(bytes);
  si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &bytes)) return false;
  PROCESS_INFORMATION pi{};
  const bool ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                      &mapping, sizeof(HANDLE), nullptr, nullptr) &&
      UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                      &job, sizeof(HANDLE), nullptr, nullptr) &&
      CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
          CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
          environment, exe.parent_path().c_str(), &si.StartupInfo, &pi);
  DeleteProcThreadAttributeList(si.lpAttributeList);
  if (!ok) return false;
  process = pi.hProcess;
  CloseHandle(pi.hThread);
  return true;
}

}  // namespace corevideo::edge
