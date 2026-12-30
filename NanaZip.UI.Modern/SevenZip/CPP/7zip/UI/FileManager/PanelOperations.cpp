// PanelOperations.cpp

#include "StdAfx.h"

#include "../../../Common/DynamicBuffer.h"
#include "../../../Common/StringConvert.h"
#include "../../../Common/Wildcard.h"

#include "../../../Windows/COM.h"
#include "../../../Windows/FileName.h"
#include "../../../Windows/PropVariant.h"
// **************** SSS Modification Start ****************
#include "../../../Windows/Registry.h"
// **************** SSS Modification End ****************

#include "ComboDialog.h"
#include "NanaZip.Modern.h"

#include "FSFolder.h"
#include "FormatUtils.h"
#include "LangUtils.h"
#include "Panel.h"
#include "UpdateCallback100.h"
// **************** SSS Modification Start ****************
#include <ShlObj.h> // SHFileOperationW for batch recycle-bin delete
#include "RegistryUtils.h"
#include "SssBatchFolder.h"
#include "../Common/ZipRegistry.h"
#include "../Common/CompressCall.h"
#include "../../../Windows/FileDir.h"
#include <NanaZip.Password.h>

#include <memory>
// **************** SSS Modification End ****************

#include "resource.h"

using namespace NWindows;
using namespace NFile;
using namespace NName;

#define MY_CAST_FUNC  (void(*)())
// #define MY_CAST_FUNC

#ifndef _UNICODE
extern bool g_IsNT;
#endif

enum EFolderOpType
{
  FOLDER_TYPE_CREATE_FOLDER = 0,
  FOLDER_TYPE_DELETE = 1,
  FOLDER_TYPE_RENAME = 2
};

class CThreadFolderOperations: public CProgressThreadVirt
{
  HRESULT ProcessVirt();
public:
  EFolderOpType OpType;
  UString Name;
  UInt32 Index;
  CRecordVector<UInt32> Indices;

  CMyComPtr<IFolderOperations> FolderOperations;
  CMyComPtr<IProgress> UpdateCallback;
  CUpdateCallback100Imp *UpdateCallbackSpec;

  CThreadFolderOperations(EFolderOpType opType): OpType(opType) {}
  HRESULT DoOperation(CPanel &panel, const UString &progressTitle, const UString &titleError);
};

HRESULT CThreadFolderOperations::ProcessVirt()
{
  NCOM::CComInitializer comInitializer;
  switch (OpType)
  {
    case FOLDER_TYPE_CREATE_FOLDER:
      return FolderOperations->CreateFolder(Name, UpdateCallback);
    case FOLDER_TYPE_DELETE:
      return FolderOperations->Delete(&Indices.Front(), Indices.Size(), UpdateCallback);
    case FOLDER_TYPE_RENAME:
      return FolderOperations->Rename(Index, Name, UpdateCallback);
    default:
      return E_FAIL;
  }
}


HRESULT CThreadFolderOperations::DoOperation(CPanel &panel, const UString &progressTitle, const UString &titleError)
{
  UpdateCallbackSpec = new CUpdateCallback100Imp;
  UpdateCallback = UpdateCallbackSpec;
  UpdateCallbackSpec->ProgressDialog = this;

  WaitMode = true;
  Sync.FinalMessage.ErrorMessage.Title = titleError;

  UpdateCallbackSpec->Init();

  if (panel._parentFolders.Size() > 0)
  {
    const CFolderLink &fl = panel._parentFolders.Back();
    UpdateCallbackSpec->PasswordIsDefined = fl.UsePassword;
    UpdateCallbackSpec->Password = fl.Password;
  }

  MainWindow = panel._mainWindow; // panel.GetParent()
  MainTitle = "NanaZip"; // LangString(IDS_APP_TITLE);
  MainAddTitle = progressTitle + L' ';

  RINOK(Create(progressTitle, MainWindow));
  return Result;
}

#ifndef _UNICODE
typedef int (WINAPI * Func_SHFileOperationW)(LPSHFILEOPSTRUCTW lpFileOp);
#endif

/*
void CPanel::MessageBoxErrorForUpdate(HRESULT errorCode, UINT resourceID)
{
  if (errorCode == E_NOINTERFACE)
    MessageBox_Error_UnsupportOperation();
  else
    MessageBox_Error_HRESULT_Caption(errorCode, LangString(resourceID));
}
*/

