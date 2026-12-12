#include "stdafx.h"

#include <PipeChannel.h>

using namespace weasel;
using namespace std;
using namespace boost;

#define _ThrowLastError throw ::GetLastError()
#define _ThrowCode(__c) throw __c
#define _ThrowIfNot(__c)                 \
  {                                      \
    DWORD err;                           \
    if ((err = ::GetLastError()) != __c) \
      throw err;                         \
  }

PipeChannelBase::PipeChannelBase(std::wstring&& pn_cmd,
                                 size_t bs = 4 * 1024,
                                 SECURITY_ATTRIBUTES* s = NULL)
    : pname(pn_cmd), buff_size(bs), sa(s) {
  wchar_t exe[MAX_PATH] = {0};
  ::GetModuleFileNameW(NULL, exe, MAX_PATH);
  const wchar_t* base = wcsrchr(exe, L'\\');
  if (_wcsicmp(base ? base + 1 : exe, L"WeaselDeployer.exe") == 0)
    client_timeout = INFINITE;
};

PipeChannelBase::~PipeChannelBase() {
  // Thread-specific pointers are cleaned up automatically
}

bool PipeChannelBase::_Ensure() {
  if (gave_up_at && ::GetTickCount64() - gave_up_at < kClientCooldownMs)
    return false;
  gave_up_at = 0;
  try {
    HANDLE* phandle = _GetPipeHandle();
    if (_Invalid(*phandle)) {
      *phandle = _Connect(pname.c_str());
      return !_Invalid(*phandle);
    }
  } catch (...) {
    return false;
  }

  return true;
}

HANDLE PipeChannelBase::_Connect(const wchar_t* name) {
  HANDLE pipe = INVALID_HANDLE_VALUE;
  // Nova: all instances busy (server stuck): give up after kClientTimeoutMs
  // instead of looping forever on the app's UI thread (nova-windows#18).
  const ULONGLONG start = ::GetTickCount64();
  while (_Invalid(pipe = _TryConnect())) {
    if (client_timeout != INFINITE &&
        ::GetTickCount64() - start > client_timeout) {
      gave_up_at = ::GetTickCount64();
      _ThrowCode(ERROR_PIPE_BUSY);
    }
    ::WaitNamedPipe(name, 500);
  }
  DWORD mode = PIPE_READMODE_MESSAGE;
  if (!SetNamedPipeHandleState(pipe, &mode, NULL, NULL)) {
    _ThrowLastError;
  }
  return pipe;
}

void PipeChannelBase::_Reconnect() {
  HANDLE* phandle = _GetPipeHandle();
  _FinalizePipe(*phandle);
  _Ensure();
}

HANDLE PipeChannelBase::_TryConnect() {
  auto pipe = ::CreateFile(pname.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
  if (!_Invalid(pipe)) {
    // connected to the pipe
    client_pipe = true;
    return pipe;
  }
  // being busy is not really an error since we just need to wait.
  _ThrowIfNot(ERROR_PIPE_BUSY);
  // All pipe instances are busy
  return INVALID_HANDLE_VALUE;
}

DWORD PipeChannelBase::_Io(HANDLE pipe,
                           bool write,
                           void* buf,
                           DWORD len,
                           DWORD* done) {
  *done = 0;
  if (!client_pipe) {
    const BOOL ok = write ? ::WriteFile(pipe, buf, len, done, NULL)
                          : ::ReadFile(pipe, buf, len, done, NULL);
    return ok ? ERROR_SUCCESS : ::GetLastError();
  }
  OVERLAPPED ov = {};
  ov.hEvent = ::CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!ov.hEvent)
    return ::GetLastError();
  BOOL ok = write ? ::WriteFile(pipe, buf, len, NULL, &ov)
                  : ::ReadFile(pipe, buf, len, NULL, &ov);
  DWORD err = ok ? ERROR_SUCCESS : ::GetLastError();
  if (ok || err == ERROR_IO_PENDING) {
    if (!ok &&
        ::WaitForSingleObject(ov.hEvent, client_timeout) == WAIT_TIMEOUT) {
      ::CancelIoEx(pipe, &ov);
      ::GetOverlappedResult(pipe, &ov, done, TRUE);  // wait for the cancel
      ::CloseHandle(ov.hEvent);
      *done = 0;
      gave_up_at = ::GetTickCount64();
      return ERROR_TIMEOUT;
    }
    ok = ::GetOverlappedResult(pipe, &ov, done, FALSE);
    err = ok ? ERROR_SUCCESS : ::GetLastError();
  }
  ::CloseHandle(ov.hEvent);
  return err;
}

size_t PipeChannelBase::_WritePipe(HANDLE pipe, size_t s, char* b) {
  DWORD lwritten = 0;
  const DWORD err = _Io(pipe, true, b, (DWORD)s, &lwritten);
  if (err == ERROR_TIMEOUT) {
    // The server stopped reading: drop this connection, reconnect next time.
    _FinalizePipe(*_GetPipeHandle());
    _ThrowCode(err);
  }
  if (err != ERROR_SUCCESS || lwritten <= 0) {
    ::SetLastError(err);
    _ThrowLastError;
  }
  // Never call blocking FlushFileBuffers on client UI threads: FlushFileBuffers
  // ignores FILE_FLAG_OVERLAPPED and hangs forever if the server pipe is stuck
  // (rime/weasel#1878, #1822). The client immediately reads the reply with
  // timeout.
  if (!client_pipe)
    ::FlushFileBuffers(pipe);
  return lwritten;
}

void PipeChannelBase::_FinalizePipe(HANDLE& p) {
  if (!_Invalid(p)) {
    DisconnectNamedPipe(p);
    CloseHandle(p);
  }
  p = INVALID_HANDLE_VALUE;
}

void PipeChannelBase::_Receive(HANDLE pipe, LPVOID msg, size_t rec_len) {
  auto ctx = _GetContext();
  ctx->has_recv_body = false;
  DWORD lread = 0;
  DWORD err = _Io(pipe, false, msg, (DWORD)rec_len, &lread);
  if (err != ERROR_SUCCESS) {
    if (err != ERROR_MORE_DATA) {
      if (err == ERROR_TIMEOUT && client_pipe)
        _FinalizePipe(*_GetPipeHandle());  // reply may still come: drop it
      _ThrowCode(err);
    }

    memset(ctx->buffer.get(), 0, buff_size);
    err = _Io(pipe, false, ctx->buffer.get(), (DWORD)buff_size, &lread);
    if (err != ERROR_SUCCESS) {
      if (err == ERROR_TIMEOUT && client_pipe)
        _FinalizePipe(*_GetPipeHandle());
      _ThrowCode(err);
    }
    ctx->has_recv_body = true;
  }
  ctx->has_body = false;
}

HANDLE PipeChannelBase::_ConnectServerPipe(std::wstring& pn) {
  HANDLE pipe =
      CreateNamedPipe(pn.c_str(), PIPE_ACCESS_DUPLEX,
                      PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                      PIPE_UNLIMITED_INSTANCES, buff_size, buff_size, 0, sa);
  if (pipe == INVALID_HANDLE_VALUE) {
    _ThrowLastError;
  }
  if (!::ConnectNamedPipe(pipe, NULL)) {
    const DWORD err = ::GetLastError();
    // ERROR_PIPE_CONNECTED means a client connected between CreateNamedPipe and
    // ConnectNamedPipe; treating it as failure leaks a connected pipe with no
    // reader and hangs the client (rime/weasel#1878).
    if (err != ERROR_PIPE_CONNECTED) {
      ::CloseHandle(pipe);
      _ThrowCode(err);
    }
  }
  return pipe;
}
