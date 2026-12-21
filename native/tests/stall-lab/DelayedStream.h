#pragma once

#include "Stall.h"
#include <mfidl.h>
#include <wrl.h>
#include <condition_variable>
#include <mutex>

namespace lab {

// Retain the real MF sink, codecs and file. Delay its first byte-stream write
// or flush during Finalize only. The downstream delay itself is synthetic.
inline std::atomic<bool> inFinalize{false};
class DelayedStream final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IMFByteStream> {
  Microsoft::WRL::ComPtr<IMFByteStream> stream_;
  void delay() { if (inFinalize.load()) block("sink", 2); }
 public:
  explicit DelayedStream(IMFByteStream* stream) : stream_(stream) {}
  STDMETHOD(GetCapabilities)(DWORD* v) override { return stream_->GetCapabilities(v); }
  STDMETHOD(GetLength)(QWORD* v) override { return stream_->GetLength(v); }
  STDMETHOD(SetLength)(QWORD v) override { return stream_->SetLength(v); }
  STDMETHOD(GetCurrentPosition)(QWORD* v) override { return stream_->GetCurrentPosition(v); }
  STDMETHOD(SetCurrentPosition)(QWORD v) override { return stream_->SetCurrentPosition(v); }
  STDMETHOD(IsEndOfStream)(BOOL* v) override { return stream_->IsEndOfStream(v); }
  STDMETHOD(Read)(BYTE* p, ULONG n, ULONG* k) override { return stream_->Read(p, n, k); }
  STDMETHOD(BeginRead)(BYTE* p, ULONG n, IMFAsyncCallback* cb, IUnknown* s) override {
    return stream_->BeginRead(p, n, cb, s);
  }
  STDMETHOD(EndRead)(IMFAsyncResult* r, ULONG* n) override { return stream_->EndRead(r, n); }
  STDMETHOD(Write)(const BYTE* p, ULONG n, ULONG* k) override { delay(); return stream_->Write(p, n, k); }
  STDMETHOD(BeginWrite)(const BYTE* p, ULONG n, IMFAsyncCallback* cb, IUnknown* s) override {
    delay();
    return stream_->BeginWrite(p, n, cb, s);
  }
  STDMETHOD(EndWrite)(IMFAsyncResult* r, ULONG* n) override { return stream_->EndWrite(r, n); }
  STDMETHOD(Seek)(MFBYTESTREAM_SEEK_ORIGIN o, LONGLONG d, DWORD f, QWORD* p) override {
    return stream_->Seek(o, d, f, p);
  }
  STDMETHOD(Flush)() override { delay(); return stream_->Flush(); }
  STDMETHOD(Close)() override { return stream_->Close(); }
};

inline HRESULT measureFinalize(IMFSinkWriter* writer) {
  const auto threadId = GetCurrentThreadId();
  std::mutex mutex;
  std::condition_variable cv;
  bool returned = false;
  std::thread watchdog([&] {
    std::unique_lock lock(mutex);
    if (cv.wait_for(lock, std::chrono::seconds(2), [&] { return returned; })) return;
    HANDLE thread = OpenThread(THREAD_TERMINATE, FALSE, threadId);
    const BOOL requested = thread && CancelSynchronousIo(thread);
    const DWORD error = requested ? 0 : GetLastError();
    corevideo::core::nativeLogf("[lab] cancel handle=%d requested=%d error=%lu\n",
                               thread != nullptr, requested, error);
    if (thread) CloseHandle(thread);
  });
  inFinalize = true;
  const auto start = std::chrono::steady_clock::now();
  const HRESULT hr = writer->Finalize();
  const auto elapsed = std::chrono::steady_clock::now() - start;
  inFinalize = false;
  {
    std::lock_guard lock(mutex);
    returned = true;
  }
  cv.notify_all();
  watchdog.join();
  corevideo::core::nativeLogf("[lab] Finalize ms=%lld hr=%ld\n",
      std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), hr);
  return hr;
}
}  // namespace lab