void CPanel::DeleteItems(bool NON_CE_VAR(toRecycleBin))
{
  CDisableTimerProcessing disableTimerProcessing(*this);
  CRecordVector<UInt32> indices;
  GetOperatedItemIndices(indices);
  if (indices.IsEmpty())
    return;
  CSelectedState state;
  SaveSelectedState(state);

  #ifndef UNDER_CE
  // WM6 / SHFileOperationW doesn't ask user! So we use internal delete
  if (IsFSFolder() && toRecycleBin)
  {
    bool useInternalDelete = false;
    #ifndef _UNICODE
    if (!g_IsNT)
    {
      CDynamicBuffer<CHAR> buffer;
      FOR_VECTOR (i, indices)
      {
        const AString path (GetSystemString(GetItemFullPath(indices[i])));
        buffer.AddData(path, path.Len() + 1);
      }
      *buffer.GetCurPtrAndGrow(1) = 0;
      SHFILEOPSTRUCTA fo;
      fo.hwnd = GetParent();
      fo.wFunc = FO_DELETE;
      fo.pFrom = (const CHAR *)buffer;
      fo.pTo = 0;
      fo.fFlags = 0;
      if (toRecycleBin)
        fo.fFlags |= FOF_ALLOWUNDO;
      // fo.fFlags |= FOF_NOCONFIRMATION;
      // fo.fFlags |= FOF_NOERRORUI;
      // fo.fFlags |= FOF_SILENT;
      // fo.fFlags |= FOF_WANTNUKEWARNING;
      fo.fAnyOperationsAborted = FALSE;
      fo.hNameMappings = 0;
      fo.lpszProgressTitle = 0;
      /* int res = */ ::SHFileOperationA(&fo);
    }
    else
    #endif
    {
      CDynamicBuffer<WCHAR> buffer;
      unsigned maxLen = 0;
      const UString prefix = GetFsPath();
      FOR_VECTOR (i, indices)
      {
        // L"\\\\?\\") doesn't work here.
        const UString path = prefix + GetItemRelPath2(indices[i]);
        if (path.Len() > maxLen)
          maxLen = path.Len();
        buffer.AddData(path, path.Len() + 1);
      }
      *buffer.GetCurPtrAndGrow(1) = 0;
      if (maxLen >= MAX_PATH)
      {
        if (toRecycleBin)
        {
          MessageBox_Error_LangID(IDS_ERROR_LONG_PATH_TO_RECYCLE);
          return;
        }
        useInternalDelete = true;
      }
      else
      {
        SHFILEOPSTRUCTW fo;
        fo.hwnd = GetParent();
        fo.wFunc = FO_DELETE;
        fo.pFrom = (const WCHAR *)buffer;
        fo.pTo = 0;
        fo.fFlags = 0;
        if (toRecycleBin)
          fo.fFlags |= FOF_ALLOWUNDO;
        fo.fAnyOperationsAborted = FALSE;
        fo.hNameMappings = 0;
        fo.lpszProgressTitle = 0;
        // int res;
        #ifdef _UNICODE
        /* res = */ ::SHFileOperationW(&fo);
        #else
        Func_SHFileOperationW shFileOperationW = (Func_SHFileOperationW)
          MY_CAST_FUNC
          ::GetProcAddress(::GetModuleHandleW(L"shell32.dll"), "SHFileOperationW");
        if (!shFileOperationW)
          return;
        /* res = */ shFileOperationW(&fo);
        #endif
      }
    }
    /*
    if (fo.fAnyOperationsAborted)
      MessageBox_Error_HRESULT_Caption(result, LangString(IDS_ERROR_DELETING));
    */
    if (!useInternalDelete)
    {
      RefreshListCtrl(state);
      return;
    }
  }
  #endif

  // DeleteItemsInternal

  if (!CheckBeforeUpdate(IDS_ERROR_DELETING))
    return;

  UInt32 titleID, messageID;
  UString messageParam;
  if (indices.Size() == 1)
  {
    int index = indices[0];
    messageParam = GetItemRelPath2(index);
    if (IsItem_Folder(index))
    {
      titleID = IDS_CONFIRM_FOLDER_DELETE;
      messageID = IDS_WANT_TO_DELETE_FOLDER;
    }
    else
    {
      titleID = IDS_CONFIRM_FILE_DELETE;
      messageID = IDS_WANT_TO_DELETE_FILE;
    }
  }
  else
  {
    titleID = IDS_CONFIRM_ITEMS_DELETE;
    messageID = IDS_WANT_TO_DELETE_ITEMS;
    messageParam = NumberToString(indices.Size());
  }
  if (::MessageBoxW(GetParent(), MyFormatNew(messageID, messageParam), LangString(titleID), MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
    return;

  CDisableNotify disableNotify(*this);
  {
    CThreadFolderOperations op(FOLDER_TYPE_DELETE);
    op.FolderOperations = _folderOperations;
    op.Indices = indices;
    op.DoOperation(*this,
        LangString(IDS_DELETING),
        LangString(IDS_ERROR_DELETING));
  }
  RefreshTitleAlways();
  RefreshListCtrl(state);
}

BOOL CPanel::OnBeginLabelEdit(LV_DISPINFOW * lpnmh)
{
  int realIndex = GetRealIndex(lpnmh->item);
  if (realIndex == kParentIndex)
    return TRUE;
  if (IsThereReadOnlyFolder())
    return TRUE;
  return FALSE;
}

static bool IsCorrectFsName(const UString &name)
{
  const UString lastPart = name.Ptr((unsigned)(name.ReverseFind_PathSepar() + 1));
  return
      lastPart != L"." &&
      lastPart != L"..";
}

bool CorrectFsPath(const UString &relBase, const UString &path, UString &result);

bool CPanel::CorrectFsPath(const UString &path2, UString &result)
{
  return ::CorrectFsPath(GetFsPath(), path2, result);
}

BOOL CPanel::OnEndLabelEdit(LV_DISPINFOW * lpnmh)
{
  if (lpnmh->item.pszText == NULL)
    return FALSE;
  CDisableTimerProcessing disableTimerProcessing2(*this);

  if (!CheckBeforeUpdate(IDS_ERROR_RENAMING))
    return FALSE;

  UString newName = lpnmh->item.pszText;
  if (!IsCorrectFsName(newName))
  {
    MessageBox_Error_HRESULT(E_INVALIDARG);
    return FALSE;
  }

  if (IsFSFolder())
  {
    UString correctName;
    if (!CorrectFsPath(newName, correctName))
    {
      MessageBox_Error_HRESULT(E_INVALIDARG);
      return FALSE;
    }
    newName = correctName;
  }

  SaveSelectedState(_selectedState);

  int realIndex = GetRealIndex(lpnmh->item);
  if (realIndex == kParentIndex)
    return FALSE;
  const UString prefix = GetItemPrefix(realIndex);


  CDisableNotify disableNotify(*this);
  {
    CThreadFolderOperations op(FOLDER_TYPE_RENAME);
    op.FolderOperations = _folderOperations;
    op.Index = realIndex;
    op.Name = newName;
    /* HRESULTres = */ op.DoOperation(*this,
        LangString(IDS_RENAMING),
        LangString(IDS_ERROR_RENAMING));
    // fixed in 9.26: we refresh list even after errors
    // (it's more safe, since error can be at different stages, so list can be incorrect).
    /*
    if (res != S_OK)
      return FALSE;
    */
  }

  // Can't use RefreshListCtrl here.
  // RefreshListCtrlSaveFocused();
  _selectedState.FocusedName = prefix + newName;
  _selectedState.FocusedName_Defined = true;
  _selectedState.SelectFocused = true;

  // We need clear all items to disable GetText before Reload:
  // number of items can change.
  // DeleteListItems();
  // But seems it can still call GetText (maybe for current item)
  // so we can't delete items.

  _dontShowMode = true;

  PostMsg(kReLoadMessage);
  return TRUE;
}

bool Dlg_CreateFolder(HWND wnd, UString &destName);

void CPanel::CreateFolder()
{
  if (IsHashFolder())
    return;

  if (!CheckBeforeUpdate(IDS_CREATE_FOLDER_ERROR))
    return;

  CDisableTimerProcessing disableTimerProcessing2(*this);
  CSelectedState state;
  SaveSelectedState(state);

  UString newName;
  if (!Dlg_CreateFolder(GetParent(), newName))
    return;

  if (!IsCorrectFsName(newName))
  {
    MessageBox_Error_HRESULT(E_INVALIDARG);
    return;
  }

  if (IsFSFolder())
  {
    UString correctName;
    if (!CorrectFsPath(newName, correctName))
    {
      MessageBox_Error_HRESULT(E_INVALIDARG);
      return;
    }
    newName = correctName;
  }

  HRESULT res;
  CDisableNotify disableNotify(*this);
  {
    CThreadFolderOperations op(FOLDER_TYPE_CREATE_FOLDER);
    op.FolderOperations = _folderOperations;
    op.Name = newName;
    res = op.DoOperation(*this,
        LangString(IDS_CREATE_FOLDER),
        LangString(IDS_CREATE_FOLDER_ERROR));
    /*
    // fixed for 9.26: we must refresh always
    if (res != S_OK)
      return;
    */
  }
  if (res == S_OK)
  {
    int pos = newName.Find(WCHAR_PATH_SEPARATOR);
    if (pos >= 0)
      newName.DeleteFrom((unsigned)(pos));
    if (!_mySelectMode)
      state.SelectedNames.Clear();
    state.FocusedName = newName;
    state.FocusedName_Defined = true;
    state.SelectFocused = true;
  }
  RefreshTitleAlways();
  RefreshListCtrl(state);
}

void CPanel::CreateFile()
{
  if (IsHashFolder())
    return;

  if (!CheckBeforeUpdate(IDS_CREATE_FILE_ERROR))
    return;

  CDisableTimerProcessing disableTimerProcessing2(*this);
  CSelectedState state;
  SaveSelectedState(state);
  UString newName;
#ifdef NANAZIP_MODERN
  K7_COMBO_DIALOG_CONTEXT Context = {};
  {
    // Dialog font size from the registry (mirrors the ExtractDialog font).
    DWORD pt = 0;
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\NanaZip\\Options", 0,
        KEY_READ, &key) == ERROR_SUCCESS)
    {
      DWORD size = sizeof(pt);
      ::RegQueryValueExW(key, L"FontSizeDialog", nullptr, nullptr,
          reinterpret_cast<LPBYTE>(&pt), &size);
      ::RegCloseKey(key);
    }
    Context.FontSizeDialog = pt;
  }
  {
    UString title, staticText, value;
    LangString(IDS_CREATE_FILE, title);
    LangString(IDS_CREATE_FILE_NAME, staticText);
    LangString(IDS_CREATE_FILE_DEFAULT_NAME, value);
    // Fixed-size ABI buffers: truncate before writing so an over-long
    // string can never trigger wcscpy_s failure.
    if (title.Len() >= K7_COMBO_MAX_TEXT_LENGTH)
      title.DeleteFrom(K7_COMBO_MAX_TEXT_LENGTH - 1);
    if (staticText.Len() >= K7_COMBO_MAX_TEXT_LENGTH)
      staticText.DeleteFrom(K7_COMBO_MAX_TEXT_LENGTH - 1);
    if (value.Len() >= K7_COMBO_MAX_TEXT_LENGTH)
      value.DeleteFrom(K7_COMBO_MAX_TEXT_LENGTH - 1);
    wcscpy_s(Context.Title, title.Ptr());
    wcscpy_s(Context.Static, staticText.Ptr());
    wcscpy_s(Context.Value, value.Ptr());
  }
  if (K7ModernShowComboDialog(GetParent(), &Context) < 0 || !Context.OK)
    return;
  newName = Context.Value;
#else
  CComboDialog dlg;
  LangString(IDS_CREATE_FILE, dlg.Title);
  LangString(IDS_CREATE_FILE_NAME, dlg.Static);
  LangString(IDS_CREATE_FILE_DEFAULT_NAME, dlg.Value);

  if (dlg.Create(GetParent()) != IDOK)
    return;

  newName = dlg.Value;
#endif

  CDisableNotify disableNotify(*this);

  if (IsFSFolder())
  {
    UString correctName;
    if (!CorrectFsPath(newName, correctName))
    {
      MessageBox_Error_HRESULT(E_INVALIDARG);
      return;
    }
    newName = correctName;
  }

  HRESULT result = _folderOperations->CreateFile(newName, 0);
  if (result != S_OK)
  {
    MessageBox_Error_HRESULT_Caption(result, LangString(IDS_CREATE_FILE_ERROR));
    // MessageBoxErrorForUpdate(result, IDS_CREATE_FILE_ERROR);
    return;
  }
  int pos = newName.Find(WCHAR_PATH_SEPARATOR);
  if (pos >= 0)
    newName.DeleteFrom((unsigned)pos);
  if (!_mySelectMode)
    state.SelectedNames.Clear();
  state.FocusedName = newName;
  state.FocusedName_Defined = true;
  state.SelectFocused = true;
  RefreshListCtrl(state);
}

