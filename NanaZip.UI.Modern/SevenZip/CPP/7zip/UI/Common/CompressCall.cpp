// CompressCall.cpp

#include "StdAfx.h"

#include <wchar.h>

#include "../../../Common/IntToString.h"
#include "../../../Common/MyCom.h"
#include "../../../Common/Random.h"
#include "../../../Common/StringConvert.h"

#include "../../../Windows/DLL.h"
#include "../../../Windows/ErrorMsg.h"
#include "../../../Windows/FileDir.h"
#include "../../../Windows/FileMapping.h"
#include "../../../Windows/MemoryLock.h"
#include "../../../Windows/ProcessUtils.h"
#include "../../../Windows/Synchronization.h"

#include "../FileManager/StringUtils.h"
#include "../FileManager/RegistryUtils.h"

#include <NanaZip.Password.h>

#include <memory>
#include <mutex>

#include "ZipRegistry.h"
#include "CompressCall.h"
#include "ExitCode.h"

using namespace NWindows;

// Trace of the FileManager side of a batch password session
// (k7batch_session_diag.log, same file as the pipe server logs).
static void SssFmDiagLog(const wchar_t *event)
{
  wchar_t temp[MAX_PATH] = {};
  if (::GetTempPathW(MAX_PATH, temp) == 0)
    return;
  UString path(temp);
  path += L"k7batch_session_diag.log";
  HANDLE h = ::CreateFileW(path, FILE_APPEND_DATA,
      FILE_SHARE_READ | FILE_SHARE_WRITE,
      NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return;
  DWORD written = 0;
  ::WriteFile(h, event, (DWORD)(wcslen(event) * sizeof(wchar_t)),
      &written, NULL);
  ::WriteFile(h, L"\r\n", 4, &written, NULL);
  ::CloseHandle(h);
}

#define MY_TRY_BEGIN try {

#define MY_TRY_FINISH } \
  catch(...) { ErrorMessageHRESULT(E_FAIL); return E_FAIL; }

#define MY_TRY_FINISH_VOID } \
  catch(...) { ErrorMessageHRESULT(E_FAIL); }

#define k7zGui  "NanaZip.Universal.Windows.exe"

// 21.07 : we can disable wildcard
// #define ISWITCH_NO_WILDCARD_POSTFIX "w-"
#define ISWITCH_NO_WILDCARD_POSTFIX

#define kShowDialogSwitch  " -ad"
#define kEmailSwitch  " -seml."
#define kArchiveTypeSwitch  " -t"
#define kIncludeSwitch  " -i" ISWITCH_NO_WILDCARD_POSTFIX
#define kArcIncludeSwitches  " -an -ai" ISWITCH_NO_WILDCARD_POSTFIX
#define kHashIncludeSwitches  kIncludeSwitch
#define kStopSwitchParsing  " --"

static NCompression::CInfo m_RegistryInfo;
extern HWND g_HWND;

// Backport from newer 7-Zip ZS temporarily.
UString GetQuotedString(const UString &src)
{
  UString s2 ('\"');
  unsigned bcount = 0;
  wchar_t c; const wchar_t *f = src.Ptr(), *s = f, *b = f;
  // add string considering backslashes before quote (escape them):
  while (1)
  {
    c = *s++;
    switch (c)
    {
      case L'\\':
        // a backslash - save the position and count them up to quote-char or regular char
        if (!bcount) b = s-1;
        bcount++;
      break;
      case L'\0':
        // end of string (it is always quoted, so need to escape backslashes too):
      case L'"':
        // add part before backslash (and unescaped backslashes if some are there):
        s2.AddFrom(f, (unsigned)(s - f - 1));
        f = s;
        if (bcount) {
          // escape backslashes before quote (same count of BS again):
          s2.AddFrom(b, (unsigned)(s - b - 1));
        }
        // done if end of string
        if (c == L'\0') goto done;
        // escape this quote char:
        s2 += L"\\\"";
      break;
      default:
        // a regular character, reset backslash counter
        bcount = 0;
    }
  }
  s2.AddFrom(f, (unsigned)(s - f - 1));
done:
  s2 += '\"';
  return s2;
}

static void ErrorMessage(LPCWSTR message)
{
  MessageBoxW(g_HWND, message, L"NanaZip", MB_ICONERROR | MB_OK);
}

static void ErrorMessageHRESULT(HRESULT res, LPCWSTR s = NULL)
{
  UString s2 = NError::MyFormatMessage(res);
  if (s)
  {
    s2.Add_LF();
    s2 += s;
  }
  ErrorMessage(s2);
}

// **************** SSS Modification Start ****************
// Child 7zG registry. The File Manager starts 7zG with CProcess::Create
// and usually blocks waiting for it; when the main window closes while a
// dialog is still up, that 7zG would otherwise keep its window (and
// taskbar icon) alive with nobody to close it. Every 7zG the File Manager
// starts is registered here and reclaimed on exit: first a polite WM_CLOSE
// to every top-level window of the process (the 7zG dialogs treat WM_CLOSE
// as cancel), then a short grace period, then a hard kill. The registry is
// mutex-protected because the batch extraction loop starts 7zG processes
// from a background thread. It owns a DuplicateHandle copy, never the
// handle the caller waits on, so the reclaim never closes a handle under a
// running wait. Entries are removed by registration id: a closed handle
// value can be reused by a later child.
struct SssChildProcessEntry
{
  unsigned Id;
  HANDLE Handle;
  DWORD ProcessId;
};
static std::mutex g_SssChildProcessesMutex;
static CRecordVector<SssChildProcessEntry> g_SssChildProcesses;
static unsigned g_SssChildProcessNextId = 1;
static bool g_SssShutdownStarted = false; // protected by the mutex

// Takes ownership of 'process' (the registry's own duplicate) on success.
// Returns the registration id, or 0 when the registry did not take the
// handle (the caller keeps it then): no id could be assigned, the File
// Manager exit reclaim already started (late entries are refused so none
// can be stranded in the registry after the last pass), or the entry could
// not be stored. Never throws: an allocation failure must not unwind the
// caller's wait, which has to keep the shared mapping alive for the
// running child.
static unsigned SssRegisterChildProcess(HANDLE process, DWORD processId)
{
  std::lock_guard<std::mutex> lock(g_SssChildProcessesMutex);
  if (g_SssShutdownStarted)
    return 0;
  const unsigned id = g_SssChildProcessNextId++;
  if (id == 0)
    return 0;
  try
  {
    SssChildProcessEntry entry;
    entry.Id = id;
    entry.Handle = process;
    entry.ProcessId = processId;
    g_SssChildProcesses.Add(entry);
  }
  catch (...)
  {
    return 0;
  }
  return id;
}

// Removes the registration and closes the registry's handle. Does nothing
// when the shutdown reclaim already took the entry.
static void SssUnregisterChildProcess(unsigned id)
{
  HANDLE handle = NULL;
  {
    std::lock_guard<std::mutex> lock(g_SssChildProcessesMutex);
    FOR_VECTOR (i, g_SssChildProcesses)
    {
      if (g_SssChildProcesses[i].Id == id)
      {
        handle = g_SssChildProcesses[i].Handle;
        g_SssChildProcesses.Delete(i);
        break;
      }
    }
  }
  if (handle != NULL)
    ::CloseHandle(handle);
}

struct SssChildProcessEnumContext
{
  DWORD ProcessId;
};

static BOOL CALLBACK SssCloseChildWindowProc(HWND hwnd, LPARAM lParam)
{
  DWORD windowPid = 0;
  ::GetWindowThreadProcessId(hwnd, &windowPid);
  const SssChildProcessEnumContext &ctx =
      *reinterpret_cast<const SssChildProcessEnumContext *>(lParam);
  if (windowPid == ctx.ProcessId)
  {
    ::PostMessageW(hwnd, WM_CLOSE, 0, 0);
  }
  return TRUE;
}

// Stops one child: polite WM_CLOSE first (the 7zG dialogs treat WM_CLOSE as
// cancel: progress dialog ModernCancel, classic dialog EndDialog(IDCANCEL)),
// then a short grace period, then a hard kill as a last resort. No registry
// mutex is held while this waits.
static void SssReclaimChildProcess(HANDLE process, DWORD processId)
{
  if (::WaitForSingleObject(process, 0) == WAIT_OBJECT_0)
    return; // already exited
  SssChildProcessEnumContext ctx;
  ctx.ProcessId = processId;
  if (ctx.ProcessId != 0)
  {
    ::EnumWindows(SssCloseChildWindowProc, reinterpret_cast<LPARAM>(&ctx));
  }
  if (::WaitForSingleObject(process, 3000) == WAIT_TIMEOUT)
  {
    ::TerminateProcess(process, 1);
  }
}

static void SssReclaimChildProcessesOnce()
{
  CRecordVector<SssChildProcessEntry> processes;
  {
    std::lock_guard<std::mutex> lock(g_SssChildProcessesMutex);
    processes = g_SssChildProcesses;
    g_SssChildProcesses.Clear();
  }
  FOR_VECTOR (i, processes)
  {
    SssReclaimChildProcess(processes[i].Handle, processes[i].ProcessId);
    ::CloseHandle(processes[i].Handle);
  }
}

// Called when the File Manager is about to exit: close every 7zG it
// started. The flag is set under the registry mutex before the only pass,
// so registration refuses children from this point on; a child created
// between Create and registration is reclaimed by the thread that started
// it (see Call7zGui). With no children open the function returns
// immediately, so a plain File Manager close is not slowed down.
void SssShutdownChildProcesses()
{
  {
    std::lock_guard<std::mutex> lock(g_SssChildProcessesMutex);
    g_SssShutdownStarted = true;
  }
  SssReclaimChildProcessesOnce();
}

// True once the File Manager exit reclaim started. A child ended by that
// reclaim is not a launch failure: the call is cancelled silently (no new
// error box, no summary) while the File Manager closes.
static bool SssIsChildReclaimStarted()
{
  std::lock_guard<std::mutex> lock(g_SssChildProcessesMutex);
  return g_SssShutdownStarted;
}
// **************** SSS Modification End ****************

// Waits for the 7zG process to exit while pumping the message queue:
// without this, the File Manager UI thread blocks in WaitForSingleObject
// and the window goes "Not Responding" whenever 7zG keeps a modal dialog
// (the extract dialog) open for a while. The wait result is returned so a
// failed wait is reported instead of spinning forever.
static HRESULT SssWaitWithMessagePump(HANDLE handle)
{
  for (;;)
  {
    const DWORD wait = ::MsgWaitForMultipleObjects(
        1, &handle, FALSE, INFINITE, QS_ALLINPUT);
    if (wait == WAIT_OBJECT_0)
    {
      return S_OK; // the process exited
    }
    if (wait == WAIT_FAILED)
    {
      return HRESULT_FROM_WIN32(::GetLastError());
    }
    MSG msg;
    while (::PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
    {
      ::TranslateMessage(&msg);
      ::DispatchMessageW(&msg);
    }
  }
}

// The child opens the archive map event while parsing the map switch and
// signals it when it stops using the mapping: CEventSetEnd signals even
// when the map fails to parse, so the event only means the mapping is no
// longer used, not that the extraction succeeded. A child that ends
// without that signal never took the request, and its exit code is not a
// success: 0 or 7zG's own result codes (below 256) mean the work never
// ran; an NTSTATUS exception (high bit set, e.g. STATUS_ORDINAL_NOT_FOUND
// from a DLL load failure) or a larger Win32 error code is the failure.
// The HRESULT never carries the command line, a password or a path.
static HRESULT SssHResultFromChildExitBeforeHandshake(HANDLE processHandle)
{
  DWORD exitCode = 0;
  if (!::GetExitCodeProcess(processHandle, &exitCode))
    return HRESULT_FROM_WIN32(::GetLastError());
  if (exitCode & 0x80000000u)
  {
    // A pre-handshake exit code that happens to equal E_ABORT is not a
    // cancel: the child never reached the handover, so keep it a failure.
    if (exitCode == (DWORD)E_ABORT)
      return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
    return (HRESULT)exitCode; // NTSTATUS exception or HRESULT
  }
  if (exitCode > 0xFF)
    return HRESULT_FROM_WIN32(exitCode); // Win32 startup error code
  return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
}

// A cancelled call: either the user stopped the 7zG dialog after the map
// event (NExitCode::kUserBreak), or the File Manager exit reclaim stopped
// the child before that event. Silent by design: no error box, no summary.
static bool SssIsCancelled(HRESULT result)
{
  return result == E_ABORT;
}

// SSS Modification: waitProcessAfterEvent / shellHostMode.
// shellHostMode is true when the caller is an in-process shell extension:
// IExplorerCommand::Invoke runs on the explorer.exe UI thread, so nothing
// here may block that thread and -sspid must not be injected (the current
// pid would be explorer.exe). waitProcessAfterEvent is the matching wait
// policy for the "waitFinish == false && event != NULL" branch: false
// restores the original 7-Zip behaviour (wait for the map event only),
// true keeps the SSS behaviour needed by the File Manager batch session
// (wait for 7zG to really exit, pumping messages).
static HRESULT Call7zGui(const UString &params,
    // LPCWSTR curDir,
    bool waitFinish,
    NSynchronization::CBaseEvent *event,
    bool waitProcessAfterEvent = true,
    bool shellHostMode = false,
    bool reportExtractCancel = false)
{
  UString imageName = fs2us(NWindows::NDLL::GetModuleDirPrefix());
  imageName += k7zGui;

  // Pass our own PID so 7zG can watch us: if the File Manager dies
  // (crash or forced kill), every 7zG it started shuts itself down
  // instead of leaving its dialogs behind (see GUI.cpp).
  //
  // The switch must go BEFORE the "--" stop-parsing marker: everything
  // after "--" is treated as a file path, so appending "-sspid<pid>"
  // at the end made 7zG scan a nonexistent "-sspid<pid>" file (the
  // "cannot find the file" message) and left g_SssParentPid at 0,
  // silently disabling the parent watch on the compress path. Paths
  // without "--" (extract, hash, benchmark) keep the plain append.
  //
  // Shell extension calls skip this: their host is explorer.exe, so the
  // switch would make 7zG watch the whole shell instead of the File
  // Manager, and the extract would be tied to explorer's lifetime.
  UString fullParams = params;
  if (!shellHostMode)
  {
    UString sspid = L" -sspid";
    sspid.Add_UInt32(::GetCurrentProcessId());
    const int stopSwitchPos = fullParams.Find(L" --");
    if (stopSwitchPos >= 0)
      fullParams.Insert((unsigned)stopSwitchPos, sspid);
    else
      fullParams += sspid;
  }

  // The File Manager exit reclaim already started: do not start another
  // 7zG (the extraction loop would otherwise launch the next archive after
  // the reclaim pass ran).
  if (!shellHostMode && SssIsChildReclaimStarted())
    return E_ABORT;

  CProcess process;
  const WRes wres = process.Create(imageName, fullParams, NULL); // curDir);
  if (wres != 0)
  {
    // The caller reports the failure (one message box per failed call).
    return HRESULT_FROM_WIN32(wres);
  }

  // The original handle stays owned by CProcess (implicit HANDLE borrow)
  // and is closed when this function returns, after the wait. The File
  // Manager shutdown registry gets a duplicate of its own, so its reclaim
  // never closes the handle a wait is running on; the shell host has no
  // such reclaim. CHandle owns the duplicate until the registry took it.
  const HANDLE processHandle = process;
  unsigned childId = 0;
  if (!shellHostMode)
  {
    HANDLE reclaimHandle = NULL;
    if (::DuplicateHandle(::GetCurrentProcess(), processHandle,
        ::GetCurrentProcess(), &reclaimHandle, 0, FALSE,
        DUPLICATE_SAME_ACCESS))
    {
      CHandle duplicate;
      duplicate.Attach(reclaimHandle);
      const DWORD childPid = ::GetProcessId(processHandle);
      childId = SssRegisterChildProcess(reclaimHandle, childPid);
      if (childId != 0)
        duplicate.Detach(); // the registry owns the duplicate now
      else if (SssIsChildReclaimStarted())
      {
        // The exit reclaim started between Create and registration and
        // refuses late entries: stop this child here, outside the registry
        // mutex, so it is not left behind. The wait below ends cancelled.
        SssReclaimChildProcess(reclaimHandle, childPid);
      }
    }
    else if (SssIsChildReclaimStarted())
    {
      // No duplicate, but the exit reclaim already started: stop this
      // late child through the borrowed original handle
      // (SssReclaimChildProcess never closes it). CProcess keeps owning
      // the handle and the wait below still runs on it.
      SssReclaimChildProcess(processHandle, ::GetProcessId(processHandle));
    }
    // A failed duplicate or registration only means the File Manager exit
    // will not reclaim this child; the wait still runs, so the caller's
    // shared mapping stays alive while 7zG uses it.
  }

  HRESULT result = S_OK;
  bool processExited = false;
  bool handshakeDone = false; // the map event was seen signalled

  if (waitFinish)
  {
    // Wait for 7zG to exit (pumping messages, see above); the map event is
    // checked below.
    result = SssWaitWithMessagePump(processHandle);
    processExited = (result == S_OK);
  }
  else if (event != NULL)
  {
    HANDLE handles[] = { processHandle, *event };
    const DWORD wait = ::WaitForMultipleObjects(
        ARRAY_SIZE(handles), handles, FALSE, INFINITE);
    if (wait == WAIT_FAILED)
    {
      result = HRESULT_FROM_WIN32(::GetLastError());
    }
    else if (wait == WAIT_OBJECT_0)
    {
      // The process handle has the lower index, so it is reported even when
      // both handles are signalled. The event is checked below: a signalled
      // event (quick success) is not a failure, an exit without it ended
      // before the mapping was released.
      processExited = true;
    }
    else
    {
      // The map event was signalled: 7zG stopped using the archive map
      // (not a success signal).
      handshakeDone = true;
      // Shell extension host: waiting for the process would block the
      // explorer.exe UI thread, so return as original 7-Zip does; 7zG
      // manages its own dialogs. Closing our handle does not stop 7zG.
      if (waitProcessAfterEvent)
      {
        // Wait for 7zG to really exit so the batch password session stays
        // alive for all archives, pumping messages to keep the File Manager
        // responsive. A non-zero exit code after the signal (user cancel,
        // 7zG's own error) is 7zG's result, not reported here; only the
        // explicit user break is recognised as a cancel below.
        result = SssWaitWithMessagePump(processHandle);
        processExited = (result == S_OK);
      }
    }
  }
  else
  {
    // Nobody waits on this one (benchmark): the registry duplicate keeps
    // it reclaimable at File Manager exit; CProcess closes the original
    // handle on return.
    return S_OK;
  }

  // The File Manager exit reclaim started while this call had a child in
  // flight: the reclaim flag is set before the child is stopped, so a
  // child it ended (before or after the map event) always lands here with
  // the flag already set, in every branch that saw the process end
  // (waitFinish, or the process handle reported by WaitForMultipleObjects).
  // Such a call is a silent cancel: not S_OK, not a launch failure, no
  // summary; the caller keeps its shared mapping until the wait above
  // returned.
  if (result == S_OK && !shellHostMode && processExited &&
      SssIsChildReclaimStarted())
    result = E_ABORT;

  // An exited child with no map event signal never released the mapping:
  // the request did not run (startup exception or exit 0 without any
  // work), so the exit code is a failure.
  if (result == S_OK && processExited && !handshakeDone && event != NULL)
  {
    const DWORD eventWait = ::WaitForSingleObject(*event, 0);
    if (eventWait == WAIT_FAILED)
      result = HRESULT_FROM_WIN32(::GetLastError());
    else if (eventWait == WAIT_OBJECT_0)
      handshakeDone = true; // quick completion: event signalled at exit
    else
      result = SssHResultFromChildExitBeforeHandshake(processHandle);
  }

  // User cancel of the whole-batch dialog: 7zG stops using the map (map
  // event) and exits with NExitCode::kUserBreak without writing the loop's
  // per-archive cancel mark. Only the File Manager's extraction call that
  // saw the handover and the process end reads that exit code;
  // compression, test and checksum keep their own exit handling, and the
  // shell host never waits for 7zG.
  if (result == S_OK && reportExtractCancel && !shellHostMode &&
      handshakeDone && processExited)
  {
    DWORD exitCode = 0;
    if (::GetExitCodeProcess(processHandle, &exitCode) &&
        exitCode == (DWORD)NExitCode::kUserBreak)
      result = E_ABORT;
  }

  // Release the registry duplicate (if the reclaim did not take it); the
  // original handle is closed by CProcess on return.
  if (childId != 0)
    SssUnregisterChildProcess(childId);
  return result;
}

static void AddLagePagesSwitch(UString &params)
{
  if (ReadLockMemoryEnable())
  #ifndef UNDER_CE
  if (NSecurity::Get_LargePages_RiskLevel() == 0)
  #endif
    params += " -slp";
}

class CRandNameGenerator
{
  CRandom _random;
public:
  CRandNameGenerator() { _random.Init(); }
  void GenerateName(UString &s, const char *prefix)
  {
    s += prefix;
    s.Add_UInt32((UInt32)(unsigned)_random.Generate());
  }
};

static HRESULT CreateMap(const UStringVector &names,
    CFileMapping &fileMapping, NSynchronization::CManualResetEvent &event,
    UString &params)
{
  size_t totalSize = 1;
  {
    FOR_VECTOR (i, names)
      totalSize += (names[i].Len() + 1);
  }
  totalSize *= sizeof(wchar_t);

  CRandNameGenerator random;

  UString mappingName;
  for (;;)
  {
    random.GenerateName(mappingName, "7zMap");
    const WRes wres = fileMapping.Create(PAGE_READWRITE, totalSize, GetSystemString(mappingName));
    if (fileMapping.IsCreated() && wres == 0)
      break;
    if (wres != ERROR_ALREADY_EXISTS)
      return HRESULT_FROM_WIN32(wres);
    fileMapping.Close();
  }

  UString eventName;
  for (;;)
  {
    random.GenerateName(eventName, "7zEvent");
    const WRes wres = event.CreateWithName(false, GetSystemString(eventName));
    if (event.IsCreated() && wres == 0)
      break;
    if (wres != ERROR_ALREADY_EXISTS)
      return HRESULT_FROM_WIN32(wres);
    event.Close();
  }

  params += '#';
  params += mappingName;
  params += ':';
  char temp[32];
  ConvertUInt64ToString(totalSize, temp);
  params += temp;

  params += ':';
  params += eventName;

  LPVOID data = fileMapping.Map(FILE_MAP_WRITE, 0, totalSize);
  if (!data)
    return E_FAIL;
  CFileUnmapper unmapper(data);
  {
    wchar_t *cur = (wchar_t *)data;
    *cur++ = 0; // it means wchar_t strings (UTF-16 in WIN32)
    FOR_VECTOR (i, names)
    {
      const UString &s = names[i];
      unsigned len = s.Len() + 1;
      wmemcpy(cur, (const wchar_t *)s, len);
      cur += len;
    }
  }
  return S_OK;
}

int FindRegistryFormat(const UString &name)
{
  FOR_VECTOR (i, m_RegistryInfo.Formats)
  {
    const NCompression::CFormatOptions &fo = m_RegistryInfo.Formats[i];
    if (name.IsEqualTo_NoCase(GetUnicodeString(fo.FormatID)))
      return i;
  }
  return -1;
}

int FindRegistryFormatAlways(const UString &name)
{
  int index = FindRegistryFormat(name);
  if (index < 0)
  {
    NCompression::CFormatOptions fo;
    fo.FormatID = GetSystemString(name);
    index = m_RegistryInfo.Formats.Add(fo);
  }
  return index;
}

HRESULT CompressFiles(
    const UString &arcPathPrefix,
    const UString &arcName,
    const UString &arcType,
    bool addExtension,
    const UStringVector &names,
    bool email, bool showDialog, bool waitFinish,
    bool shellHostMode)
{
  MY_TRY_BEGIN
  UString params ('a');

  CFileMapping fileMapping;
  NSynchronization::CManualResetEvent event;
  params += kIncludeSwitch;
  RINOK(CreateMap(names, fileMapping, event, params));

  if (!arcType.IsEmpty() && arcType == L"7z")
  {
    int index;
    params += kArchiveTypeSwitch;
    params += arcType;
    m_RegistryInfo.Load();
    index = FindRegistryFormatAlways(arcType);
    if (index >= 0)
    {
      char temp[64];
      const NCompression::CFormatOptions &fo = m_RegistryInfo.Formats[index];

      if (!fo.Method.IsEmpty())
      {
        params += " -m0=";
        params += fo.Method;
      }

      /* Level = 0 is meaningful */
      if (fo.Level != static_cast<UInt32>(-1))
      {
        params += " -mx=";
        ConvertUInt32ToString(fo.Level, temp);
        params += temp;
      }

      if (fo.Dictionary && fo.Dictionary != static_cast<UInt32>(-1))
      {
        params += " -md=";
        ConvertUInt32ToString(fo.Dictionary, temp);
        params += temp;
        params += "b";
      }

      if (fo.BlockLogSize && fo.BlockLogSize != static_cast<UInt32>(-1))
      {
        params += " -ms=";
        ConvertUInt64ToString(1ULL << fo.BlockLogSize, temp);
        params += temp;
        params += "b";
      }

      if (fo.NumThreads && fo.NumThreads != static_cast<UInt32>(-1))
      {
        params += " -mmt=";
        ConvertUInt32ToString(fo.NumThreads, temp);
        params += temp;
      }

      if (!fo.Options.IsEmpty())
      {
        UStringVector strings;
        SplitString(fo.Options, strings);
        FOR_VECTOR (i, strings)
        {
          params += " -m";
          params += strings[i];
        }
      }
    }
  }

  if (email)
    params += kEmailSwitch;

  if (showDialog)
    params += kShowDialogSwitch;

  AddLagePagesSwitch(params);

  if (arcName.IsEmpty())
    params += " -an";

  if (addExtension)
    params += " -saa";
  else
    params += " -sae";

  params += kStopSwitchParsing;
  params.Add_Space();

  if (!arcName.IsEmpty())
  {
    params += GetQuotedString(
    // #ifdef UNDER_CE
      arcPathPrefix +
    // #endif
    arcName);
  }

  // SSS: shellHostMode keyed wait policy - a shell extension call only
  // waits for the archive map event and closes its own handle on return
  // (see Call7zGui); the File Manager keeps waiting for 7zG. A failed
  // launch is reported here, once (Call7zGui only returns the HRESULT);
  // a cancelled call (user break or File Manager exit) stays silent.
  const HRESULT result = Call7zGui(params,
      // (arcPathPrefix.IsEmpty()? 0: (LPCWSTR)arcPathPrefix),
      waitFinish, &event, !shellHostMode, shellHostMode);
  if (FAILED(result) && !SssIsCancelled(result))
    ErrorMessageHRESULT(result);
  return result;
  MY_TRY_FINISH
}

static HRESULT ExtractGroupCommand(const UStringVector &arcPaths, UString &params, bool isHash, bool waitFinish, bool waitProcessAfterEvent = true, bool shellHostMode = false, bool reportExtractCancel = false)
{
  AddLagePagesSwitch(params);
  params += (isHash ? kHashIncludeSwitches : kArcIncludeSwitches);
  CFileMapping fileMapping;
  NSynchronization::CManualResetEvent event;
  HRESULT result = CreateMap(arcPaths, fileMapping, event, params);
  if (result == S_OK)
    result = Call7zGui(params, waitFinish, &event, waitProcessAfterEvent, shellHostMode, reportExtractCancel);
  // The failure goes back to the caller, which reports it once.
  return result;
}

// **************** NanaZip Modification Start ****************
// Path of the per-batch result file written by 7zG; empty when the temp
// path is unavailable or does not fit into MAX_PATH (GetTempPathW then
// returns the required size and truncates the buffer).
static UString SssBatchResultPath(const UString &sessionId)
{
  wchar_t temp[MAX_PATH];
  const DWORD len = ::GetTempPathW(MAX_PATH, temp);
  if (len == 0 || len >= MAX_PATH)
    return UString();
  UString path(temp);
  path += L"sss_batch_result_";
  path += sessionId;
  path += L".txt";
  return path;
}

// Drops the per-batch result file without interpreting it (failed launch
// or silent per-archive run). No-op for an empty session id.
static void SssRemoveBatchResultFile(const UString &sessionId)
{
  if (sessionId.IsEmpty())
    return;
  const UString path = SssBatchResultPath(sessionId);
  if (!path.IsEmpty())
    NFile::NDir::DeleteFileAlways(us2fs(path));
}

// Reads the per-batch result file written by 7zG (one UTF-16 line per
// archive: <code>\t<path>, 0 = extracted, 1 = skipped, 2 = failed) and
// shows the summary, naming the archives that were skipped because no
// verifying password was found. The file is deleted after reading.
static void SssShowBatchResultSummary(const UString &sessionId,
    unsigned total)
{
  const UString path = SssBatchResultPath(sessionId);
  if (path.IsEmpty())
    return;
  HANDLE h = ::CreateFileW(path, GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return;
  const DWORD size = ::GetFileSize(h, NULL);
  std::vector<wchar_t> buf((size / sizeof(wchar_t)) + 1, 0);
  DWORD read = 0;
  if (size >= 2)
  {
    ::ReadFile(h, buf.data(), size - (size & 1), &read, NULL);
  }
  ::CloseHandle(h);
  ::DeleteFileW(path);

  unsigned done = 0;
  unsigned skipped = 0;
  unsigned failed = 0;
  UStringVector skippedNames;
  unsigned rows = 0;
  size_t pos = 0;
  while (pos < buf.size() && buf[pos] != 0)
  {
    // One line: <code>\t<path>\n
    const unsigned code = (unsigned)(buf[pos] - L'0');
    size_t tab = pos + 2; // skip "<code>\t"
    size_t lineEnd = tab;
    while (lineEnd < buf.size() &&
        buf[lineEnd] != L'\n' && buf[lineEnd] != 0)
    {
      lineEnd++;
    }
    UString name(buf.data() + tab);
    name.DeleteFrom((unsigned)(lineEnd - tab));
    if (code == 0)
      done++;
    else if (code == 1)
    {
      skipped++;
      // Show only the file name, not the full path.
      int slash = name.ReverseFind(L'\\');
      if (slash < 0)
        slash = name.ReverseFind(L'/');
      skippedNames.Add(name.Ptr(slash < 0 ? 0 : slash + 1));
    }
    else
      failed++;
    rows++;
    if (buf[lineEnd] == 0)
      break;
    pos = lineEnd + 1;
  }
  // A normal run records exactly one row per archive (open failure,
  // skip, or per-archive result). When rows are missing, 7zG exited
  // before the batch finished (user cancelled the dialog, the File
  // Manager was closed, or the process was killed mid-run). Show nothing
  // in that case: the summary belongs to a completed batch, not to a
  // cancelled or interrupted one.
  if (rows < total)
    return;

  UString msg = L"已解压 ";
  msg.Add_UInt32(done);
  msg += L" 个归档";
  if (skipped > 0)
  {
    msg += L"，跳过 ";
    msg.Add_UInt32(skipped);
    msg += L" 个";
  }
  if (failed > 0)
  {
    msg += L"，";
    msg.Add_UInt32(failed);
    msg += L" 个失败";
  }
  if (skipped > 0 && !skippedNames.IsEmpty())
  {
    msg += L"\n\n无密码跳过：\n";
    FOR_VECTOR (i, skippedNames)
    {
      msg += skippedNames[i];
      if (i + 1 < skippedNames.Size())
        msg += L"\n";
    }
  }
  ::MessageBoxW(0, msg, L"批量解压", MB_ICONINFORMATION);
}

// void ExtractArchives(const UStringVector &arcPaths, const UString &outFolder, bool showDialog, bool elimDup, UInt32 writeZone);
// SSS Modification: returns S_OK once 7zG was started and signalled the
// archive map event (mapping no longer used; not an extraction success
// signal), or the failure HRESULT when 7zG could not be started or ended
// before that signal (exit code 0 included). The error message carries
// only the HRESULT. IExplorerCommand::Invoke passes the failure on.
// E_ABORT: cancelled, not failed - the user closed the 7zG dialog after
// the handover, or the File Manager exit reclaim stopped 7zG; reported
// without an error box and without a summary.
HRESULT ExtractArchives(const UStringVector &arcPaths, const UString &outFolder, bool showDialog, bool elimDup, UInt32 writeZone, bool smartExtract, bool openFolder, UInt32 overwriteMode, bool waitFinish, bool suppressDelete, bool useDlgState, const UString &releaseBeforeDeleteMarker, const UString &passwordSessionId, bool forceDeleteAfter, bool shellHostMode)
// **************** NanaZip Modification End ****************
{
  MY_TRY_BEGIN
  // No archive paths: nothing was selected to extract. Report it instead
  // of starting 7zG with an empty map and claiming success.
  if (arcPaths.IsEmpty())
    return E_INVALIDARG;
  // Batch password session: when this call extracts more than one archive
  // and automatic lookup is enabled (and no session id was passed in),
  // start a session whose prefetch thread reads the password book once and
  // queries the cloud per archive, and whose pipe serves those candidates
  // to the 7zG process. 7zG never sees passwords on the command line.
  std::unique_ptr<NanaZipPassword::BatchSessionScope> batchScope;
  UString effectiveSessionId = passwordSessionId;
  // Multi-archive calls and non-dialog calls (right-click "extract here")
  // run silently: they get a batch password session when automatic lookup
  // is enabled. A single-archive call that shows the extract dialog keeps
  // the interactive path (dialog + password box) unchanged.
  // SSS: a shell extension call never starts a session. The session
  // object (prefetch + pipe threads) would be owned by explorer.exe and
  // the whole thing exists only to serve the 7zG process this call waits
  // for; the shell host does not wait. Without a session id 7zG does its
  // own automatic password lookup from the registry settings and falls
  // back to the password page when nothing matches (see also the
  // -sssid / -sspid handling below).
  if (!shellHostMode &&
      effectiveSessionId.IsEmpty() &&
      (arcPaths.Size() > 1 || !showDialog))
  {
    bool autoQueryCloud = false;
    bool autoMatchLocal = false;
    DWORD matchPriority = 0;
    NanaZipPassword::ReadAutomaticPasswordSettings(
        autoQueryCloud, autoMatchLocal, matchPriority);
    if (autoQueryCloud || autoMatchLocal)
    {
      std::vector<std::wstring> paths;
      for (unsigned i = 0; i < arcPaths.Size(); i++)
        paths.push_back(std::wstring(arcPaths[i].Ptr()));
      batchScope.reset(new NanaZipPassword::BatchSessionScope(paths));
      effectiveSessionId = UString(batchScope->SessionId().c_str());
      SssFmDiagLog(L"[Q4-FM] session created");
    }
  }
  UString params ('x');
  if (!outFolder.IsEmpty())
  {
    params += " -o";
    params += GetQuotedString(outFolder);
  }
  if (elimDup)
    params += " -spe";
  // **************** NanaZip Modification Start ****************
  if (smartExtract)
    params += " -sps";
  if (openFolder)
    params += " -sre";
  // **************** SSS Modification Start ****************
  // Force an overwrite policy for every archive in this call.
  // NOverwriteMode: kOverwrite=1 -> -aoa, kSkip=2 -> -aos, kRename=3 -> -aou.
  if (overwriteMode != (UInt32)(Int32)-1)
  {
    static const wchar_t * const kAoSwitch[] = { L" -aoa", L" -aos", L" -aou" };
    if (overwriteMode >= 1 && overwriteMode <= 3)
      params += kAoSwitch[overwriteMode - 1];
  }
  // Suppress 7zG's own delete-after-extract: the batch file manager deletes
  // every archive together once the whole batch has finished (see
  // CPanel::SssExtractAll in PanelOperations.cpp). A forced delete request
  // (right-click "extract here (smart) and delete") wins over suppression
  // and is never combined with it.
  if ((suppressDelete || !releaseBeforeDeleteMarker.IsEmpty()) &&
      !forceDeleteAfter)
    params += L" -snd";
  // SSS: right-click "extract here (smart) and delete" - ask 7zG to delete
  // the archive after a successful extraction even when the global
  // DeleteAfterExtract setting is off.
  if (forceDeleteAfter)
    params += L" -sfd";
  // SSS: carry the previous archive's dialog choices into this one
  // (one-by-one extraction loop; see ExtractGUI.cpp SssReadDlgStateFile).
  if (useDlgState)
    params += L" -ssdlg";
  // SSS: the File Manager's batch password session (prefetched candidates
  // served over a named pipe; 7zG never sees passwords on the command
  // line). Empty for normal extraction.
  if (!effectiveSessionId.IsEmpty())
  {
    params += L" -sssid";
    params += GetQuotedString(effectiveSessionId);
  }
  // A file manager that is currently browsing the archive still owns an
  // archive handle. Give 7zG a per-run marker destination in that case:
  // it records a successful delete request but leaves the source untouched.
  // The file manager releases its archive folder first, then consumes the
  // marker and performs the deletion itself.
  if (!releaseBeforeDeleteMarker.IsEmpty())
  {
    // Match 7-Zip's other string switches (for example, -o"<path>").
    // The generated marker is an absolute temporary path and its quoted
    // value is attached directly to this switch.
    params += L" -srd";
    params += GetQuotedString(releaseBeforeDeleteMarker);
  }
  // **************** SSS Modification End ****************
  // **************** NanaZip Modification End ****************
  if (writeZone != (UInt32)(Int32)-1)
  {
    params += " -snz";
    params.Add_UInt32(writeZone);
  }
  if (showDialog)
    params += kShowDialogSwitch;
  SssFmDiagLog(L"[Q4-FM] ExtractGroupCommand begin");
  // SSS: only the File Manager host waits for 7zG to exit (batch session
  // lifetime). A shell extension call returns as soon as the map event
  // fires, so explorer.exe stays responsive; a failed launch is still
  // returned (IExplorerCommand::Invoke hands it to Explorer).
  const HRESULT result = ExtractGroupCommand(arcPaths, params, false, waitFinish,
      !shellHostMode, // waitProcessAfterEvent
      shellHostMode,
      true); // reportExtractCancel: whole-batch dialog kUserBreak is a cancel
  if (SssIsCancelled(result))
    SssFmDiagLog(L"[Q4-FM] 7zG cancelled"); // user break or exit reclaim
  else if (FAILED(result))
    SssFmDiagLog(L"[Q4-FM] 7zG launch failed");
  else if (shellHostMode)
    SssFmDiagLog(L"[Q4-FM] 7zG handover"); // returned at the map event
  else
    SssFmDiagLog(L"[Q4-FM] 7zG wait returned"); // 7zG process exited
  // batchScope (if any) is destroyed here: the scope destructor stops the
  // session and joins the prefetch/pipe threads. The trace marks each
  // joined stage so a hang can be attributed to the exact thread.
  batchScope.reset();
  SssFmDiagLog(L"[Q4-FM] session cleaned");
  if (FAILED(result))
  {
    // 7zG never took the request (could not be started, or ended before
    // the map event), or the run was cancelled (user closed the dialog, or
    // the File Manager exit reclaim stopped it): there is no per-archive
    // result, so drop the result file. A cancel stays silent; a
    // launch/wait failure is reported instead of a success summary.
    SssRemoveBatchResultFile(effectiveSessionId);
    if (!SssIsCancelled(result))
      ErrorMessageHRESULT(result);
    return result;
  }
  // The File Manager exit reclaim may have started while batchScope was
  // being destroyed: drop the summary, the call ends as a silent cancel.
  if (!shellHostMode && SssIsChildReclaimStarted())
  {
    SssRemoveBatchResultFile(effectiveSessionId);
    return E_ABORT;
  }
  // **************** NanaZip Modification Start ****************
  // Multi-archive dialog path: 7zG wrote one result line per archive
  // (extracted / skipped / failed); show the summary here, naming the
  // archives that were skipped for lack of a verifying password. The silent
  // one-by-one path (loop in PanelOperations) reports its own summary, so
  // just drop the result file written by 7zG.
  if (showDialog && !effectiveSessionId.IsEmpty())
    SssShowBatchResultSummary(effectiveSessionId, arcPaths.Size());
  else
    SssRemoveBatchResultFile(effectiveSessionId);
  // **************** NanaZip Modification End ****************
  return S_OK;
  MY_TRY_FINISH
}


void TestArchives(const UStringVector &arcPaths, bool hashMode, bool shellHostMode)
{
  MY_TRY_BEGIN
  UString params ('t');
  if (hashMode)
  {
    params += kArchiveTypeSwitch;
    params += "hash";
  }
  const HRESULT result = ExtractGroupCommand(arcPaths, params, false, false, !shellHostMode, shellHostMode);
  if (FAILED(result) && !SssIsCancelled(result))
    ErrorMessageHRESULT(result);
  MY_TRY_FINISH_VOID
}


void CalcChecksum(const UStringVector &paths,
    const UString &methodName,
    const UString &arcPathPrefix,
    const UString &arcFileName,
    bool shellHostMode)
{
  MY_TRY_BEGIN

  if (!arcFileName.IsEmpty())
  {
    CompressFiles(
      arcPathPrefix,
      arcFileName,
      UString("hash"),
      false, // addExtension,
      paths,
      false, // email,
      false, // showDialog,
      false,  // waitFinish
      shellHostMode // shellHostMode: true = shell host, never wait for 7zG
      );
    return;
  }

  UString params ('h');
  if (!methodName.IsEmpty())
  {
    params += " -scrc";
    params += methodName;
    /*
    if (!arcFileName.IsEmpty())
    {
      // not used alternate method of generating file
      params += " -scrf=";
      params += GetQuotedString(arcPathPrefix + arcFileName);
    }
    */
  }
  const HRESULT result = ExtractGroupCommand(paths, params, true, false, !shellHostMode, shellHostMode);
  if (FAILED(result) && !SssIsCancelled(result))
    ErrorMessageHRESULT(result);
  MY_TRY_FINISH_VOID
}

void Benchmark(bool totalMode)
{
  MY_TRY_BEGIN
  UString params ('b');
  if (totalMode)
    params += " -mm=*";
  AddLagePagesSwitch(params);
  HRESULT result = Call7zGui(params, false, NULL);
  if (result != S_OK && !SssIsCancelled(result))
    ErrorMessageHRESULT(result);
  MY_TRY_FINISH_VOID
}