void CPanel::RenameFile()
{
  if (!CheckBeforeUpdate(IDS_ERROR_RENAMING))
    return;
  int index = _listView.GetFocusedItem();
  if (index >= 0)
    _listView.EditLabel(index);
}

void CPanel::ChangeComment()
{
  if (IsHashFolder())
    return;
  if (!CheckBeforeUpdate(IDS_COMMENT))
    return;
  CDisableTimerProcessing disableTimerProcessing2(*this);
  int index = _listView.GetFocusedItem();
  if (index < 0)
    return;
  int realIndex = GetRealItemIndex(index);
  if (realIndex == kParentIndex)
    return;
  CSelectedState state;
  SaveSelectedState(state);
  UString comment;
  {
    NCOM::CPropVariant propVariant;
    if (_folder->GetProperty(realIndex, kpidComment, &propVariant) != S_OK)
      return;
    if (propVariant.vt == VT_BSTR)
      comment = propVariant.bstrVal;
    else if (propVariant.vt != VT_EMPTY)
      return;
  }
  UString name = GetItemRelPath2(realIndex);
  UString newComment;
#ifdef NANAZIP_MODERN
  K7_COMBO_DIALOG_CONTEXT Context = {};
  {
    // Dialog font size from the registry (mirrors the ExtractDialog font).
    DWORD pt = 0;
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\NanaZip\\Options", 0,
        KEY_READ, &key) == ERROR_SUCCESS)
    {
      DWORD size = sizeof(pt);
      ::RegQueryValueExW(key, L"FontSizeDialog", nullptr, nullptr,
          reinterpret_cast<LPBYTE>(&pt), &size);
      ::RegCloseKey(key);
    }
    Context.FontSizeDialog = pt;
  }
  {
    UString title = name;
    title += " : ";
    AddLangString(title, IDS_COMMENT);
    UString staticText;
    LangString(IDS_COMMENT2, staticText);
    // Fixed-size ABI buffers: truncate before writing so an over-long
    // string can never trigger wcscpy_s failure.
    if (title.Len() >= K7_COMBO_MAX_TEXT_LENGTH)
      title.DeleteFrom(K7_COMBO_MAX_TEXT_LENGTH - 1);
    if (staticText.Len() >= K7_COMBO_MAX_TEXT_LENGTH)
      staticText.DeleteFrom(K7_COMBO_MAX_TEXT_LENGTH - 1);
    if (comment.Len() >= K7_COMBO_MAX_TEXT_LENGTH)
      comment.DeleteFrom(K7_COMBO_MAX_TEXT_LENGTH - 1);
    wcscpy_s(Context.Title, title.Ptr());
    wcscpy_s(Context.Static, staticText.Ptr());
    wcscpy_s(Context.Value, comment.Ptr());
  }
  if (K7ModernShowComboDialog(GetParent(), &Context) < 0 || !Context.OK)
    return;
  newComment = Context.Value;
#else
  CComboDialog dlg;
  dlg.Title = name;
  dlg.Title += " : ";
  AddLangString(dlg.Title, IDS_COMMENT);
  dlg.Value = comment;
  LangString(IDS_COMMENT2, dlg.Static);
  if (dlg.Create(GetParent()) != IDOK)
    return;
  newComment = dlg.Value;
#endif
  NCOM::CPropVariant propVariant (newComment);

  CDisableNotify disableNotify(*this);
  HRESULT result = _folderOperations->SetProperty(realIndex, kpidComment, &propVariant, NULL);
  if (result != S_OK)
  {
    if (result == E_NOINTERFACE)
      MessageBox_Error_UnsupportOperation();
    else
      MessageBox_Error_HRESULT_Caption(result, L"Set Comment Error");
  }
  RefreshListCtrl(state);
}

// **************** SSS Modification Start ****************
// **************** SSS Modification Start ****************
// Temp file shared between the file manager and 7zG to forward a
// "Yes to All / No to All / Auto rename" overwrite answer to the next
// archive of the same batch. See SssExtractAll below.
// 文件名规则与 7zG 写入端一致（NanaZipPassword::BatchTempMarkerPath）：
// 有会话 id 时带后缀，没有时退回固定名。
static UString SssOwTempFilePath(const UString &sessionId)
{
  return UString(NanaZipPassword::BatchTempMarkerPath(
      L"sss_batch_ow", std::wstring(sessionId.Ptr())).c_str());
}

static UInt32 SssReadOwTempFile(const UString &path)
{
  if (path.IsEmpty())
    return (UInt32)(Int32)-1;
  HANDLE h = ::CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return (UInt32)(Int32)-1;
  char buf[4] = { 0 };
  DWORD read = 0;
  ::ReadFile(h, buf, 2, &read, NULL);
  ::CloseHandle(h);
  if (read >= 1)
  {
    if (buf[0] == 'a')
      return 1; // NOverwriteMode::kOverwrite  -> -aoa
    if (buf[0] == 's')
      return 2; // NOverwriteMode::kSkip      -> -aos
    if (buf[0] == 'u')
      return 3; // NOverwriteMode::kRename    -> -aou
  }
  return (UInt32)(Int32)-1;
}

// 7zG writes %TEMP%\sss_batch_ok.txt when an archive really finished OK
// (see SssWriteBatchOk in NanaZip.Universal ExtractGUI.cpp). The file
// manager deletes the marker before each archive and only marks the archive
// as successfully extracted (and thus deletable) when the marker appears.
static UString SssBatchOkFilePath()
{
  wchar_t temp[MAX_PATH];
  UString p;
  if (::GetTempPathW(MAX_PATH, temp) != 0)
  {
    p = temp;
    p += L"sss_batch_ok.txt";
  }
  return p;
}

static void SssBatchFlowDiagLog(const wchar_t *event)
{
  wchar_t temp[MAX_PATH] = {};
  if (::GetTempPathW(MAX_PATH, temp) == 0)
    return;
  UString path(temp);
  path += L"k7batch_session_diag.log";
  HANDLE h = ::CreateFileW(path, FILE_APPEND_DATA,
      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
      FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return;
  DWORD written = 0;
  ::WriteFile(h, event, (DWORD)(wcslen(event) * sizeof(wchar_t)),
      &written, NULL);
  ::WriteFile(h, L"\r\n", 4, &written, NULL);
  ::CloseHandle(h);
}

// 7zG writes %TEMP%\sss_batch_skip_<sessionid>.txt (the archive's path) when
// the batch password session had no verifying candidate (see SssWriteBatchSkip
// in NanaZip.Universal ExtractCallback.cpp). The name carries the session id,
// produced by the same helper on both sides. The file manager deletes the
// marker before each archive and counts the archive as "skipped" when it
// appears, separately from real extraction errors.
static UString SssSkipFilePath(const UString &sessionId)
{
  return UString(NanaZipPassword::BatchTempMarkerPath(
      L"sss_batch_skip", std::wstring(sessionId.Ptr())).c_str());
}

// Consumes the silent-skip marker: returns true when the archive was
// skipped because no password candidate verified.
static bool SssReadSkipFile(const UString &path)
{
  if (path.IsEmpty())
    return false;
  HANDLE h = ::CreateFileW(path, GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  bool skipped = false;
  if (h != INVALID_HANDLE_VALUE)
  {
    char buf[8] = { 0 };
    DWORD read = 0;
    // The marker carries the archive path (UTF-16), so a non-empty read
    // is enough to distinguish "skipped" from "no marker".
    skipped = ::ReadFile(h, buf, sizeof(buf), &read, NULL) && read >= 2;
    ::CloseHandle(h);
  }
  NDir::DeleteFileAlways(path);
  return skipped;
}

static bool SssReadOkFile(const UString &path)
{
  if (path.IsEmpty())
  {
    SssBatchFlowDiagLog(L"[Q4-FM] ok marker read=false path-empty");
    return false;
  }
  HANDLE h = ::CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
  {
    SssBatchFlowDiagLog(L"[Q4-FM] ok marker read=false open-failed");
    return false;
  }
  char buf[4] = { 0 };
  DWORD read = 0;
  const BOOL readResult = ::ReadFile(h, buf, 2, &read, NULL);
  const DWORD readError = readResult ? ERROR_SUCCESS : ::GetLastError();
  ::CloseHandle(h);
  const bool ok = read >= 1 && buf[0] == '1';
  wchar_t message[160] = {};
  swprintf_s(message, L"[Q4-FM] ok marker read=%d bytes=%lu error=%lu",
      ok ? 1 : 0, (unsigned long)read, (unsigned long)readError);
  SssBatchFlowDiagLog(message);
  return ok;
}

// Path of the cancel marker: 7zG writes %TEMP%\sss_batch_cancel.txt when
// it exits with E_ABORT on the per-archive loop path (see
// SssWriteBatchCancel in ExtractGUI.cpp).
static UString SssCancelFilePath()
{
  wchar_t temp[MAX_PATH];
  UString p;
  if (::GetTempPathW(MAX_PATH, temp) != 0)
  {
    p = temp;
    p += L"sss_batch_cancel.txt";
  }
  return p;
}

// Consumes the cancel marker: returns true when 7zG exited with a user
// cancel (E_ABORT) instead of a real extraction failure. The marker is
// deleted here; it is also deleted before each archive so a stale one
// never affects the next archive.
static bool SssReadCancelFile(const UString &path)
{
  if (path.IsEmpty())
    return false;
  HANDLE h = ::CreateFileW(path, GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return false;
  ::CloseHandle(h);
  NDir::DeleteFileAlways(path);
  return true;
}

// Delete the successfully extracted archives in one shot after the whole
// batch finished. Recycle Bin via SHFileOperationW (single operation), or
// permanently via NDir::DeleteFileAlways.
void SssDeleteBatchArchives(const UStringVector &paths, bool permanently)
{
  if (paths.IsEmpty())
    return;
  if (permanently)
  {
    FOR_VECTOR (i, paths)
      NDir::DeleteFileAlways(us2fs(paths[i]));
    return;
  }
  size_t total = 1; // final NUL
  FOR_VECTOR (i, paths)
    total += paths[i].Len() + 1;
  wchar_t *buf = new wchar_t[total];
  wchar_t *p = buf;
  FOR_VECTOR (i, paths)
  {
    MyStringCopy(p, paths[i]);
    p += paths[i].Len() + 1;
  }
  *p = 0;
  SHFILEOPSTRUCTW fo;
  memset(&fo, 0, sizeof(fo));
  fo.wFunc = FO_DELETE;
  fo.pFrom = buf;
  fo.fFlags = FOF_ALLOWUNDO;
  ::SHFileOperationW(&fo);
  delete[] buf;
}

// SSS: arguments for the background extraction loop. The loop runs on a
// worker thread so the file-manager UI thread keeps pumping messages
// while 7zG runs (otherwise the main window freezes / shows "not
// responding" while a dialog is open). UI updates go back to the panel
// through kSssLoopStateMessage / kSssLoopDoneMessage.
struct CSssLoopArgs
{
  HWND PanelHwnd;
  UStringVector Paths;
  CContextMenuInfo Ci;
  bool IsBatch;       // batch view (per-item status column)
  bool ShowDialog;    // SssExtractAll(true): one dialog for all archives
  bool OneByOne;      // per-archive dialog mode
  UString OwTempFile;
  UString OkFile;
  UString SkipFile;   // silent-skip mark (batch password session)
  UString CancelFile; // cancel mark (7zG wrote E_ABORT on the loop path)
  UString DlgFile;     // per-run extract-dialog state (one-by-one only)
  UString DelFile;     // per-archive delete mark (one-by-one only)
  bool DeleteAfter;
  bool DeletePermanently;
  // Batch password session (prefetched candidates served over a named
  // pipe). Empty when automatic lookup is disabled: 7zG then shows the
  // password dialog as usual.
  UString PasswordSessionId;
};

// Path of the per-run dialog state file shared across the archives of a
// one-by-one extraction loop (7zG writes/reads it - see ExtractGUI.cpp).
static UString SssDlgStateFilePath()
{
  wchar_t temp[MAX_PATH];
  UString p;
  if (::GetTempPathW(MAX_PATH, temp) != 0)
  {
    p = temp;
    p += L"sss_batch_dlg.txt";
  }
  return p;
}

// Per-archive delete mark: 7zG writes '1' here when the dialog asked to
// delete the archive after extraction; the file manager collects the
// marked archives and deletes them all together at the end of the loop.
static UString SssDelFilePath()
{
  wchar_t temp[MAX_PATH];
  UString p;
  if (::GetTempPathW(MAX_PATH, temp) != 0)
  {
    p = temp;
    p += L"sss_batch_del.txt";
  }
  return p;
}

static bool SssReadDelFile(const UString &path)
{
  if (path.IsEmpty())
    return false;
  HANDLE h = ::CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return false;
  char buf[4] = { 0 };
  DWORD read = 0;
  ::ReadFile(h, buf, 2, &read, NULL);
  ::CloseHandle(h);
  return read >= 1 && buf[0] == '1';
}

// SSS: "select files" prompt. The modal box runs its own message loop:
// clicks made while it is up get dispatched straight into the panel's
// WndProc (nested call), which would re-trigger this prompt. A re-entrancy
// guard collapses those nested calls; the drain below then drops any
// toolbar clicks left in the queue (the user already saw the prompt) and
// re-dispatches everything else in FIFO order so no other input is lost.
void CPanel::ShowNoSelectionMessage() const
{
  static bool s_inPrompt = false;
  if (s_inPrompt)
    return; // nested dispatch from the modal box's message loop
  s_inPrompt = true;
  MessageBox_Error_LangID(IDS_SELECT_FILES);
  s_inPrompt = false;
  MSG msg;
  while (::PeekMessageW(&msg, NULL, WM_COMMAND, WM_COMMAND, PM_REMOVE))
  {
    const WORD cmd = (WORD)msg.wParam;
    if (cmd >= 1070 && cmd <= 1073)
      continue; // queued duplicate toolbar click that also needs a selection
    ::TranslateMessage(&msg);
    ::DispatchMessageW(&msg);
  }
}

static void SssPostLoopState(HWND hwnd, unsigned index, unsigned state)
{
  if (::IsWindow(hwnd))
    ::PostMessageW(hwnd, kSssLoopStateMessage, (WPARAM)index, (LPARAM)state);
}

static DWORD WINAPI SssExtractLoopThread(void *param)
{
  CSssLoopArgs *a = (CSssLoopArgs *)param;
  UStringVector okPaths;
  unsigned done = 0;
  unsigned skipped = 0;
  unsigned failed = 0;

  if (a->ShowDialog)
  {
    // One dialog for ALL archives: 7zG shows a single "Extract to..."
    // dialog and extracts every archive into the chosen folder.
    UStringVector all;
    UString firstParent;
    for (unsigned i = 0; i < a->Paths.Size(); i++)
    {
      FString fullPathF;
      FString parentFolder;
      if (NFile::NName::GetFullPath(us2fs(a->Paths[i]), fullPathF) &&
          NFile::NDir::GetOnlyDirPrefix(fullPathF, parentFolder))
      {
        all.Add(fs2us(fullPathF));
        if (i == 0)
          firstParent = fs2us(parentFolder);
      }
    }
    if (!all.IsEmpty())
    {
      for (unsigned i = 0; i < a->Paths.Size(); i++)
        SssPostLoopState(a->PanelHwnd, i, 1);
      const HRESULT hr = ::ExtractArchives(all, firstParent, true, false, a->Ci.WriteZone, true, false, (UInt32)(Int32)-1, true);
      // Dialog mode: 7zG owns the per-archive result, so a started run
      // marks everything as done; a failed launch marks everything failed.
      // A cancel (user closed the dialog, or the File Manager exit reclaim
      // stopped 7zG) leaves every item pending (state 0).
      const unsigned state = (hr == E_ABORT) ? 0 : (FAILED(hr) ? 3 : 2);
      for (unsigned i = 0; i < a->Paths.Size(); i++)
        SssPostLoopState(a->PanelHwnd, i, state);
    }
  }
  else
  {
    // SSS: per-run temp state starts clean.
    if (a->OneByOne)
    {
      NDir::DeleteFileAlways(us2fs(a->OwTempFile));
      NDir::DeleteFileAlways(us2fs(a->DlgFile));
      NDir::DeleteFileAlways(us2fs(a->DelFile));
    }
    // Batch password session: when automatic lookup is enabled and this is
    // a silent batch (not one-by-one), prefetch every archive's candidates
    // (password book once, cloud per archive) on a worker and serve them to
    // the per-archive 7zG processes over a named pipe. 7zG verifies the
    // candidates itself and silently skips archives without a match.
    std::unique_ptr<NanaZipPassword::BatchSessionScope> sessionScope;
    if (!a->PasswordSessionId.IsEmpty())
    {
      std::vector<std::wstring> paths;
      for (unsigned i = 0; i < a->Paths.Size(); i++)
        paths.push_back(std::wstring(a->Paths[i].Ptr()));
      sessionScope.reset(new NanaZipPassword::BatchSessionScope(
          paths, std::wstring(a->PasswordSessionId.Ptr())));
    }
    // Per-batch overwrite policy, shared across archives through a temp
    // file: each archive runs in its own 7zG process, so "Yes to All"
    // picked in one archive is forwarded to the next ones.
    UInt32 batchMode = (UInt32)(Int32)-1; // -1: let 7zG ask
    bool wasCancelled = false; // a dialog cancel / parent shutdown
    for (unsigned i = 0; i < a->Paths.Size(); i++)
    {
      if (!::IsWindow(a->PanelHwnd))
      {
        wasCancelled = true; // panel destroyed: interrupted run
        break; // panel is gone: stop quietly
      }
      SssPostLoopState(a->PanelHwnd, i, 1);
      NDir::DeleteFileAlways(us2fs(a->CancelFile)); // drop stale cancel mark
      bool ok = false;
      bool skippedMark = false;
      bool cancelled = false; // this item was cancelled
      FString fullPathF;
      FString parentFolder;
      if (NFile::NName::GetFullPath(us2fs(a->Paths[i]), fullPathF) &&
          NFile::NDir::GetOnlyDirPrefix(fullPathF, parentFolder))
      {
        UStringVector single;
        single.Add(fs2us(fullPathF));
        if (a->OneByOne)
        {
          // Dialog per archive; advance only on real success (7zG wrote
          // the ok marker). Any cancel or failure stops the sequence.
          // overwriteMode forwards a "to all" overwrite answer from a
          // previous archive; useDlgState carries the previous dialog's
          // choices (path, modes, checkboxes, password) into this one.
          // suppressDelete=true: 7zG must NOT delete yet - the archives
          // marked for deletion are removed together at the end.
          NDir::DeleteFileAlways(us2fs(a->OkFile));
          NDir::DeleteFileAlways(us2fs(a->DelFile)); // this archive's delete mark
          const HRESULT hr = ::ExtractArchives(single, fs2us(parentFolder), true, false, a->Ci.WriteZone, true, false, batchMode, true, true, true);
          // A cancel (user closed the dialog, or the File Manager exit
          // reclaim stopped 7zG) reads no marker: the archive stays pending.
          // A failed launch leaves ok false and adds nothing: no marker is
          // consumed, the loop counts the archive as failed and stops the
          // one-by-one sequence.
          if (hr == E_ABORT)
            cancelled = true;
          else if (SUCCEEDED(hr))
          {
            // The cancel mark wins: a cancelled dialog reads no success /
            // delete / overwrite mark and adds nothing to okPaths.
            cancelled = SssReadCancelFile(a->CancelFile);
            if (!cancelled)
            {
              ok = SssReadOkFile(a->OkFile);
              if (ok && SssReadDelFile(a->DelFile))
                okPaths.Add(fs2us(fullPathF)); // marked for deletion
              if (batchMode == (UInt32)(Int32)-1)
                batchMode = SssReadOwTempFile(a->OwTempFile); // "to all" answer
            }
          }
        }
        else
        {
          if (batchMode == (UInt32)(Int32)-1)
            NDir::DeleteFileAlways(us2fs(a->OwTempFile)); // drop leftovers
          NDir::DeleteFileAlways(us2fs(a->OkFile));       // this archive's marker
          if (!a->PasswordSessionId.IsEmpty())
            NDir::DeleteFileAlways(us2fs(a->SkipFile));   // this archive's skip mark
          SssBatchFlowDiagLog(L"[Q4-FM] ExtractArchives begin");
          const HRESULT hr = ::ExtractArchives(single, fs2us(parentFolder), false, false, a->Ci.WriteZone, true, false, batchMode, true, true, false, UString(), a->PasswordSessionId);
          SssBatchFlowDiagLog(L"[Q4-FM] ExtractArchives returned");
          if (hr == E_ABORT)
          {
            // Cancel (user closed the dialog, or the File Manager exit
            // reclaim stopped 7zG): no marker is read, the archive stays
            // pending and the batch stops.
            SssBatchFlowDiagLog(L"[Q4-FM] archive outcome=cancelled");
            cancelled = true;
          }
          else if (SUCCEEDED(hr))
          {
            // The cancel mark wins: a cancelled dialog reads no success /
            // skip / overwrite mark and is not logged as failed.
            cancelled = SssReadCancelFile(a->CancelFile);
            if (cancelled)
              SssBatchFlowDiagLog(L"[Q4-FM] archive outcome=cancelled");
            else
            {
              ok = SssReadOkFile(a->OkFile);
              if (!ok && !a->PasswordSessionId.IsEmpty())
                skippedMark = SssReadSkipFile(a->SkipFile);
              SssBatchFlowDiagLog(ok ? L"[Q4-FM] archive outcome=ok"
                  : (skippedMark ? L"[Q4-FM] archive outcome=skipped"
                      : L"[Q4-FM] archive outcome=failed"));
              if (batchMode == (UInt32)(Int32)-1)
                batchMode = SssReadOwTempFile(a->OwTempFile);
            }
          }
          else
          {
            // Launch failed: no ok / delete / skip / cancel mark belongs to
            // this archive; count it as failed and continue the batch.
            SssBatchFlowDiagLog(L"[Q4-FM] archive outcome=launch failed");
          }
        }
      }
      // A cancel wins over the success / failed state and over deletion:
      // the item stays pending (state 0), is not counted and is not
      // collected for deletion. This covers the cancel mark 7zG wrote for a
      // cancelled dialog and a cancel reported by ExtractArchives itself
      // (user closed the whole-batch dialog, or the File Manager exit
      // reclaim stopped 7zG).
      SssPostLoopState(a->PanelHwnd, i,
          cancelled ? 0 : (ok ? 2 : (skippedMark ? 4 : 3)));
      if (cancelled)
      {
        // Not a failure, and no summary for a cancelled run. A cancel
        // stops the whole run, in both modes.
        wasCancelled = true;
        break;
      }
      if (ok)
      {
        done++;
        if (!a->OneByOne)
          okPaths.Add(fs2us(fullPathF)); // batch: all successful archives
      }
      else if (skippedMark)
      {
        // No verifying password candidate (silent batch mode): skip this
        // archive and continue with the next one.
        skipped++;
      }
      else
      {
        failed++;
        if (a->OneByOne)
          break; // one-by-one: a failure stops the sequence
      }
    }
    NDir::DeleteFileAlways(us2fs(a->OwTempFile));
    NDir::DeleteFileAlways(us2fs(a->OkFile));
    NDir::DeleteFileAlways(us2fs(a->CancelFile)); // leftover cancel mark
    if (!a->PasswordSessionId.IsEmpty())
      NDir::DeleteFileAlways(us2fs(a->SkipFile)); // leftover skip mark
    // Stop the batch password session and wait for its workers (the
    // prefetch thread may still be inside a cloud lookup; it checks the
    // stop flag between archives and ends at the next check).
    sessionScope.reset();
    if (a->OneByOne && !a->DlgFile.IsEmpty())
      NDir::DeleteFileAlways(us2fs(a->DlgFile));
    if (a->OneByOne && !a->DelFile.IsEmpty())
      NDir::DeleteFileAlways(us2fs(a->DelFile));
    // The panel window may be gone now (destroyed while the session was
    // being torn down): the File Manager is closing, so this is a cancel -
    // no source archive is deleted and no summary is shown.
    if (!::IsWindow(a->PanelHwnd))
      wasCancelled = true;
    // Delete the marked archives together, in one shot, after the whole
    // run has finished (single Recycle Bin operation). A cancelled run
    // (dialog closed, File Manager exit) deletes no source archive.
    if (!wasCancelled)
    {
      if (a->OneByOne)
      {
        if (!okPaths.IsEmpty())
          SssDeleteBatchArchives(okPaths, a->DeletePermanently);
      }
      else if (a->DeleteAfter && !okPaths.IsEmpty())
        SssDeleteBatchArchives(okPaths, a->DeletePermanently);
    }
    // Only report a summary when at least one archive was actually
    // processed and the run was not cancelled. If the run was cancelled
    // or interrupted (dialog closed without extracting, File Manager
    // closed, process killed), a popup would just be noise.
    if (!wasCancelled && (done > 0 || skipped > 0 || failed > 0))
    {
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
        msg += a->OneByOne ? L" 个未完成" : L" 个失败";
      }
      MessageBoxW(0, msg, a->OneByOne ? L"逐个提取" : L"批量解压", MB_ICONINFORMATION);
    }
  }

  ::PostMessageW(a->PanelHwnd, kSssLoopDoneMessage, 0, 0);
  delete a;
  return 0;
}

static void SssStartLoop(HWND hwnd, CSssLoopArgs *args)
{
  args->PanelHwnd = hwnd;
  HANDLE h = ::CreateThread(NULL, 0, SssExtractLoopThread, (void *)args, 0, NULL);
  if (!h)
    delete args;
  else
    ::CloseHandle(h); // detached: the thread owns its args
}

void CPanel::SssExtractAll(bool showDialog)
{
  if (_sssLoopRunning)
    return;
  if (!IsSssBatchFolder())
    return;
  CSssBatchFolder *folder = static_cast<CSssBatchFolder *>((IFolderFolder *)_folder);
  const UStringVector &paths = folder->GetPaths();
  if (paths.IsEmpty())
    return;
  CContextMenuInfo ci;
  ci.Load();

  CSssLoopArgs *args = new CSssLoopArgs();
  args->Paths = paths;
  args->Ci = ci;
  args->IsBatch = true;
  args->ShowDialog = showDialog;
  args->OneByOne = false;
  args->CancelFile = SssCancelFilePath();
  // 会话 id 先算出来：标记文件名要带它（与 7zG 写入端的规则一致）。
  args->PasswordSessionId = (WantAutoQueryCloud() || WantAutoMatchLocal())
      ? UString(NanaZipPassword::GeneratePasswordSessionId().c_str()) : UString();
  args->OwTempFile = SssOwTempFilePath(args->PasswordSessionId);
  args->OkFile = SssBatchOkFilePath();
  args->SkipFile = SssSkipFilePath(args->PasswordSessionId);
  args->DeleteAfter = WantDeleteAfterExtract();
  args->DeletePermanently = WantDeletePermanently();
  _sssLoopRunning = true;
  SssStartLoop((HWND)*this, args);
}

// **************** SSS Modification End ****************
// **************** SSS Modification End ****************

// SSS: one-by-one extraction - one 7zG dialog per archive. Runs on a
// background thread (see SssExtractLoopThread) so the file-manager UI
// stays responsive while a dialog is open. The sequence advances to the
// next archive only when the previous one really finished (7zG wrote the
// ok marker - success only). Cancelling a dialog, or any archive failure,
// stops the whole sequence. Target folder defaults to the smart-extract
// folder of each archive (the dialog lets the user change it). Like the
// batch path, deletion of the archives happens together at the end when
// "delete after extract" is on.
void CPanel::SssExtractOneByOne()
{
  if (_sssLoopRunning)
    return;
  UStringVector paths;
  if (IsSssBatchFolder())
  {
    CSssBatchFolder *folder = static_cast<CSssBatchFolder *>((IFolderFolder *)_folder);
    paths = folder->GetPaths();
  }
  else
  {
    if (_parentFolders.Size() > 0)
    {
      // Inside an archive there is no per-item "extract one by one"
      // concept - fall back to the classic extraction of the selection.
      ExtractFromArchive();
      return;
    }
    CRecordVector<UInt32> indices;
    GetOperatedItemIndices(indices);
    if (indices.Size() == 0)
    {
      ShowNoSelectionMessage();
      return;
    }
    GetFilePaths(indices, paths);
  }
  if (paths.IsEmpty())
    return; // the prompt was already shown by GetFilePaths (folders-only case)

  CContextMenuInfo ci;
  ci.Load();
  CSssLoopArgs *args = new CSssLoopArgs();
  args->Paths = paths;
  args->Ci = ci;
  args->IsBatch = IsSssBatchFolder();
  args->ShowDialog = false;
  args->OneByOne = true;
  args->OwTempFile = SssOwTempFilePath(UString()); // 交互模式没有会话
  args->OkFile = SssBatchOkFilePath();
  // One-by-one is interactive: no batch password session, no skip mark.
  args->SkipFile = UString();
  args->CancelFile = SssCancelFilePath();
  args->PasswordSessionId = UString();
  args->DlgFile = SssDlgStateFilePath();
  args->DelFile = SssDelFilePath();
  args->DeleteAfter = WantDeleteAfterExtract();
  args->DeletePermanently = WantDeletePermanently();
  _sssLoopRunning = true;
  SssStartLoop((HWND)*this, args);
}
// **************** SSS Modification End ****************
