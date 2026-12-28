// ==WindhawkMod==
// @id              floating-todo
// @name            Floating To-Do
// @description     Animated always-on-top to-do island with deadlines, descriptions and file links.
// @version         0.12.1
// @author          wenricx
// @include         windhawk.exe
// @compilerOptions -ladvapi32 -lcomctl32 -ldwmapi -lgdi32 -lgdiplus -lole32 -lshell32 -luuid -lwinmm
// @license         MIT
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Floating To-Do

A floating pill that shows your progress and opens into a card list.

- Hover and/or click the pill to open it (see settings).
- Type in the **Add a task** card and press **Enter** or **+** to add a task.
  **+** on an empty card (or Shift+Enter) opens the full editor.
- Click the circle to complete a task. Click a card to show its description,
  deadline and linked files.
- In a description, type `[]`, `-` or `1.` and a space for a checklist, bullets
  or numbering. **Tab** indents, **Ctrl+Enter** ticks. Checkboxes can also be
  ticked on an open card.
- Drag a card to reorder. Drag the pill or header to move the island.
- Link websites, apps, folders, documents or any file in the editor, and
  give each link your own name by double-clicking it. In the editor, paste websites or copied files
  into the Links box with Ctrl+V, or drag them in from a browser or Explorer. You can also drop files onto a card. Dropping onto empty space creates a new task.
- Set a reminder with the editor's **Reminder** button: at the deadline or at a
  custom time. The pill shows it (even if hidden) with an optional chime;
  click the pill to open the task, or **Snooze** to be reminded again.
- Right-click for: new task, clear completed, reset position, hide, open
  Windhawk.
- Hide or show with the shortcut in settings (default Ctrl+Alt+T).

Data is stored in `%LOCALAPPDATA%\FloatingTodo\tasks.bin`, with the
previous save kept as `tasks.bin.bak`.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- general:
  - expandMode: both
    $name: Open the island on
    $options:
    - hover: Hover only
    - click: Click only
    - both: Hover to peek, click to pin
  - hotkey: Ctrl+Alt+T
    $name: Show / hide shortcut
    $description: For example Ctrl+Alt+T, Ctrl+Shift+Space, Win+Alt+D or F9
  $name: General
- appearance:
  - dynamicAccent: true
    $name: Dynamic accent
    $description: Follow the Windows accent color
  - accentColor: "#7C8CFF"
    $name: Accent color
    $description: Used when Dynamic accent is off
  - fontSize: 14
    $name: Font size
    $description: 11 to 24
  - panelWidth: 380
    $name: Open panel width
    $description: 320 to 600
  - opacity: 97
    $name: Opacity (percent)
    $description: 50 to 100
  - animations: true
    $name: Animations
  $name: Appearance
- reminders:
  - soundAlert: true
    $name: Reminder sound
    $description: Play a chime when a reminder appears on the pill
  - snoozeMinutes: 5
    $name: Snooze Duration (in minutes)
    $description: 1 to 240
  $name: Reminders
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <windowsx.h>
#include <mmsystem.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <ole2.h>
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>
#include <gdiplus.h>

namespace {

using Gdiplus::Color;
using Gdiplus::Graphics;
using Gdiplus::GraphicsPath;
using Gdiplus::PointF;
using Gdiplus::RectF;

constexpr wchar_t kIslandClass[] = L"WhFloatingTodo";
constexpr wchar_t kEditorClass[] = L"WhFloatingTodoEditor";
constexpr wchar_t kBrowserClass[] = L"WhFloatingTodoBrowser";
constexpr wchar_t kDescHostClass[] = L"WhFloatingTodoDescription";
constexpr wchar_t kBubbleClass[] = L"WhFloatingTodoBubble";
constexpr UINT kMsgSettings = WM_APP + 1;
constexpr UINT kMsgQuit = WM_APP + 2;
constexpr UINT kMsgOpenFolder = WM_APP + 3;
constexpr UINT kMsgReminder = WM_APP + 4;
constexpr UINT kMsgEditorClosed = WM_APP + 5;
constexpr UINT_PTR kTimerFrame = 1;
constexpr UINT_PTR kTimerHover = 2;
constexpr UINT_PTR kTimerSave = 3;
constexpr UINT_PTR kTimerRefresh = 4;
constexpr UINT_PTR kTimerAlert = 5;
constexpr UINT_PTR kTimerCaret = 6;
constexpr UINT_PTR kTimerExpire = 7;
constexpr UINT_PTR kTimerTrim = 8;
constexpr UINT_PTR kTimerCover = 9;
constexpr UINT kTrimAfterMs = 4000;  // idle time before memory is handed back
constexpr float kAlertMotionS = 3.2f;  // the alert holds still after this
constexpr UINT kAlertMs = 30000;
constexpr UINT kSnoozedMs = 3500;
constexpr int kHotkeyId = 1;
constexpr float kMargin = 10.0f;  // room for the shadow

enum {
    kIdTitle = 100, kIdDesc, kIdLinkName, kIdHour, kIdMinute, kIdFiles, kIdPath, kIdUp, kIdDesktop, kIdDocuments, kIdDownloads, kIdThisPc, kIdDescHost
};

struct Task {
    int id = 0;
    bool done = false;
    long long due = 0;  // local time in minutes since 1601, 0 = none
    long long remindAt = 0;  // 0 = no reminder; cleared once it goes off
    std::wstring title, desc;
    std::vector<std::wstring> links;
    // Animation state (not saved).
    float y = -1e6f, h = 0, targetY = 0, targetH = 0, open = 0, check = 0, hover = 0, alpha = 0;
    float descH = 0;
    bool expanded = false, removing = false;
};

enum class Hit { None, Header, Card, Check, Link, Edit, Delete, Input, Add, Snooze, Sub };
struct HitBox {
    RectF rect;
    Hit kind;
    int taskId;
    int link;
};

struct Settings {
    int mode = 2;  // 0 hover, 1 click, 2 both
    float font = 14, width = 380;
    std::wstring hotkey = L"Ctrl+Alt+T";
    COLORREF accent = RGB(124, 140, 255);  // the one in use
    COLORREF customAccent = RGB(124, 140, 255);
    bool dynamicAccent = true;
    int opacity = 97;
    bool animations = true;
    bool sound = true;
    int snooze = 5;
} g_cfg;

std::vector<Task> g_tasks;
std::vector<HitBox> g_hits;
std::wstring g_dir, g_input, g_toast, g_toastDetail;
bool g_typing;  // the add-task card has been clicked into
enum class Note { Error, Saved, Discarded };  // how the message on the pill looks
Note g_toastKind;
ULONGLONG g_toastStart;
std::wstring g_opened;  // the editor's contents as it opened
HWND g_hwnd, g_editor;
HWND g_bubble;  // the deadline and reminder pop-up inside the editor
HANDLE g_thread, g_ready;
ULONG_PTR g_gdiplus;

int g_nextId = 1;
std::vector<uint8_t> g_saved;  // exactly what is on disk
bool g_dirty;
size_t g_caret = 0;
POINT g_anchor{};  // top-center of the collapsed pill, physical pixels
float g_scale = 1, g_open = 0, g_visible = 0, g_listH = 0, g_scroll = 0, g_scrollTarget = 0;
float g_contentH = 0, g_pillW = 240;
bool g_pinned, g_hoverOpen, g_hidden, g_hotkeyOk, g_upward, g_loadFailed, g_frameRunning;
bool g_suppressHover, g_inMenu;
ULONGLONG g_lastFrame, g_toastUntil, g_confirmUntil;
HANDLE g_alarm, g_alarmWait;  // the one timer set for the next reminder
HWINEVENTHOOK g_foregroundHook;
bool g_tracking;  // waiting for the pointer to leave the island
bool g_caretOn = true;
int g_hoverPending;  // 0 none, 1 about to open, 2 about to close
std::vector<uint8_t> g_chime;
int g_confirmId, g_hoverId;
Hit g_hoverKind = Hit::None;
// Mouse gesture state.
Hit g_downKind = Hit::None;
int g_downId, g_downLink;
POINT g_downScreen{}, g_downAnchor{};
PointF g_mouse, g_downPoint;
float g_grabOffset;
bool g_moved;

// Editor state.
int g_editId;
bool g_fillingTime;
struct Alert {
    bool active = false;
    bool snoozed = false;  // showing the "snoozed" confirmation
    std::vector<int> ids;  // the tasks this alert is about
    std::wstring title, detail;
    ULONGLONG start = 0;
} g_alert;  // the reminder currently on the pill
bool g_alertRevealed, g_pinnedBefore;  // the island was hidden before the alert
std::vector<std::wstring> g_editLinks;
HFONT g_editorFont;
HBRUSH g_editorBg, g_fieldBg;
float g_editorScale = 1;

void StartFrames();
void CheckReminders();
void ArmReminder();
void ScheduleRefresh();
void UpdateHover();
void EnsureGdiplus();
void EndAlert();
void ShowTask(int id);
void OpenEditor(int id, const std::wstring& title = L"");

// ---------------------------------------------------------------- Utilities

long long ToMinutes(const SYSTEMTIME& st) {
    FILETIME ft{};
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return static_cast<long long>(u.QuadPart / 600000000ULL);
}

SYSTEMTIME FromMinutes(long long minutes) {
    ULARGE_INTEGER u;
    u.QuadPart = static_cast<ULONGLONG>(minutes) * 600000000ULL;
    FILETIME ft{u.LowPart, u.HighPart};
    SYSTEMTIME st{};
    FileTimeToSystemTime(&ft, &st);
    return st;
}

long long NowMinutes() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return ToMinutes(st);
}

std::wstring DueText(long long due) {
    static const wchar_t* months[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                      L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    const SYSTEMTIME st = FromMinutes(due);
    const long long days = due / 1440 - NowMinutes() / 1440;
    wchar_t text[64];
    if (days == 0) wsprintfW(text, L"Today %02d:%02d", st.wHour, st.wMinute);
    else if (days == 1) wsprintfW(text, L"Tomorrow %02d:%02d", st.wHour, st.wMinute);
    else wsprintfW(text, L"%d %s %d, %02d:%02d", st.wDay, months[(st.wMonth + 11) % 12],
                   st.wYear, st.wHour, st.wMinute);
    return text;
}

std::wstring FileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash + 1 >= path.size()) return path;
    return path.substr(slash + 1);
}

// [links-begin]
// A link is stored as "target" or "target\nname". Neither paths nor web
// addresses can contain a newline.
std::wstring LinkTarget(const std::wstring& link) { return link.substr(0, link.find(L'\n')); }

std::wstring LinkName(const std::wstring& link) {
    const size_t split = link.find(L'\n');
    return split == std::wstring::npos ? L"" : link.substr(split + 1);
}

bool IsWebAddress(const std::wstring& target) { return target.find(L"://") != std::wstring::npos; }

// What a link is called until it is renamed: a web address's site, or the last
// part of a path (folder or file name).
std::wstring DefaultLinkName(const std::wstring& target) {
    if (IsWebAddress(target)) {
        const size_t from = target.find(L"://") + 3;
        const std::wstring site = target.substr(from, target.find_first_of(L"/?#", from) - from);
        return site.empty() ? target : site;
    }
    const size_t last = target.find_last_not_of(L"\\/");
    return last == std::wstring::npos ? target : FileName(target.substr(0, last + 1));
}

// The custom name if there is one; otherwise the default.
std::wstring LinkLabel(const std::wstring& link) {
    const std::wstring name = LinkName(link);
    return name.empty() ? DefaultLinkName(LinkTarget(link)) : name;
}

// Cleans up typed or pasted text, and adds https:// to bare web addresses.
std::wstring NormalizeAddress(std::wstring text) {
    const size_t first = text.find_first_not_of(L" \t\"");
    if (first == std::wstring::npos) return L"";
    text = text.substr(first, text.find_last_not_of(L" \t\"") - first + 1);
    const bool path = (text.size() > 1 && text[1] == L':') || text[0] == L'\\';
    const bool local = text.compare(0, 9, L"localhost") == 0;
    if (path || IsWebAddress(text)) return text;
    if (local) return L"http://" + text;
    const bool domain = text.find(L'.') != std::wstring::npos &&
                        text.find_first_of(L" \\@") == std::wstring::npos;
    wchar_t found[MAX_PATH];  // "notepad.exe" is a program, not a website
    if (domain && !SearchPathW(nullptr, text.c_str(), nullptr, MAX_PATH, found, nullptr))
        return L"https://" + text;
    return text;
}
// [links-end]

// [words-begin]
// Where Ctrl+Backspace should delete back to: over any spaces, then over one
// word or one run of punctuation. A line break is removed on its own.
size_t WordStart(const std::wstring& text, size_t caret) {
    size_t i = std::min(caret, text.size());
    auto space = [](wchar_t c) { return c == L' ' || c == L'\t'; };
    if (i && text[i - 1] == L'\n') return i > 1 && text[i - 2] == L'\r' ? i - 2 : i - 1;
    while (i && space(text[i - 1])) --i;
    if (!i || text[i - 1] == L'\n') return i;
    const bool punct = iswpunct(text[i - 1]) != 0;
    while (i && !space(text[i - 1]) && text[i - 1] != L'\n' && (iswpunct(text[i - 1]) != 0) == punct) --i;
    return i;
}
// [words-end]

Task* FindTask(int id) {
    for (auto& t : g_tasks)
        if (t.id == id && !t.removing) return &t;
    return nullptr;
}

void Toast(const std::wstring& text, DWORD milliseconds = 3500) {
    g_toast = text;
    g_toastDetail.clear();
    g_toastKind = Note::Error;
    g_toastStart = GetTickCount64();
    g_toastUntil = g_toastStart + milliseconds;
    StartFrames();
}

// A calm message: something was saved or discarded.
void Notify(Note kind, const std::wstring& text, const std::wstring& detail = L"") {
    Toast(text, 3000);
    g_toastKind = kind;
    g_toastDetail = detail;
}

// [phrase-begin]
// "today at 18:30", "tomorrow at 09:00", "28 Dec at 09:00"
std::wstring WhenPhrase(int daysAway, int day, int month, int year, int thisYear, int hour, int minute) {
    static const wchar_t* months[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                      L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    std::wstring text;
    if (daysAway == 0) text = L"today";
    else if (daysAway == 1) text = L"tomorrow";
    else {
        text = std::to_wstring(day) + L" " + months[(month + 11) % 12];
        if (year != thisYear) text += L" " + std::to_wstring(year);
    }
    auto two = [](int v) { return (v < 10 ? L"0" : L"") + std::to_wstring(v); };
    return text + L" at " + two(hour) + L":" + two(minute);
}
// [phrase-end]

// ---------------------------------------------------------------- Storage

// tasks.bin: 16-byte header (magic, version, payload size, checksum), then the
// payload: position, task count and tasks. Strings are length-prefixed UTF-16,
// so nothing needs converting or escaping.
// [format-begin]
constexpr uint32_t kMagic = 0x31544946;  // "FIT1"
constexpr uint32_t kVersion = 2;  // 2 added reminders
constexpr size_t kHeaderSize = 16;
constexpr size_t kMaxFile = 16 * 1024 * 1024;

uint32_t Checksum(const uint8_t* data, size_t size) {  // FNV-1a
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ data[i]) * 16777619u;
    return hash;
}

template <class T>
void Put(std::vector<uint8_t>& out, T value) {
    const auto* p = reinterpret_cast<const uint8_t*>(&value);
    out.insert(out.end(), p, p + sizeof(T));
}

void PutString(std::vector<uint8_t>& out, const std::wstring& s) {
    Put(out, static_cast<uint32_t>(s.size()));
    const auto* p = reinterpret_cast<const uint8_t*>(s.data());
    out.insert(out.end(), p, p + s.size() * sizeof(wchar_t));
}

struct Reader {  // every read is bounds-checked
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;

    template <class T>
    T Get() {
        T value{};
        if (!ok || static_cast<size_t>(end - p) < sizeof(T)) {
            ok = false;
            return value;
        }
        memcpy(&value, p, sizeof(T));
        p += sizeof(T);
        return value;
    }

    std::wstring String() {
        const uint32_t length = Get<uint32_t>();
        if (!ok || length > static_cast<size_t>(end - p) / sizeof(wchar_t)) {
            ok = false;
            return {};
        }
        std::wstring s(length, L'\0');
        if (length) memcpy(&s[0], p, length * sizeof(wchar_t));
        p += length * sizeof(wchar_t);
        return s;
    }
};

std::vector<uint8_t> Encode(const std::vector<Task>& tasks, int32_t x, int32_t y) {
    std::vector<uint8_t> out(kHeaderSize);
    Put(out, x);
    Put(out, y);
    uint32_t count = 0;
    for (const auto& t : tasks) count += !t.removing;
    Put(out, count);
    for (const auto& t : tasks) {
        if (t.removing) continue;
        Put(out, static_cast<uint8_t>(t.done));
        Put(out, static_cast<int64_t>(t.due));
        Put(out, static_cast<uint8_t>(t.remindAt ? 2 : 0));  // reminder kind
        Put(out, static_cast<int64_t>(t.remindAt));
        Put(out, static_cast<int64_t>(0));  // unused
        PutString(out, t.title);
        PutString(out, t.desc);
        Put(out, static_cast<uint32_t>(t.links.size()));
        for (const auto& link : t.links) PutString(out, link);
    }
    const uint32_t header[4] = {kMagic, kVersion, static_cast<uint32_t>(out.size() - kHeaderSize),
                                Checksum(out.data() + kHeaderSize, out.size() - kHeaderSize)};
    memcpy(out.data(), header, kHeaderSize);
    return out;
}

// Changes the outputs only when the whole file is valid.
bool Decode(const std::vector<uint8_t>& in, std::vector<Task>& tasks, int32_t& x, int32_t& y) {
    if (in.size() < kHeaderSize) return false;
    uint32_t header[4];
    memcpy(header, in.data(), kHeaderSize);
    if (header[0] != kMagic || header[1] < 1 || header[1] > kVersion || header[2] != in.size() - kHeaderSize ||
        header[3] != Checksum(in.data() + kHeaderSize, header[2]))
        return false;
    Reader r{in.data() + kHeaderSize, in.data() + in.size()};
    const int32_t px = r.Get<int32_t>(), py = r.Get<int32_t>();
    const uint32_t count = r.Get<uint32_t>();
    std::vector<Task> loaded;
    for (uint32_t i = 0; r.ok && i < count; ++i) {
        Task t;
        t.done = r.Get<uint8_t>() != 0;
        t.due = r.Get<int64_t>();
        if (header[1] >= 2) {  // version 1 files have no reminder fields
            const int kind = r.Get<uint8_t>();  // 1: at the deadline, 2: own time
            const long long own = r.Get<int64_t>(), fired = r.Get<int64_t>();
            t.remindAt = kind == 1 ? t.due : kind == 2 ? own : 0;
            if (t.remindAt == fired) t.remindAt = 0;  // already went off
        }
        t.title = r.String();
        t.desc = r.String();
        const uint32_t links = r.Get<uint32_t>();
        for (uint32_t j = 0; r.ok && j < links; ++j) t.links.push_back(r.String());
        loaded.push_back(std::move(t));
    }
    if (!r.ok || r.p != r.end) return false;
    tasks = std::move(loaded);
    x = px;
    y = py;
    return true;
}
// [format-end]

enum class FileState { Ok, Missing, Unreadable };

FileState ReadBytes(const std::wstring& path, std::vector<uint8_t>& bytes) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? FileState::Missing
                                                                              : FileState::Unreadable;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart <= (LONGLONG)kMaxFile;
    if (ok) {
        bytes.resize((size_t)size.QuadPart);
        DWORD got = 0;
        ok = bytes.empty() ||
             (ReadFile(f, bytes.data(), (DWORD)bytes.size(), &got, nullptr) && got == bytes.size());
    }
    CloseHandle(f);
    return ok ? FileState::Ok : FileState::Unreadable;
}

// Writes to disk now, if anything differs from what is already there.
void FlushTasks() {
    if (g_hwnd) KillTimer(g_hwnd, kTimerSave);
    if (!g_dirty || g_dir.empty() || g_loadFailed) return;
    std::vector<uint8_t> bytes = Encode(g_tasks, g_anchor.x, g_anchor.y);
    if (bytes == g_saved) {
        g_dirty = false;
        return;
    }
    // Write a temporary file, then swap it in and keep the previous one as .bak.
    const std::wstring path = g_dir + L"\\tasks.bin", temp = path + L".tmp", backup = path + L".bak";
    HANDLE f = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = f != INVALID_HANDLE_VALUE;
    if (ok) {
        DWORD written = 0;
        ok = WriteFile(f, bytes.data(), (DWORD)bytes.size(), &written, nullptr) &&
             written == bytes.size() && FlushFileBuffers(f);
        CloseHandle(f);
    }
    if (ok) {
        ok = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES
                 ? ReplaceFileW(path.c_str(), temp.c_str(), backup.c_str(), 0, nullptr, nullptr)
                 : MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH);
    }
    if (ok) {
        g_saved = std::move(bytes);
        g_dirty = false;
    } else {
        Toast(L"Could not save tasks");  // stays dirty, so it is retried
    }
}

// Call after any change. A burst of changes becomes a single write.
void SaveTasks() {
    g_dirty = true;
    if (g_hwnd) SetTimer(g_hwnd, kTimerSave, 800, nullptr);
    ArmReminder();  // any change can move the next reminder or deadline
    ScheduleRefresh();
}

void LoadTasks() {
    wchar_t base[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    g_dir = std::wstring(base) + L"\\FloatingTodo";
    CreateDirectoryW(g_dir.c_str(), nullptr);

    const std::wstring path = g_dir + L"\\tasks.bin";
    // First run under the new name: bring the tasks over, leaving the originals.
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW((path + L".bak").c_str()) == INVALID_FILE_ATTRIBUTES) {
        const std::wstring former = std::wstring(base) + L"\\FloatingIslandTodo\\tasks.bin";
        CopyFileW(former.c_str(), path.c_str(), TRUE);
        CopyFileW((former + L".bak").c_str(), (path + L".bak").c_str(), TRUE);
    }
    std::vector<uint8_t> bytes;
    int32_t x = g_anchor.x, y = g_anchor.y;
    const FileState main = ReadBytes(path, bytes);
    bool loaded = main == FileState::Ok && Decode(bytes, g_tasks, x, y);
    if (loaded) {
        g_saved = std::move(bytes);
    } else if (main != FileState::Unreadable) {
        std::vector<uint8_t> old;
        const FileState backup = ReadBytes(path + L".bak", old);
        loaded = backup == FileState::Ok && Decode(old, g_tasks, x, y);
        if (loaded) {
            // Set the damaged file aside so it cannot replace the good backup.
            if (main == FileState::Ok)
                MoveFileExW(path.c_str(), (path + L".damaged").c_str(), MOVEFILE_REPLACE_EXISTING);
            g_dirty = true;
        } else if (main != FileState::Missing || backup != FileState::Missing) {
            g_loadFailed = true;  // never overwrite data we could not read
        }
    } else {
        g_loadFailed = true;
    }
    g_anchor = {x, y};
    for (auto& t : g_tasks) {
        t.id = g_nextId++;
        t.check = t.done ? 1.0f : 0.0f;
    }
}

// ---------------------------------------------------------------- Settings

bool ParseHotkey(const std::wstring& text, UINT& mods, UINT& key) {
    mods = 0;
    key = 0;
    std::wstring token;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i < text.size() && text[i] != L'+') {
            if (text[i] != L' ') token += (wchar_t)towupper(text[i]);
            continue;
        }
        if (token == L"CTRL") mods |= MOD_CONTROL;
        else if (token == L"ALT") mods |= MOD_ALT;
        else if (token == L"SHIFT") mods |= MOD_SHIFT;
        else if (token == L"WIN") mods |= MOD_WIN;
        else if (key) return false;
        else if (token.size() == 1 && ((token[0] >= L'A' && token[0] <= L'Z') ||
                                       (token[0] >= L'0' && token[0] <= L'9'))) key = token[0];
        else if (token == L"SPACE") key = VK_SPACE;
        else if (token == L"INSERT") key = VK_INSERT;
        else if (token == L"HOME") key = VK_HOME;
        else if (token == L"END") key = VK_END;
        else if (token.size() > 1 && token[0] == L'F') {
            const int f = (int)wcstol(token.c_str() + 1, nullptr, 10);
            if (f < 1 || f > 24) return false;
            key = VK_F1 + f - 1;
        } else return false;
        token.clear();
    }
    // A bare letter would take that key away from every other program.
    return key && (mods || (key >= VK_F1 && key <= VK_F24));
}

std::wstring StringSetting(PCWSTR name) {
    PCWSTR value = Wh_GetStringSetting(name);
    std::wstring out = value;
    Wh_FreeStringSetting(value);
    return out;
}

// [accent-begin]
// Windows lets the accent be nearly black or very bright. Keeps it visible on
// the dark island and readable behind white text.
void ReadableAccent(int& r, int& g, int& b) {
    const int light = (r * 299 + g * 587 + b * 114) / 1000;
    if (light < 105) {  // mix in white
        const int add = 105 - light, room = 255 - light;
        r += (255 - r) * add / room;
        g += (255 - g) * add / room;
        b += (255 - b) * add / room;
    } else if (light > 190) {  // darken
        r = r * 190 / light;
        g = g * 190 / light;
        b = b * 190 / light;
    }
}
// [accent-end]

// Picks the accent in use. Returns whether it changed.
bool ApplyAccent() {
    COLORREF color = g_cfg.customAccent;
    DWORD windows = 0, size = sizeof(windows);  // stored as 0xAABBGGRR
    if (g_cfg.dynamicAccent &&
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor",
                     RRF_RT_REG_DWORD, nullptr, &windows, &size) == ERROR_SUCCESS) {
        int r = GetRValue(windows), g = GetGValue(windows), b = GetBValue(windows);
        ReadableAccent(r, g, b);
        color = RGB(r, g, b);
    }
    if (color == g_cfg.accent) return false;
    g_cfg.accent = color;
    return true;
}

void LoadSettings() {
    const std::wstring mode = StringSetting(L"general.expandMode");
    g_cfg.mode = mode == L"hover" ? 0 : mode == L"click" ? 1 : 2;
    g_cfg.font = (float)std::max(11, std::min(24, Wh_GetIntSetting(L"appearance.fontSize")));
    g_cfg.width = (float)std::max(320, std::min(600, Wh_GetIntSetting(L"appearance.panelWidth")));
    g_cfg.opacity = std::max(50, std::min(100, Wh_GetIntSetting(L"appearance.opacity")));
    g_cfg.animations = Wh_GetIntSetting(L"appearance.animations") != 0;
    g_cfg.sound = Wh_GetIntSetting(L"reminders.soundAlert") != 0;
    const int snooze = Wh_GetIntSetting(L"reminders.snoozeMinutes");
    g_cfg.snooze = snooze > 0 ? std::min(snooze, 240) : 5;
    g_cfg.hotkey = StringSetting(L"general.hotkey");
    std::wstring color = StringSetting(L"appearance.accentColor");
    if (!color.empty() && color[0] == L'#') color.erase(0, 1);
    wchar_t* end = nullptr;
    const unsigned long rgb = wcstoul(color.c_str(), &end, 16);
    if (color.size() == 6 && end && !*end)
        g_cfg.customAccent = RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
    g_cfg.dynamicAccent = Wh_GetIntSetting(L"appearance.dynamicAccent") != 0;
    ApplyAccent();
}

void RegisterShortcut() {
    UnregisterHotKey(g_hwnd, kHotkeyId);
    UINT mods = 0, key = 0;
    g_hotkeyOk = ParseHotkey(g_cfg.hotkey, mods, key) &&
                 RegisterHotKey(g_hwnd, kHotkeyId, mods | MOD_NOREPEAT, key);
    if (!g_hotkeyOk) {
        g_hidden = false;  // never leave the island hidden with no way back
        Toast(L"Shortcut unavailable: " + g_cfg.hotkey);
    }
}

// ---------------------------------------------------------------- Drawing

Color Rgb(int r, int g, int b, float a = 1.0f) {
    return Color((BYTE)(255 * std::max(0.0f, std::min(1.0f, a))), (BYTE)r, (BYTE)g, (BYTE)b);
}
Color Accent(float a = 1.0f) {
    return Rgb(GetRValue(g_cfg.accent), GetGValue(g_cfg.accent), GetBValue(g_cfg.accent), a);
}

void RoundedPath(GraphicsPath& path, RectF r, float radius) {
    const float d = std::max(1.0f, std::min(radius * 2, std::min(r.Width, r.Height)));
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

void Fill(Graphics& g, RectF r, float radius, Color color) {
    if (r.Width <= 0 || r.Height <= 0) return;
    GraphicsPath path;
    RoundedPath(path, r, radius);
    Gdiplus::SolidBrush brush(color);
    g.FillPath(&brush, &path);
}

void Outline(Graphics& g, RectF r, float radius, Color color, float width = 1) {
    GraphicsPath path;
    RoundedPath(path, r, radius);
    Gdiplus::Pen pen(color, width);
    g.DrawPath(&pen, &path);
}

void Text(Graphics& g, const std::wstring& s, RectF r, Color color, float size,
          bool bold = false, bool center = false, bool wrap = false, bool strike = false,
          PCWSTR face = L"Segoe UI") {
    int style = bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular;
    if (strike) style |= Gdiplus::FontStyleStrikeout;
    Gdiplus::FontFamily family(face);
    Gdiplus::Font font(&family, size, style, Gdiplus::UnitPixel);
    Gdiplus::StringFormat format;
    if (!wrap) format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    format.SetAlignment(center ? Gdiplus::StringAlignmentCenter : Gdiplus::StringAlignmentNear);
    format.SetLineAlignment(wrap ? Gdiplus::StringAlignmentNear : Gdiplus::StringAlignmentCenter);
    Gdiplus::SolidBrush brush(color);
    g.DrawString(s.c_str(), -1, &font, r, &format, &brush);
}

RectF Measure(Graphics& g, const std::wstring& s, float size, float width, bool bold = false) {
    Gdiplus::FontFamily family(L"Segoe UI");
    Gdiplus::Font font(&family, size, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                       Gdiplus::UnitPixel);
    Gdiplus::StringFormat format;
    format.SetFormatFlags(Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
    RectF out;
    g.MeasureString(s.c_str(), -1, &font, RectF(0, 0, width, 4000), &format, &out);
    return out;
}

// ---------------------------------------------------------------- Layout and animation

float PillH() { return g_cfg.font * 2 + 24; }
float RowH() { return g_cfg.font + 14; }  // link and button rows
float InputH() { return g_cfg.font + 34; }  // the add-task card

// [list-begin]
// Lists are ordinary text in the description: a line starting with a marker and
// a space, optionally indented by two spaces a level.
enum class Mark { None, Open, Done, Bullet, Number };
struct ListLine {
    Mark mark = Mark::None;
    size_t indent = 0, length = 0;  // length covers indent, marker and space
    int number = 0;
};
struct TextEdit {
    std::wstring text;  // with \n or \r\n line breaks
    size_t caret;
};
constexpr wchar_t kBoxOpen = L'\u2610', kBoxDone = L'\u2611', kBullet = L'\u2022';

size_t LineStart(const std::wstring& text, size_t pos) {
    if (!pos) return 0;
    const size_t at = text.rfind(L'\n', pos - 1);
    return at == std::wstring::npos ? 0 : at + 1;
}

size_t LineEnd(const std::wstring& text, size_t start) {
    const size_t at = text.find_first_of(L"\r\n", start);
    return at == std::wstring::npos ? text.size() : at;
}

ListLine ReadLine(const std::wstring& text, size_t start) {
    ListLine line;
    const size_t end = LineEnd(text, start);
    size_t i = start;
    while (i < end && text[i] == L' ') ++i;
    line.indent = i - start;
    size_t digits = i;
    while (digits < end && digits - i < 3 && text[digits] >= L'0' && text[digits] <= L'9')
        line.number = line.number * 10 + (text[digits++] - L'0');
    if (digits > i) {  // up to three digits, so "2026. " stays ordinary text
        if (digits + 1 < end && text[digits] == L'.' && text[digits + 1] == L' ') {
            line.mark = Mark::Number;
            line.length = digits + 2 - start;
        }
    } else if (i + 1 < end && text[i + 1] == L' ') {
        line.mark = text[i] == kBoxOpen ? Mark::Open
                    : text[i] == kBoxDone ? Mark::Done
                    : text[i] == kBullet ? Mark::Bullet
                                         : Mark::None;
        if (line.mark != Mark::None) line.length = i + 2 - start;
    }
    return line;
}

// Replaces part of the text, keeping the caret on the same character.
void Splice(TextEdit& e, size_t at, size_t count, const std::wstring& with) {
    e.text.replace(at, count, with);
    if (e.caret >= at + count) e.caret = e.caret - count + with.size();
    else if (e.caret > at) e.caret = at + std::min(e.caret - at, with.size());
}

// Makes numbered items at each level count up from the first one.
void Renumber(TextEdit& e) {
    int last[16] = {};
    for (size_t start = 0;;) {
        const ListLine line = ReadLine(e.text, start);
        const size_t level = std::min<size_t>(line.indent / 2, 15);
        for (size_t deeper = level + 1; deeper < 16; ++deeper) last[deeper] = 0;
        if (line.mark == Mark::Number) {
            const int number = last[level] ? last[level] + 1 : line.number;
            if (number != line.number)
                Splice(e, start + line.indent, line.length - line.indent - 2, std::to_wstring(number));
            last[level] = number;
        } else {
            last[level] = 0;
        }
        const size_t next = e.text.find(L'\n', start);
        if (next == std::wstring::npos) break;
        start = next + 1;
    }
}

// After a space: turns "[]", "[x]", "-" or "*" at the start of a line into a marker.
bool ConvertMarker(TextEdit& e) {
    const size_t start = LineStart(e.text, e.caret);
    size_t at = start;
    while (at < e.caret && e.text[at] == L' ') ++at;
    const std::wstring typed = e.text.substr(at, e.caret - at);
    wchar_t mark = 0;
    if (typed == L"[] " || typed == L"[ ] ") mark = kBoxOpen;
    else if (typed == L"[x] " || typed == L"[X] ") mark = kBoxDone;
    else if (typed == L"- " || typed == L"* ") mark = kBullet;
    if (!mark) return false;
    Splice(e, at, typed.size(), std::wstring{mark, L' '});
    return true;
}

// Enter on a list item starts the next one; on an empty item it ends the list.
bool ListEnter(TextEdit& e) {
    const size_t start = LineStart(e.text, e.caret);
    const ListLine line = ReadLine(e.text, start);
    if (line.mark == Mark::None || e.caret < start + line.length) return false;
    if (LineEnd(e.text, start) == start + line.length) {
        Splice(e, start, line.length, L"");
    } else {
        std::wstring next = L"\r\n" + std::wstring(line.indent, L' ');
        if (line.mark == Mark::Number) next += std::to_wstring(line.number + 1) + L". ";
        else next += std::wstring{line.mark == Mark::Bullet ? kBullet : kBoxOpen, L' '};
        Splice(e, e.caret, 0, next);
    }
    Renumber(e);
    return true;
}

// Backspace right after a marker removes the marker.
bool ListBackspace(TextEdit& e) {
    const size_t start = LineStart(e.text, e.caret);
    const ListLine line = ReadLine(e.text, start);
    if (line.mark == Mark::None || e.caret != start + line.length) return false;
    Splice(e, start, line.length, L"");
    Renumber(e);
    return true;
}

bool ListIndent(TextEdit& e, bool outward) {
    const size_t start = LineStart(e.text, e.caret);
    const ListLine line = ReadLine(e.text, start);
    if (line.mark == Mark::None) return false;
    if (outward ? line.indent == 0 : line.indent >= 10) return true;
    // A numbered item starts again, then picks up its new neighbours' count.
    if (line.mark == Mark::Number)
        Splice(e, start + line.indent, line.length - line.indent - 2, L"1");
    if (outward) Splice(e, start, std::min<size_t>(2, line.indent), L"");
    else Splice(e, start, 0, L"  ");
    Renumber(e);
    return true;
}

// Ticks or unticks the checkbox on the line starting here.
bool ToggleBox(std::wstring& text, size_t start) {
    const ListLine line = ReadLine(text, start);
    if (line.mark != Mark::Open && line.mark != Mark::Done) return false;
    text[start + line.indent] = line.mark == Mark::Open ? kBoxDone : kBoxOpen;
    return true;
}

void CountBoxes(const std::wstring& text, int& done, int& total) {
    done = total = 0;
    for (size_t start = 0;;) {
        const Mark mark = ReadLine(text, start).mark;
        if (mark == Mark::Done) ++done;
        if (mark == Mark::Done || mark == Mark::Open) ++total;
        const size_t next = text.find(L'\n', start);
        if (next == std::wstring::npos) break;
        start = next + 1;
    }
}
// [list-end]

bool HasBell(const Task& t) { return t.remindAt && !t.done; }
bool HasBoxes(const Task& t) {
    return t.desc.find_first_of(std::wstring{kBoxOpen, kBoxDone}) != std::wstring::npos;
}

float BaseCardH(const Task& t) {
    return (t.due || !t.links.empty() || HasBell(t) || HasBoxes(t)) ? g_cfg.font * 2 + 24 : g_cfg.font + 28;
}

MONITORINFO MonitorAtAnchor() {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(g_anchor, MONITOR_DEFAULTTONEAREST), &mi);
    return mi;
}

void ClampAnchor() {
    const RECT work = MonitorAtAnchor().rcWork;
    const LONG half = (LONG)(g_pillW * g_scale / 2), height = (LONG)(PillH() * g_scale);
    g_anchor.x = std::max(work.left + half, std::min(g_anchor.x, work.right - half));
    g_anchor.y = std::max(work.top, std::min(g_anchor.y, work.bottom - height));
}

void ResetPosition() {
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    g_anchor = {(work.left + work.right) / 2, work.top + 16};
}

bool Ease(float& value, float target, float dt, float speed = 16.0f) {
    if (!g_cfg.animations || std::fabs(target - value) < (std::fabs(target) <= 1 ? 0.01f : 0.5f)) {
        const bool changed = value != target;
        value = target;
        return changed;
    }
    value += (target - value) * (1.0f - std::exp(-speed * dt));
    return true;
}

// Lays the description out line by line, giving each to the caller with its
// place (relative to the top left). Returns the total height.
template <class Each>
float WalkDesc(Graphics& g, const Task& t, float width, Each&& each) {
    const float size = g_cfg.font - 1;
    const float oneLine = Measure(g, L"Ag", size, 4000).Height;
    float y = 0;
    for (size_t start = 0;;) {
        const ListLine line = ReadLine(t.desc, start);
        const size_t end = LineEnd(t.desc, start);
        const size_t level = line.indent / 2;  // two spaces a level
        const float left = level * 16.0f;
        const float marker = line.mark == Mark::None     ? 0
                             : line.mark == Mark::Number ? size * 1.7f
                             : line.mark == Mark::Bullet ? size * 1.1f
                                                         : size * 1.6f;
        const size_t from = line.mark == Mark::None ? start : start + line.length;
        const std::wstring text = t.desc.substr(from, end - from);
        const float textW = std::max(40.0f, width - left - marker);
        const float h = text.empty() ? oneLine : std::max(oneLine, Measure(g, text, size, textW).Height);
        each(start, line, text, RectF(left, y, marker + textW, h));
        y += h;
        const size_t next = t.desc.find(L'\n', start);
        if (next == std::wstring::npos) break;
        start = next + 1;
    }
    return y;
}

bool Update(Graphics& g, float dt) {
    bool busy = false;
    const float font = g_cfg.font, cardW = g_cfg.width - 24;
    const bool wantOpen = g_pinned || g_hoverOpen;
    const bool dragging = g_downKind == Hit::Card && g_moved;

    // Collapsing the island also drops whatever was left in the add-task card.
    if (!wantOpen && !(g_alertRevealed && g_pinnedBefore)) {
        g_input.clear();
        g_caret = 0;
        g_typing = false;
    }

    float y = 0;
    for (auto& t : g_tasks) {
        // Closing the island closes its tasks. Hiding a pinned one keeps them, also
        // while a reminder briefly brings it back as a closed pill.
        if (!wantOpen && !(g_alertRevealed && g_pinnedBefore)) t.expanded = false;
        t.descH = t.desc.empty() ? 0 : std::ceil(WalkDesc(g, t, cardW - 56, [](size_t, const ListLine&,
                                                  const std::wstring&, const RectF&) {})) + 8;
        float target = BaseCardH(t);
        if (t.expanded) target += t.descH + t.links.size() * RowH() + RowH() + 12;
        t.targetH = t.removing ? 0 : target;
        t.targetY = y;
        if (!t.removing) y += target + 8;
        if (t.y < -1e5f) {  // new card: slide up into place
            t.y = t.targetY + (g_cfg.animations ? 16.0f : 0.0f);
            t.h = target;
        }
        const bool isDragged = dragging && t.id == g_downId;
        if (!isDragged) busy |= Ease(t.y, t.targetY, dt);
        busy |= Ease(t.h, t.targetH, dt);
        busy |= Ease(t.open, t.expanded ? 1.0f : 0.0f, dt);
        busy |= Ease(t.check, t.done ? 1.0f : 0.0f, dt);
        busy |= Ease(t.hover, t.id == g_hoverId ? 1.0f : 0.0f, dt, 20);
        busy |= Ease(t.alpha, t.removing ? 0.0f : 1.0f, dt);
    }
    g_tasks.erase(std::remove_if(g_tasks.begin(), g_tasks.end(),
                                 [](const Task& t) { return t.removing && t.h < 1; }),
                  g_tasks.end());
    g_contentH = std::max(0.0f, y - 8);

    const MONITORINFO mi = MonitorAtAnchor();
    const float workH = (mi.rcWork.bottom - mi.rcWork.top) / g_scale;
    const float maxList = std::max(120.0f, std::min(520.0f, workH - PillH() - InputH() - 80));
    const float listTarget = std::min(maxList, std::max(g_tasks.empty() ? 70.0f : 0.0f, g_contentH));
    busy |= Ease(g_listH, listTarget, dt);

    const float maxScroll = std::max(0.0f, g_contentH - listTarget);
    g_scrollTarget = std::max(0.0f, std::min(g_scrollTarget, maxScroll));
    busy |= Ease(g_scroll, g_scrollTarget, dt);

    busy |= Ease(g_open, wantOpen ? 1.0f : 0.0f, dt, 14);
    busy |= Ease(g_visible, g_hidden ? 0.0f : 1.0f, dt, 18);

    const bool noting = g_toastUntil > GetTickCount64() && g_toastKind != Note::Error;
    const float pillTarget = g_alert.active ? std::max(350.0f, font * 25)
                             : noting       ? std::max(300.0f, font * 21)
                                            : std::max(230.0f, font * 17);
    busy |= Ease(g_pillW, pillTarget, dt);
    if (g_alert.active && g_cfg.animations &&  // pulse and bell, briefly
        (GetTickCount64() - g_alert.start < kAlertMotionS * 1000 || g_hoverKind == Hit::Snooze))
        busy = true;
    const float panelH = PillH() + listTarget + InputH() + 24;
    g_upward = g_anchor.y + panelH * g_scale > mi.rcWork.bottom &&
               g_anchor.y - mi.rcWork.top > (mi.rcWork.bottom - mi.rcWork.top) / 2;

    if (dragging) {
        // Auto-scroll while a card is held near an edge.
        const float top = kMargin + (g_upward ? 0 : PillH()) + 8;
        if (g_mouse.Y < top + 24) g_scrollTarget -= 300 * dt;
        if (g_mouse.Y > top + g_listH - 24) g_scrollTarget += 300 * dt;
        size_t from = 0;
        while (from < g_tasks.size() && g_tasks[from].id != g_downId) ++from;
        if (from < g_tasks.size()) {
            g_tasks[from].y = g_mouse.Y - g_grabOffset - top + g_scroll;
            const float center = g_tasks[from].y + g_tasks[from].h / 2;
            size_t to = 0;
            for (size_t i = 0; i < g_tasks.size(); ++i)
                if (i != from && center > g_tasks[i].targetY + g_tasks[i].targetH / 2) ++to;
            if (to != from) {
                Task moved = g_tasks[from];
                g_tasks.erase(g_tasks.begin() + from);
                g_tasks.insert(g_tasks.begin() + std::min(to, g_tasks.size()), moved);
            }
        }
        busy = true;
    }
    // A message or delete confirmation needs one redraw when it runs out.
    const ULONGLONG tick = GetTickCount64();
    ULONGLONG expires = 0;
    ULONGLONG toastNext = g_toastUntil;
    if (g_toastUntil > tick && g_cfg.animations) {
        if (tick - g_toastStart < 200 || g_toastUntil - tick < 320) busy = true;  // fading
        else toastNext = g_toastUntil - 300;
    }
    for (ULONGLONG until : {toastNext, g_confirmUntil})
        if (until > tick && (!expires || until < expires)) expires = until;
    if (expires && !g_hidden) SetTimer(g_hwnd, kTimerExpire, (UINT)(expires - tick) + 20, nullptr);
    return busy;
}

// "1 minute", "5 minutes", "1 hour 30 min"
std::wstring DurationText(int minutes) {
    if (minutes < 60) return std::to_wstring(minutes) + (minutes == 1 ? L" minute" : L" minutes");
    std::wstring text = std::to_wstring(minutes / 60) + (minutes < 120 ? L" hour" : L" hours");
    if (minutes % 60) text += L" " + std::to_wstring(minutes % 60) + L" min";
    return text;
}

RectF SnoozeRect(float x, float y, float w) {
    const float d = PillH() - 18;
    return RectF(x + w - d - 12, y + 9, d, d);
}

// A bell with three "z"s rising from it. While `drift` runs, the z's ripple.
void DrawSnoozeIcon(Graphics& g, float cx, float cy, float size, float drift, bool moving) {
    Text(g, L"\uEA8F", RectF(cx - size * 0.58f, cy - size * 0.42f, size, size), Rgb(255, 255, 255),
         size * 0.46f, false, true, false, false, L"Segoe MDL2 Assets");
    for (int i = 0; i < 3; ++i) {
        const float wave = moving ? std::sin(drift * 4 - i * 0.9f) : 0.0f;
        const float zx = cx + size * (0.09f + 0.1f * i);
        const float zy = cy - size * (0.01f + 0.13f * i) - wave * size * 0.035f;
        Text(g, L"z", RectF(zx - size * 0.25f, zy - size * 0.25f, size * 0.5f, size * 0.5f),
             Rgb(255, 255, 255, 0.75f + 0.25f * wave), size * (0.22f + 0.04f * i), true, true);
    }
}

void DrawAlert(Graphics& g, float x, float y, float w) {
    const float font = g_cfg.font, h = PillH();
    const float age = (GetTickCount64() - g_alert.start) / 1000.0f;
    const bool snoozed = g_alert.snoozed, motion = g_cfg.animations;
    // A ringing reminder pulses; the confirmation is calm and fades in.
    const float pulse = !snoozed && motion && age < kAlertMotionS ? 0.5f + 0.5f * std::sin(age * 5)
                        : snoozed ? 0.3f : 0.6f;
    const float fade = snoozed && motion ? std::min(1.0f, age * 4) : 1.0f;
    const RectF pill(x + 3, y + 3, w - 6, h - 6);
    Fill(g, pill, pill.Height / 2, Accent((0.18f + 0.14f * pulse) * fade));
    Outline(g, pill, pill.Height / 2, Accent((0.55f + 0.45f * pulse) * fade), snoozed ? 1.2f : 2.0f);

    const float d = h - 20, cx = x + 12 + d / 2, cy = y + h / 2;
    Gdiplus::SolidBrush circle(Accent());
    g.FillEllipse(&circle, cx - d / 2, cy - d / 2, d, d);
    if (snoozed) {
        DrawSnoozeIcon(g, cx, cy, d, age, motion && age < kAlertMotionS);
    } else {  // the bell swings for the first couple of seconds
        const Gdiplus::GraphicsState state = g.Save();
        g.TranslateTransform(cx, cy);
        if (motion && age < 2.4f) g.RotateTransform(18 * std::sin(age * 18) * (1 - age / 2.4f));
        Text(g, L"\uEA8F", RectF(-d / 2, -d / 2, d, d), Rgb(255, 255, 255), d * 0.48f, false, true,
             false, false, L"Segoe MDL2 Assets");
        g.Restore(state);
    }

    const RectF button = SnoozeRect(x, y, w);
    const bool hot = !snoozed && g_hoverKind == Hit::Snooze;
    if (!snoozed) {
        Fill(g, button, button.Height / 2, Rgb(255, 255, 255, hot ? 0.28f : 0.12f));
        Outline(g, button, button.Height / 2, Rgb(255, 255, 255, hot ? 0.65f : 0.22f));
        DrawSnoozeIcon(g, button.X + button.Width / 2, button.Y + button.Height / 2, button.Height, age,
                       hot && motion);
    }

    const float tx = x + d + 24, tw = (snoozed ? x + w - 16 : button.X - 8) - tx;
    // The second line explains the icon while the pointer is on it.
    const std::wstring detail = hot ? L"Snooze for " + DurationText(g_cfg.snooze) : g_alert.detail;
    Text(g, g_alert.title, RectF(tx, y + 6, tw, h / 2 - 3), Rgb(255, 255, 255, fade), font, true);
    Text(g, detail, RectF(tx, y + h / 2 + 1, tw, h / 2 - 7), Rgb(214, 220, 245, fade), font * 0.82f);
}

void DrawHeader(Graphics& g, float x, float y, float w) {
    if (g_alert.active) {
        DrawAlert(g, x, y, w);
        return;
    }
    const float font = g_cfg.font, h = PillH();
    int total = 0, done = 0, overdue = 0;
    long long next = 0;
    const long long now = NowMinutes();
    for (const auto& t : g_tasks) {
        if (t.removing) continue;
        ++total;
        if (t.done) ++done;
        else if (t.due && t.due < now) ++overdue;
        else if (t.due && (!next || t.due < next)) next = t.due;
    }
    // Progress ring.
    const float d = h - 20, rx = x + 12, ry = y + 10;
    Gdiplus::Pen track(Rgb(255, 255, 255, 0.12f), 3.5f), arc(Accent(), 3.5f);
    g.DrawEllipse(&track, rx, ry, d, d);
    if (done) g.DrawArc(&arc, rx, ry, d, d, -90.0f, 360.0f * done / total);
    const int percent = total ? done * 100 / total : 0;
    Text(g, std::to_wstring(percent) + L"%", RectF(rx - 8, ry, d + 16, d), Rgb(235, 238, 248),
         font * 0.7f, true, true);

    const float tx = rx + d + 12, tw = w - (tx - x) - 24;
    std::wstring title = total ? std::to_wstring(done) + L" of " + std::to_wstring(total) + L" done"
                               : L"No tasks yet";
    Text(g, title, RectF(tx, y + 6, tw, h / 2 - 3), Rgb(242, 244, 250), font, true);
    std::wstring sub = overdue ? std::to_wstring(overdue) + L" overdue"
                     : next ? L"Next: " + DueText(next)
                     : total && done == total ? L"All clear" : L"My tasks";
    Text(g, sub, RectF(tx, y + h / 2 + 1, tw, h / 2 - 7),
         overdue ? Rgb(255, 118, 128) : Rgb(150, 158, 180), font * 0.82f);
    if (g_cfg.mode != 0) {  // pinned indicator
        Gdiplus::SolidBrush dot(g_pinned ? Accent() : Rgb(255, 255, 255, 0.18f));
        g.FillEllipse(&dot, x + w - 22, y + h / 2 - 3, 6.0f, 6.0f);
    }
}

void DrawCard(Graphics& g, const Task& t, RectF r, bool lifted, const RectF& clip) {
    const float font = g_cfg.font, a = t.alpha;
    auto addHit = [&](RectF box, Hit kind, int link = -1) {
        RectF visible;
        if (!t.removing && RectF::Intersect(visible, box, clip)) g_hits.push_back({visible, kind, t.id, link});
    };
    if (lifted) Fill(g, RectF(r.X + 2, r.Y + 6, r.Width - 4, r.Height), 14, Rgb(0, 0, 0, 0.35f));
    const int lift = (int)(8 * t.hover) + (lifted ? 10 : 0);
    Fill(g, r, 14, Rgb(34 + lift, 37 + lift, 49 + lift, a));
    Outline(g, r, 14, lifted ? Accent() : Rgb(255, 255, 255, (0.07f + 0.08f * t.hover) * a));

    const Gdiplus::GraphicsState state = g.Save();
    g.SetClip(r, Gdiplus::CombineModeIntersect);
    addHit(r, Hit::Card);

    const float base = BaseCardH(t);
    const RectF circle(r.X + 14, r.Y + base / 2 - 10, 20, 20);
    Gdiplus::Pen ring(t.done ? Accent(a) : Rgb(130, 138, 164, a), 1.8f);
    g.DrawEllipse(&ring, circle);
    if (t.check > 0.01f) {
        const float s = 20 * t.check;
        Gdiplus::SolidBrush fill(Accent(a * t.check));
        g.FillEllipse(&fill, circle.X + 10 - s / 2, circle.Y + 10 - s / 2, s, s);
        Gdiplus::Pen tick(Rgb(255, 255, 255, a * t.check), 2.2f);
        const PointF points[] = {PointF(circle.X + 5.5f, circle.Y + 10.5f),
                                 PointF(circle.X + 8.8f, circle.Y + 13.8f),
                                 PointF(circle.X + 14.8f, circle.Y + 7)};
        g.DrawLines(&tick, points, 3);
    }
    addHit(RectF(r.X + 4, r.Y, 40, base), Hit::Check);

    const float tx = r.X + 46, tw = r.Width - 58;
    const Color titleColor = t.done ? Rgb(122, 130, 154, a) : Rgb(236, 239, 247, a);
    const bool bell = HasBell(t);
    int ticked = 0, boxes = 0;
    CountBoxes(t.desc, ticked, boxes);
    const bool hasMeta = t.due || !t.links.empty() || bell || boxes;
    Text(g, t.title, RectF(tx, r.Y + 6, tw, hasMeta ? font + 12 : base - 12), titleColor, font,
         false, false, false, t.done);
    if (hasMeta) {
        const bool overdue = t.due && !t.done && t.due < NowMinutes();
        const float size = font * 0.8f, my = r.Y + font + 18, mh = font + 2;
        const Color color = overdue ? Rgb(255, 118, 128, a) : Rgb(146, 155, 180, a);
        const std::wstring count = t.links.empty() ? L"" : std::to_wstring(t.links.size());
        const float countW = count.empty() ? 0 : Measure(g, count, size, 4000).Width;
        const float clipW = count.empty() ? 0 : countW + size * 1.5f;  // number + paperclip
        const float bellW = bell ? size * 1.6f : 0;
        float cx = tx;
        if (t.due) {
            const std::wstring due = (overdue ? L"Overdue \u00B7 " : L"Due ") + DueText(t.due);
            const float dueW = std::min(Measure(g, due, size, 4000).Width, tw - clipW - bellW);
            Text(g, due, RectF(tx, my, dueW + 1, mh), color, size);
            cx += dueW + size;
        }
        if (!count.empty()) {
            cx = std::min(cx, tx + tw - clipW - bellW);
            Text(g, count, RectF(cx, my, countW + 1, mh), color, size);
            // U+E723 is the paperclip in Windows' built-in icon font.
            Text(g, L"\uE723", RectF(cx + countW - size * 0.15f, my + 1, size * 2, mh), color, size,
                 false, false, false, false, L"Segoe MDL2 Assets");
            cx += clipW + size * 0.5f;
        }
        if (bell) {  // U+EA8F is the bell in the same icon font
            Text(g, L"\uEA8F", RectF(cx, my + 1, size * 2, mh), Accent(a), size, false, false, false,
                 false, L"Segoe MDL2 Assets");
            cx += bellW + size * 0.5f;
        }
        if (boxes) {  // U+E73A is a ticked box in the icon font
            const Color tint = ticked == boxes ? Accent(a) : color;
            Text(g, L"\uE73A", RectF(cx, my + 1, size * 2, mh), tint, size, false, false, false, false,
                 L"Segoe MDL2 Assets");
            Text(g, std::to_wstring(ticked) + L"/" + std::to_wstring(boxes),
                 RectF(cx + size * 1.35f, my, size * 4, mh), tint, size);
        }
    }

    if (t.open > 0.01f) {
        const float oa = a * t.open;
        float y = r.Y + base;
        if (t.descH > 0) {
            const float size = font - 1, oneLine = Measure(g, L"Ag", size, 4000).Height;
            WalkDesc(g, t, tw, [&](size_t start, const ListLine& line, const std::wstring& text,
                                   const RectF& at) {
                const float x = tx + at.X, top = y + at.Y;
                const bool done = line.mark == Mark::Done;
                float marker = 0;
                if (line.mark == Mark::Open || done) {
                    marker = size * 1.6f;
                    const float d = size;
                    const RectF box(x + 1, top + (oneLine - d) / 2, d, d);
                    if (done) {
                        Fill(g, box, 4, Accent(oa));
                        Gdiplus::Pen tick(Rgb(255, 255, 255, oa), 1.7f);
                        const PointF points[] = {PointF(box.X + d * 0.22f, box.Y + d * 0.52f),
                                                 PointF(box.X + d * 0.43f, box.Y + d * 0.72f),
                                                 PointF(box.X + d * 0.79f, box.Y + d * 0.3f)};
                        g.DrawLines(&tick, points, 3);
                    } else {
                        Outline(g, box, 4, Accent(oa), 1.5f);
                    }
                    addHit(RectF(x - 4, top, marker + 6, oneLine), Hit::Sub, (int)start);
                } else if (line.mark == Mark::Bullet) {
                    marker = size * 1.1f;
                    Gdiplus::SolidBrush dot(Accent(oa));
                    g.FillEllipse(&dot, x + 3, top + oneLine / 2 - 2.5f, 5.0f, 5.0f);
                } else if (line.mark == Mark::Number) {
                    marker = size * 1.7f;
                    Text(g, std::to_wstring(line.number) + L".", RectF(x, top, marker + 6, oneLine),
                         Accent(oa), size);
                }
                Text(g, text, RectF(x + marker, top, at.Width - marker + 2, at.Height + 2),
                     done ? Rgb(122, 130, 154, oa) : Rgb(186, 193, 213, oa), size, false, false, true,
                     done);
            });
            y += t.descH;
        }
        for (size_t i = 0; i < t.links.size(); ++i) {
            const RectF chip(tx, y + 2, tw, RowH() - 5);
            const bool hot = g_hoverId == t.id && g_hoverKind == Hit::Link &&
                             g_mouse.Y >= chip.Y && g_mouse.Y < chip.Y + chip.Height;
            Fill(g, chip, 8, Accent((hot ? 0.30f : 0.15f) * oa));
            Text(g, L"\u2197  " + LinkLabel(t.links[i]), RectF(chip.X + 8, chip.Y, chip.Width - 12, chip.Height),
                 Rgb(214, 220, 255, oa), font - 1);
            addHit(chip, Hit::Link, (int)i);
            y += RowH();
        }
        const RectF edit(tx, y + 6, 70, RowH() - 2);
        const bool confirming = g_confirmId == t.id && g_confirmUntil > GetTickCount64();
        const RectF del(tx + 78, y + 6, confirming ? tw - 78 : 78, RowH() - 2);
        Fill(g, edit, 8, Rgb(255, 255, 255, 0.09f * oa));
        Text(g, L"Edit", edit, Rgb(226, 230, 244, oa), font - 1, false, true);
        Fill(g, del, 8, Rgb(255, 90, 105, (confirming ? 0.35f : 0.14f) * oa));
        Text(g, confirming ? L"Click again to delete" : L"Delete", del, Rgb(255, 170, 176, oa),
             font - 1, false, true);
        addHit(edit, Hit::Edit);
        addHit(del, Hit::Delete);
    }
    g.Restore(state);
}

// The saved / discarded message that briefly takes over the pill.
void DrawNote(Graphics& g, float x, float y, float w) {
    const float font = g_cfg.font, h = PillH();
    const ULONGLONG now = GetTickCount64();
    float a = 1;
    if (g_cfg.animations)
        a = std::max(0.0f, std::min({1.0f, (now - g_toastStart) / 180.0f, (g_toastUntil - now) / 300.0f}));
    const bool saved = g_toastKind == Note::Saved;
    const RectF pill(x + 3, y + 3, w - 6, h - 6);
    Fill(g, pill, pill.Height / 2, Rgb(18, 20, 28, a));  // covers the header
    Fill(g, pill, pill.Height / 2, saved ? Accent(0.2f * a) : Rgb(255, 255, 255, 0.06f * a));
    Outline(g, pill, pill.Height / 2, saved ? Accent(0.8f * a) : Rgb(150, 158, 180, 0.45f * a), 1.5f);

    const float d = h - 22, cx = x + 13 + d / 2, cy = y + h / 2;
    Gdiplus::SolidBrush circle(saved ? Accent(a) : Rgb(92, 99, 122, a));
    g.FillEllipse(&circle, cx - d / 2, cy - d / 2, d, d);
    Gdiplus::Pen mark(Rgb(255, 255, 255, a), 2.3f);
    mark.SetStartCap(Gdiplus::LineCapRound);
    mark.SetEndCap(Gdiplus::LineCapRound);
    if (saved) {  // a tick
        g.DrawLine(&mark, cx - d * 0.2f, cy + d * 0.01f, cx - d * 0.05f, cy + d * 0.16f);
        g.DrawLine(&mark, cx - d * 0.05f, cy + d * 0.16f, cx + d * 0.22f, cy - d * 0.14f);
    } else {  // a cross
        g.DrawLine(&mark, cx - d * 0.14f, cy - d * 0.14f, cx + d * 0.14f, cy + d * 0.14f);
        g.DrawLine(&mark, cx + d * 0.14f, cy - d * 0.14f, cx - d * 0.14f, cy + d * 0.14f);
    }

    const float tx = x + d + 25, tw = x + w - 14 - tx;
    const Color main = saved ? Rgb(255, 255, 255, a) : Rgb(212, 217, 232, a);
    if (g_toastDetail.empty()) {
        Text(g, g_toast, RectF(tx, y, tw, h), main, font, true);
        return;
    }
    // The second line is a light shade of the accent color.
    auto light = [](int c) { return (BYTE)(c + (255 - c) * 2 / 5); };
    const Color soft = Rgb(light(GetRValue(g_cfg.accent)), light(GetGValue(g_cfg.accent)),
                           light(GetBValue(g_cfg.accent)), a);
    Text(g, g_toast, RectF(tx, y + 6, tw, h / 2 - 3), main, font, true);
    Text(g, g_toastDetail, RectF(tx, y + h / 2 + 1, tw, h / 2 - 7), soft, font * 0.82f);
}

void Render() {
    EnsureGdiplus();
    const float pillH = PillH();
    const float fullH = pillH + g_listH + InputH() + 24;
    const float w = g_pillW + (g_cfg.width - g_pillW) * g_open;
    const float h = pillH + (fullH - pillH) * g_open;
    const int pw = (int)std::ceil((w + kMargin * 2) * g_scale);
    const int ph = (int)std::ceil((h + kMargin * 2) * g_scale);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = pw;
    bi.bmiHeader.biHeight = -ph;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) {
        DeleteDC(memory);
        ReleaseDC(nullptr, screen);
        return;
    }
    HGDIOBJ old = SelectObject(memory, dib);
    {
        Gdiplus::Bitmap surface(pw, ph, pw * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
        Graphics g(&surface);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
        g.ScaleTransform(g_scale, g_scale);
        g_hits.clear();

        const RectF island(kMargin, kMargin, w, h);
        const float radius = pillH / 2 + (22 - pillH / 2) * g_open;
        for (int i = 8; i > 0; i -= 2)
            Fill(g, RectF(island.X - i, island.Y - i + 3, w + i * 2, h + i * 2), radius + i,
                 Rgb(0, 0, 0, 0.05f));
        Fill(g, island, radius, Rgb(18, 20, 28));
        Outline(g, island, radius, Rgb(255, 255, 255, 0.11f));
        GraphicsPath shape;
        RoundedPath(shape, island, radius);
        g.SetClip(&shape);

        const float headerY = kMargin + (g_upward ? h - pillH : 0);
        DrawHeader(g, kMargin, headerY, w);
        g_hits.push_back({RectF(kMargin, headerY, w, pillH), Hit::Header, 0, -1});
        if (g_alert.active && !g_alert.snoozed)  // added later, so it wins over the header
            g_hits.push_back({SnoozeRect(kMargin, headerY, w), Hit::Snooze, 0, -1});

        if (g_open > 0.05f) {
            const float left = kMargin + (w - g_cfg.width) / 2 + 12, cardW = g_cfg.width - 24;
            const float top = kMargin + (g_upward ? 0 : pillH) + 8;
            const RectF list(left, top, cardW, g_listH);
            const Gdiplus::GraphicsState state = g.Save();
            g.SetClip(list, Gdiplus::CombineModeIntersect);
            const Task* dragged = nullptr;
            const bool ready = g_open > 0.9f;
            for (const auto& t : g_tasks) {
                const RectF r(left, top + t.y - g_scroll, cardW, t.h);
                if (g_downKind == Hit::Card && g_moved && t.id == g_downId) dragged = &t;
                else if (r.Y < top + g_listH && r.Y + r.Height > top)
                    DrawCard(g, t, r, false, ready ? list : RectF(0, 0, 0, 0));
            }
            if (dragged)
                DrawCard(g, *dragged, RectF(left, top + dragged->y - g_scroll, cardW, dragged->h),
                         true, list);
            if (g_tasks.empty())
                Text(g, L"Nothing to do.", list, Rgb(135, 143, 166), g_cfg.font, false, true);
            g.Restore(state);
            if (g_contentH > g_listH + 1) {
                const float thumb = std::max(24.0f, g_listH * g_listH / g_contentH);
                const float pos = (g_listH - thumb) * g_scroll / (g_contentH - g_listH);
                Fill(g, RectF(left + cardW + 4, top + pos, 4, thumb), 2, Rgb(255, 255, 255, 0.22f));
            }

            const float iy = top + g_listH + 8, ih = InputH();
            // A greyed-out card that wakes up once it is being typed into. Only the
            // "+", where a task has its circle, is always in full colour.
            const RectF box(left, iy, cardW, ih);
            const float side = g_cfg.font + 22;
            const RectF add(box.X + 6, iy + (ih - side) / 2, side, side);
            const float tx = add.X + side + 12, tw = box.X + box.Width - tx - 12;
            const bool focused = g_typing && GetFocus() == g_hwnd;
            Fill(g, box, 14, Rgb(255, 255, 255, focused ? 0.07f : 0.025f));
            if (focused) Outline(g, box, 14, Accent(0.8f));
            const Gdiplus::GraphicsState inputState = g.Save();
            g.SetClip(RectF(tx - 2, iy, tw + 4, ih), Gdiplus::CombineModeIntersect);
            const float before = g_input.empty() ? 0
                : Measure(g, g_input.substr(0, g_caret), g_cfg.font, 20000).Width - g_cfg.font / 3;
            const float shift = std::max(0.0f, before - (tw - 8));
            if (g_input.empty())
                Text(g, L"Add a task", RectF(tx, iy, tw, ih),
                     focused ? Rgb(128, 136, 160) : Rgb(92, 99, 122), g_cfg.font);
            else
                Text(g, g_input, RectF(tx - shift, iy, 20000, ih),
                     focused ? Rgb(238, 240, 248) : Rgb(110, 117, 142), g_cfg.font);
            if (focused && g_caretOn)
                Fill(g, RectF(tx + 1 + std::max(0.0f, before) - shift, iy + 12, 1.5f, ih - 24), 0.5f,
                     Accent());
            g.Restore(inputState);
            Fill(g, add, 12, Accent());
            Text(g, L"+", add, Rgb(255, 255, 255), g_cfg.font * 1.4f, false, true);
            if (ready) {
                g_hits.push_back({box, Hit::Input, 0, -1});
                g_hits.push_back({add, Hit::Add, 0, -1});
            }
        }
        if (g_toastUntil > GetTickCount64()) {
            if (g_toastKind == Note::Error) {
                const RectF r(kMargin + 8, headerY + 6, w - 16, pillH - 12);
                Fill(g, r, r.Height / 2, Rgb(122, 46, 58));
                Text(g, g_toast, r, Rgb(255, 232, 234), g_cfg.font * 0.9f, false, true);
            } else {
                DrawNote(g, kMargin, headerY, w);
            }
        }
    }

    const RECT work = MonitorAtAnchor().rcWork;
    POINT pos{g_anchor.x - pw / 2,
              g_upward ? g_anchor.y + (LONG)((pillH + kMargin) * g_scale) - ph
                       : g_anchor.y - (LONG)(kMargin * g_scale)};
    const LONG margin = (LONG)(kMargin * g_scale);
    pos.x = std::max(work.left - margin, std::min(pos.x, work.right - pw + margin));
    POINT source{0, 0};
    SIZE size{pw, ph};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, (BYTE)(255 * g_visible * g_cfg.opacity / 100), AC_SRC_ALPHA};
    UpdateLayeredWindow(g_hwnd, screen, &pos, &size, memory, &source, 0, &blend, ULW_ALPHA);
    SelectObject(memory, old);
    DeleteObject(dib);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
}

// ---- resources: held only while they are being used

void EnsureGdiplus() {
    if (g_gdiplus) return;
    Gdiplus::GdiplusStartupInput input;
    Gdiplus::GdiplusStartup(&g_gdiplus, &input, nullptr);
}

void ReleaseGdiplus() {
    if (!g_gdiplus) return;
    Gdiplus::GdiplusShutdown(g_gdiplus);
    g_gdiplus = 0;
}

bool CaretActive() { return !g_hidden && g_typing && GetFocus() == g_hwnd && g_open > 0.9f; }

// Frees what can be rebuilt later and hands idle memory back to Windows.
void Trim() {
    KillTimer(g_hwnd, kTimerTrim);
    if (g_frameRunning || g_editor || g_inMenu || g_tracking || CaretActive()) return;
    if (!g_alert.active && !g_chime.empty()) {
        PlaySoundW(nullptr, nullptr, 0);  // before its samples are freed
        std::vector<uint8_t>().swap(g_chime);
    }
    ReleaseGdiplus();
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

// Called when an animation has finished.
void Settle() {
    if (g_hidden) {
        Trim();
        return;
    }
    UpdateHover();  // the island may have moved out from under the pointer
    g_caretOn = true;
    if (CaretActive()) SetTimer(g_hwnd, kTimerCaret, 530, nullptr);
    else KillTimer(g_hwnd, kTimerCaret);
    SetTimer(g_hwnd, kTimerTrim, kTrimAfterMs, nullptr);
}

void Frame() {
    EnsureGdiplus();
    const ULONGLONG now = GetTickCount64();
    const float dt = std::min(0.05f, std::max(0.001f, (now - g_lastFrame) / 1000.0f));
    g_lastFrame = now;
    bool busy;
    {
        HDC dc = GetDC(g_hwnd);
        {
            Graphics measure(dc);
            busy = Update(measure, dt);
        }
        ReleaseDC(g_hwnd, dc);
    }
    Render();
    if (g_hidden && g_visible <= 0) ShowWindow(g_hwnd, SW_HIDE);
    if (!busy) {
        KillTimer(g_hwnd, kTimerFrame);
        g_frameRunning = false;
        Settle();
    }
}

void StartFrames() {
    if (!g_hwnd || g_frameRunning || (g_hidden && !IsWindowVisible(g_hwnd))) return;
    g_frameRunning = true;
    g_lastFrame = GetTickCount64();
    SetTimer(g_hwnd, kTimerFrame, 15, nullptr);
}

// ---------------------------------------------------------------- Actions

void AddTask(const std::wstring& title, const std::vector<std::wstring>& links = {}) {
    if (title.find_first_not_of(L" \t") == std::wstring::npos) return;
    Task t;
    t.id = g_nextId++;
    t.title = title.substr(0, 240);
    t.links = links;
    g_tasks.push_back(t);
    g_scrollTarget = 1e9f;  // clamped to the bottom on the next frame
    SaveTasks();
    StartFrames();
}

void SubmitInput() {
    AddTask(g_input);
    g_input.clear();
    g_caret = 0;
    StartFrames();
}

void RaiseIsland() {
    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// Another program's always-on-top window, which may raise itself over us.
bool IsRival(HWND window) {
    if (!window || !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST)) return false;
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    return process != GetCurrentProcessId();
}

// Is something visible drawn over the island? Only looks at windows above it.
bool IsCovered() {
    RECT island, other, overlap;
    GetWindowRect(g_hwnd, &island);
    InflateRect(&island, -(int)(kMargin * g_scale), -(int)(kMargin * g_scale));
    int left = 200;  // the list can change while it is being walked
    for (HWND w = GetWindow(g_hwnd, GW_HWNDPREV); w && left--; w = GetWindow(w, GW_HWNDPREV)) {
        if (!IsWindowVisible(w) || !IsRival(w)) continue;
        DWORD cloaked = 0;  // on another virtual desktop, or suspended
        DwmGetWindowAttribute(w, 14 /* cloaked */, &cloaked, sizeof(cloaked));
        if (!cloaked && GetWindowRect(w, &other) && IntersectRect(&overlap, &island, &other)) return true;
    }
    return false;
}

// Checks once a second, but only while the window in use is always-on-top.
void WatchRival(HWND active) {
    if (IsRival(active)) SetTimer(g_hwnd, kTimerCover, 1000, nullptr);
    else KillTimer(g_hwnd, kTimerCover);
}

void CoverCheck() {
    if (!g_editor && !g_inMenu && IsCovered()) RaiseIsland();
    WatchRival(GetForegroundWindow());
}

// Stays above other topmost windows. Runs when the active window changes.
void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND active, LONG, LONG, DWORD, DWORD) {
    if (!g_hwnd || g_hidden) return;
    if (!g_editor && !g_inMenu) RaiseIsland();
    WatchRival(active);
}

// Starts or stops everything that only a visible island needs.
void Watch(bool visible) {
    if (visible) {
        if (!g_foregroundHook)
            g_foregroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                               OnForeground, 0, 0,
                                               WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        RaiseIsland();
        WatchRival(GetForegroundWindow());
        ScheduleRefresh();
        return;
    }
    if (g_foregroundHook) {
        UnhookWinEvent(g_foregroundHook);
        g_foregroundHook = nullptr;
    }
    for (UINT_PTR id : {kTimerHover, kTimerCaret, kTimerExpire, kTimerRefresh, kTimerTrim, kTimerCover})
        KillTimer(g_hwnd, id);
    g_hoverPending = 0;
    g_tracking = false;
    g_hoverKind = Hit::None;
    g_hoverId = 0;
}

void SetHidden(bool hidden) {
    if (hidden && !g_hotkeyOk) {
        Toast(L"Set a working shortcut before hiding");
        return;
    }
    g_hidden = hidden;
    if (hidden) {
        Watch(false);
        FlushTasks();
    } else {
        ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
        ClampAnchor();
        Watch(true);
    }
    StartFrames();
}

void OpenLink(const std::wstring& link) {
    const std::wstring target = LinkTarget(link);
    std::wstring folder;  // programs start in their own folder
    const size_t slash = target.find_last_of(L"\\/");
    if (!IsWebAddress(target) && slash != std::wstring::npos) folder = target.substr(0, slash + 1);
    const auto result = (INT_PTR)ShellExecuteW(nullptr, nullptr, target.c_str(), nullptr,
                                               folder.empty() ? nullptr : folder.c_str(), SW_SHOWNORMAL);
    if (result <= 32) Toast(L"Could not open " + LinkLabel(link));
}

std::vector<std::wstring> DroppedFiles(HDROP drop) {
    std::vector<std::wstring> files;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        std::wstring path(DragQueryFileW(drop, i, nullptr, 0) + 1, 0);
        path.resize(DragQueryFileW(drop, i, &path[0], (UINT)path.size()));
        files.push_back(path);
    }
    return files;
}

// ---------------------------------------------------------------- Editor window

int Px(int value) { return (int)(value * g_editorScale); }

std::wstring WindowText(HWND control) {
    std::wstring s(GetWindowTextLengthW(control) + 1, 0);
    s.resize(GetWindowTextW(control, &s[0], (int)s.size()));
    return s;
}

// System edit controls type a stray character for Ctrl+Backspace (0x7F).
LRESULT CALLBACK WordDeleteProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR id,
                                DWORD_PTR) {
    if (msg == WM_CHAR && wParam == 0x7F) {
        DWORD start = 0, end = 0;
        SendMessageW(hwnd, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
        if (start == end) {  // otherwise just delete the selection
            std::wstring text(GetWindowTextLengthW(hwnd) + 1, 0);
            text.resize(GetWindowTextW(hwnd, &text[0], (int)text.size()));
            SendMessageW(hwnd, EM_SETSEL, WordStart(text, end), end);
        }
        SendMessageW(hwnd, EM_REPLACESEL, TRUE, (LPARAM)L"");  // TRUE: Ctrl+Z restores it
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, WordDeleteProc, id);
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void LayoutDesc();
void FollowCaret();
int DescLineHeight();

TextEdit ReadBox(HWND box, bool& selection) {
    DWORD start = 0, end = 0;
    SendMessageW(box, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
    selection = start != end;
    return {WindowText(box), end};
}

// Changes only what differs, as one step that Ctrl+Z can take back.
void ApplyEdit(HWND box, const TextEdit& e) {
    const std::wstring old = WindowText(box);
    size_t head = 0, tail = 0;
    const size_t most = std::min(old.size(), e.text.size());
    while (head < most && old[head] == e.text[head]) ++head;
    while (tail < most - head && old[old.size() - 1 - tail] == e.text[e.text.size() - 1 - tail]) ++tail;
    if (head && old[head - 1] == L'\r') --head;  // never split a line break
    if (tail && old[old.size() - tail] == L'\n') --tail;
    if (old != e.text) {
        SendMessageW(box, EM_SETSEL, head, old.size() - tail);
        const std::wstring part = e.text.substr(head, e.text.size() - tail - head);
        SendMessageW(box, EM_REPLACESEL, TRUE, (LPARAM)part.c_str());
    }
    SendMessageW(box, EM_SETSEL, e.caret, e.caret);
    LayoutDesc();
    FollowCaret();
}

// Is this point of the box on a checkbox? Gives the start of its line.
bool BoxAt(HWND box, LPARAM point, size_t& start) {
    const std::wstring text = WindowText(box);
    const size_t index = std::min<size_t>(LOWORD(SendMessageW(box, EM_CHARFROMPOS, 0, point)), text.size());
    start = LineStart(text, index);
    const ListLine line = ReadLine(text, start);
    if (line.mark != Mark::Open && line.mark != Mark::Done) return false;
    const LRESULT from = SendMessageW(box, EM_POSFROMCHAR, start + line.indent, 0);
    const LRESULT to = SendMessageW(box, EM_POSFROMCHAR, start + line.indent + 1, 0);
    const int x = GET_X_LPARAM(point), y = GET_Y_LPARAM(point);
    return x >= (short)LOWORD(from) - 2 && x < (short)LOWORD(to) && y >= (short)HIWORD(from) &&
           y < (short)HIWORD(from) + DescLineHeight();
}

void ToggleInBox(HWND box, size_t start) {
    bool selection;
    TextEdit e = ReadBox(box, selection);
    if (ToggleBox(e.text, start)) ApplyEdit(box, e);
}

bool OnListLine(HWND box) {
    bool selection;
    const TextEdit e = ReadBox(box, selection);
    return ReadLine(e.text, LineStart(e.text, e.caret)).mark != Mark::None;
}

// List typing. Returns true if the message has been dealt with.
bool ListInput(HWND box, UINT msg, WPARAM wParam, LPARAM lParam) {
    bool selection;
    size_t start;
    if ((msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) && BoxAt(box, lParam, start)) {
        SetFocus(box);
        ToggleInBox(box, start);
        return true;
    }
    if (msg == WM_KEYDOWN && wParam == VK_TAB) {
        TextEdit e = ReadBox(box, selection);
        if (!ListIndent(e, GetKeyState(VK_SHIFT) < 0)) return false;
        ApplyEdit(box, e);
        return true;
    }
    if (msg != WM_CHAR) return false;
    if (wParam == L'\t') return OnListLine(box);  // the key press indented it
    TextEdit e = ReadBox(box, selection);
    if (wParam == L'\n') {  // Ctrl+Enter ticks the current line
        const size_t at = LineStart(e.text, e.caret);
        if (!ToggleBox(e.text, at)) return false;
    } else if (selection || !((wParam == L'\r' && ListEnter(e)) || (wParam == L'\b' && ListBackspace(e)))) {
        return false;
    }
    ApplyEdit(box, e);
    return true;
}

// The description box sits inside a frame window the size of the visible field.
// Edit controls can draw outside their own bounds (typing, the caret), but never
// outside their parent, so this is what keeps the sliding box inside the field.
HWND DescBox() { return GetDlgItem(GetDlgItem(g_editor, kIdDescHost), kIdDesc); }

// Passes what the box says to its parent on to the editor.
LRESULT CALLBACK DescHostProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_COMMAND:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_MOUSEWHEEL:
        return SendMessageW(GetParent(hwnd), msg, wParam, lParam);
    case WM_CLOSE:  // a multiline box sends this on Esc
        PostMessageW(GetParent(hwnd), WM_CLOSE, 0, 0);
        return 0;
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(hwnd, &r);
        FillRect((HDC)wParam, &r, g_fieldBg);
        return 1;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// The description box is made as tall as its text and slid up and down inside
// the field, clipped to it. That scrolls by pixels instead of whole lines.
LRESULT CALLBACK DescProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    // The editor decides what the wheel scrolls, by where the pointer is.
    if (msg == WM_MOUSEWHEEL) return SendMessageW(GetParent(hwnd), msg, wParam, lParam);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, DescProc, id);
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_GETDLGCODE) {  // Tab indents a list item, else moves to the next field
        LRESULT code = DefSubclassProc(hwnd, msg, wParam, lParam);
        const MSG* key = reinterpret_cast<const MSG*>(lParam);
        if (key && (key->message == WM_KEYDOWN || key->message == WM_CHAR) && key->wParam == VK_TAB) {
            if (OnListLine(hwnd)) code |= DLGC_WANTTAB;
            else code &= ~(DLGC_WANTTAB | DLGC_WANTALLKEYS);
        }
        return code;
    }
    if (msg == WM_SETCURSOR) {
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(hwnd, &p);
        size_t start;
        if (BoxAt(hwnd, MAKELPARAM(p.x, p.y), start)) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
    }
    if (ListInput(hwnd, msg, wParam, lParam)) return 0;
    if (msg == WM_PAINT && !wParam) {  // drawn off screen, so sliding doesn't flicker
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        const RECT& r = ps.rcPaint;
        HDC memory = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, std::max(1L, r.right - r.left),
                                                std::max(1L, r.bottom - r.top));
        HGDIOBJ old = SelectObject(memory, bitmap);
        SetViewportOrgEx(memory, -r.left, -r.top, nullptr);
        FillRect(memory, &r, g_fieldBg);
        DefSubclassProc(hwnd, WM_PAINT, (WPARAM)memory, 0);
        BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, memory, r.left, r.top, SRCCOPY);
        SelectObject(memory, old);
        DeleteObject(bitmap);
        DeleteDC(memory);
        EndPaint(hwnd, &ps);
        return 0;
    }
    // A "page" is the visible part, not the whole tall box.
    if (msg == WM_KEYDOWN && (wParam == VK_PRIOR || wParam == VK_NEXT)) {
        for (int i = 0; i < 3; ++i)
            DefSubclassProc(hwnd, msg, wParam == VK_PRIOR ? VK_UP : VK_DOWN, lParam);
        FollowCaret();
        return 0;
    }
    // Removing or pasting lines can leave the numbering out of step.
    const bool mayMove = msg == WM_PASTE || msg == WM_CUT || msg == WM_CLEAR ||
                         (msg == WM_KEYDOWN && wParam == VK_DELETE) ||
                         (msg == WM_CHAR && (wParam == L'\b' || wParam == 0x16 || wParam == 0x18 || wParam == 0x7F));
    auto lines = [hwnd] {
        const std::wstring text = WindowText(hwnd);
        return std::count(text.begin(), text.end(), L'\n');
    };
    const auto before = mayMove ? lines() : 0;
    const LRESULT result = DefSubclassProc(hwnd, msg, wParam, lParam);
    bool selection;
    if (msg == WM_CHAR && wParam == L' ') {
        TextEdit e = ReadBox(hwnd, selection);
        if (ConvertMarker(e)) ApplyEdit(hwnd, e);
    } else if (mayMove && lines() != before) {
        TextEdit e = ReadBox(hwnd, selection);
        Renumber(e);
        if (e.text != WindowText(hwnd)) ApplyEdit(hwnd, e);
    }
    const bool edited = msg == WM_CHAR || msg == WM_PASTE || msg == WM_CUT || msg == WM_CLEAR ||
                        msg == WM_UNDO || msg == EM_REPLACESEL || msg == WM_IME_COMPOSITION ||
                        (msg == WM_KEYDOWN && wParam == VK_DELETE);
    if (edited) LayoutDesc();
    if (edited || msg == WM_KEYDOWN || msg == WM_LBUTTONDOWN ||
        (msg == WM_MOUSEMOVE && GetCapture() == hwnd))  // selecting by dragging
        FollowCaret();
    return result;
}

HWND Child(HWND parent, PCWSTR cls, PCWSTR text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, Px(x), Px(y), Px(w), Px(h),
                             parent, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_editorFont, TRUE);
    if (lstrcmpiW(cls, L"EDIT") == 0) SetWindowSubclass(c, WordDeleteProc, 1, 0);
    return c;
}


// The editor is painted entirely by the mod. Only the text and time boxes are
// system edit controls (borderless, inside painted frames), so that typing,
// selection, clipboard and input methods keep working.
constexpr int kEditorW = 720, kEditorH = 610;
constexpr int kLinkRows = 3;
constexpr float kListY = 467, kRowStep = 27;  // the rows of the links list
constexpr int kBubbleW = 272, kBubbleH = 376, kBubbleTop = 178;

enum Action {
    aNone, aClose, aAddFile, aPaste, aRow, aRemove, aPrevMonth, aNextMonth, aDay, aQuick,
    aHourDown, aHourUp, aMinuteDown, aMinuteUp, aCancel, aSave, aTab, aRemind, aClear, aDone, aName, aMenu,
    aClearLinks
};
struct Spot {
    RectF rect;
    Action action;
    int arg;
};
struct When {
    bool set = false;  // used by the deadline only
    int year = 0, month = 1, day = 1, hour = 18, minute = 0;
};
struct EditorState {
    bool titleError = false, isNew = true;
    When due, custom;  // the deadline and a custom reminder time
    int remindMode = 1;
    bool reminderTab = false;  // which of the two the pop-up is editing
    bool bubble = false;  // the pop-up is open
    ULONGLONG opening = 0;  // when it started to unfold
    int renaming = -1, menu = -1;  // link being renamed, or with its menu open
    float menuX = 0, menuY = 0;
    int viewYear = 0, viewMonth = 1;
    int selected = -1, scroll = 0;
    Action hover = aNone, down = aNone;
    int hoverArg = 0, downArg = 0;
    bool dragScroll = false;  // the description's scrollbar thumb is held
    float grab = 0;  // where on the thumb it was taken
    float offset = 0, target = 0;  // how far the description has slid, in pixels
    ULONGLONG tick = 0;  // last animation step
} g_ed;
std::vector<Spot> g_spots, g_bubbleSpots;

void CloseBubble();
void LayoutLinks();
HWND TimeBox(int id) { return GetDlgItem(g_bubble, id); }

int SelectedLink() {
    return g_ed.selected >= 0 && g_ed.selected < (int)g_editLinks.size() ? g_ed.selected : -1;
}

// How tall the description's text area is: taller while there are no links.
float DescViewH() { return g_editLinks.empty() ? 280.0f : 194.0f; }

// Finishes renaming a link. A blank or unchanged name means the default.
void EndRename(bool keep) {
    const int i = g_ed.renaming;
    if (i < 0) return;
    g_ed.renaming = -1;  // first: hiding the box reports losing the focus again
    HWND box = GetDlgItem(g_editor, kIdLinkName);
    if (keep && i < (int)g_editLinks.size()) {
        std::wstring name = WindowText(box);
        const size_t first = name.find_first_not_of(L" \t");
        name = first == std::wstring::npos
                   ? L""
                   : name.substr(first, name.find_last_not_of(L" \t") - first + 1);
        const std::wstring target = LinkTarget(g_editLinks[i]);
        if (name == DefaultLinkName(target)) name.clear();
        g_editLinks[i] = name.empty() ? target : target + L"\n" + name;
    }
    if (GetFocus() == box) SetFocus(g_editor);
    ShowWindow(box, SW_HIDE);
    InvalidateRect(g_editor, nullptr, FALSE);
}

void RefreshLinkList(int select = -1) {
    EndRename(true);
    g_ed.selected = select;
    g_ed.menu = -1;
    const int maxScroll = std::max(0, (int)g_editLinks.size() - kLinkRows);
    if (select >= 0) g_ed.scroll = std::max(select - kLinkRows + 1, std::min(g_ed.scroll, select));
    g_ed.scroll = std::max(0, std::min(g_ed.scroll, maxScroll));
    LayoutLinks();
}

void BeginRename(int i) {
    if (i < 0 || i >= (int)g_editLinks.size()) return;
    RefreshLinkList(i);  // selects it and scrolls it into view
    HWND box = GetDlgItem(g_editor, kIdLinkName);
    SetWindowTextW(box, LinkLabel(g_editLinks[i]).c_str());
    SetWindowPos(box, HWND_TOP, Px(52), Px((int)(kListY + (i - g_ed.scroll) * kRowStep) + 3), Px(186),
                 Px(20), SWP_SHOWWINDOW);
    g_ed.renaming = i;
    SetFocus(box);
    SendMessageW(box, EM_SETSEL, 0, -1);
}

void RemoveLink(int i) {
    EndRename(true);
    if (i < 0 || i >= (int)g_editLinks.size()) return;
    g_editLinks.erase(g_editLinks.begin() + i);
    RefreshLinkList();
}

// Adds links and scrolls to the last one.
void AddEditorLinks(const std::vector<std::wstring>& targets) {
    if (targets.empty()) return;
    EndRename(true);
    CloseBubble();
    g_editLinks.insert(g_editLinks.end(), targets.begin(), targets.end());
    RefreshLinkList((int)g_editLinks.size() - 1);
    SetFocus(g_editor);  // ready for another paste
}

// Picks the web addresses and existing paths out of some text, one per line.
std::vector<std::wstring> TargetsFromText(const wchar_t* text, size_t length) {
    std::vector<std::wstring> targets;
    std::wstring line;
    for (size_t i = 0;; ++i) {
        const wchar_t c = i < length ? text[i] : L'\0';
        if (c && c != L'\n' && c != L'\r') {
            line += c;
            continue;
        }
        const std::wstring target = NormalizeAddress(line);
        line.clear();
        // Skip ordinary text.
        if (!target.empty() &&
            (IsWebAddress(target) || target.compare(0, 7, L"mailto:") == 0 ||
             GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES))
            targets.push_back(target);
        if (!c) break;
    }
    return targets;
}

std::vector<std::wstring> TargetsFromHandle(HANDLE data) {
    std::vector<std::wstring> targets;
    if (const auto* text = static_cast<const wchar_t*>(GlobalLock(data))) {
        targets = TargetsFromText(text, GlobalSize(data) / sizeof(wchar_t));
        GlobalUnlock(data);
    }
    return targets;
}

// Accepts files copied in Explorer, or text.
void PasteLinks() {
    if (!OpenClipboard(g_editor)) return;
    std::vector<std::wstring> targets;
    if (HANDLE files = GetClipboardData(CF_HDROP))
        targets = DroppedFiles((HDROP)files);
    else if (HANDLE data = GetClipboardData(CF_UNICODETEXT))
        targets = TargetsFromHandle(data);
    CloseClipboard();
    if (targets.empty()) MessageBeep(MB_ICONWARNING);
    AddEditorLinks(targets);
}

// Drag and drop into the editor. Browsers do not drag links as files, so this
// needs an OLE drop target; WM_DROPFILES would only ever receive files.
CLIPFORMAT UrlFormat() {
    static const auto format = (CLIPFORMAT)RegisterClipboardFormatW(L"UniformResourceLocatorW");
    return format;
}

FORMATETC Format(CLIPFORMAT type) { return {type, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }

std::vector<std::wstring> TargetsFromDrop(IDataObject* data) {
    // Real files first, then a browser's link, then plain text.
    for (CLIPFORMAT type : {(CLIPFORMAT)CF_HDROP, UrlFormat(), (CLIPFORMAT)CF_UNICODETEXT}) {
        FORMATETC format = Format(type);
        STGMEDIUM medium{};
        if (FAILED(data->GetData(&format, &medium))) continue;
        std::vector<std::wstring> targets =
            type == CF_HDROP ? DroppedFiles((HDROP)medium.hGlobal) : TargetsFromHandle(medium.hGlobal);
        ReleaseStgMedium(&medium);
        if (!targets.empty()) return targets;
    }
    return {};
}

struct EditorDropTarget : IDropTarget {
    bool accepts = false;

    DWORD Effect(DWORD allowed) const {
        if (!accepts || !g_editor || !IsWindowEnabled(g_editor)) return DROPEFFECT_NONE;
        if (allowed & DROPEFFECT_LINK) return DROPEFFECT_LINK;
        return allowed & DROPEFFECT_COPY;  // never "move": the original stays put
    }

    // A single static object, so reference counting does nothing.
    STDMETHODIMP_(ULONG) AddRef() override { return 1; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (id != IID_IUnknown && id != IID_IDropTarget) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = static_cast<IDropTarget*>(this);
        return S_OK;
    }

    STDMETHODIMP DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        accepts = false;
        for (CLIPFORMAT type : {(CLIPFORMAT)CF_HDROP, UrlFormat(), (CLIPFORMAT)CF_UNICODETEXT}) {
            FORMATETC format = Format(type);
            if (data->QueryGetData(&format) == S_OK) accepts = true;
        }
        *effect = Effect(*effect);
        return S_OK;
    }
    STDMETHODIMP DragOver(DWORD, POINTL, DWORD* effect) override {
        *effect = Effect(*effect);
        return S_OK;
    }
    STDMETHODIMP DragLeave() override { return S_OK; }
    STDMETHODIMP Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        *effect = Effect(*effect);
        if (*effect == DROPEFFECT_NONE) return S_OK;
        const auto targets = TargetsFromDrop(data);
        if (targets.empty()) {
            *effect = DROPEFFECT_NONE;
            MessageBeep(MB_ICONWARNING);
        }
        AddEditorLinks(targets);
        return S_OK;
    }
} g_dropTarget;

std::vector<std::wstring> PickLinks(HWND owner);

long long MakeMinutes(int year, int month, int day, int hour, int minute) {
    SYSTEMTIME st{};
    st.wYear = (WORD)year;
    st.wMonth = (WORD)month;
    st.wDay = (WORD)day;
    st.wHour = (WORD)hour;
    st.wMinute = (WORD)minute;
    return ToMinutes(st);
}

long long MinutesOf(const When& w) { return MakeMinutes(w.year, w.month, w.day, w.hour, w.minute); }

void SaveEditor() {
    EndRename(true);
    const std::wstring title = WindowText(GetDlgItem(g_editor, kIdTitle));
    if (title.find_first_not_of(L" \t") == std::wstring::npos) {
        g_ed.titleError = true;
        SetFocus(GetDlgItem(g_editor, kIdTitle));
        InvalidateRect(g_editor, nullptr, FALSE);
        return;
    }
    std::wstring desc = WindowText(DescBox());
    desc.erase(std::remove(desc.begin(), desc.end(), L'\r'), desc.end());

    const long long due = g_ed.due.set ? MinutesOf(g_ed.due) : 0;
    Task* t = g_editId ? FindTask(g_editId) : nullptr;
    if (!t) {
        AddTask(title);
        t = &g_tasks.back();
    }
    t->title = title;
    t->desc = desc;
    t->due = due;
    t->remindAt = g_ed.remindMode == 1 ? due : g_ed.remindMode == 2 ? MinutesOf(g_ed.custom) : 0;
    t->links = g_editLinks;
    const long long now = NowMinutes();
    std::wstring reminder;
    if (t->remindAt > now && !t->done) {
        const SYSTEMTIME at = FromMinutes(t->remindAt);
        reminder = L"Reminder set for " +
                   WhenPhrase((int)(t->remindAt / 1440 - now / 1440), at.wDay, at.wMonth, at.wYear,
                              FromMinutes(now).wYear, at.wHour, at.wMinute);
    }
    Notify(Note::Saved, g_ed.isNew ? L"Task added" : L"Changes saved", reminder);
    SaveTasks();
    DestroyWindow(g_editor);
    CheckReminders();  // a reminder set for this very minute
    StartFrames();
}

// Everything Save would store, to tell whether anything was changed.
std::wstring EditorContents() {
    std::wstring all = WindowText(GetDlgItem(g_editor, kIdTitle)) + L'\x1' + WindowText(DescBox());
    for (const auto& link : g_editLinks) all += L'\x1' + link;
    all += L'\x1' + std::to_wstring(g_ed.due.set ? MinutesOf(g_ed.due) : 0);
    all += L'\x1' + std::to_wstring(g_ed.remindMode);
    if (g_ed.remindMode == 2) all += L'\x1' + std::to_wstring(MinutesOf(g_ed.custom));
    return all;
}

// Cancel, the close button and Esc. Says so only if something is being lost.
void CancelEditor() {
    EndRename(true);
    if (EditorContents() != g_opened)
        Notify(Note::Discarded, g_ed.isNew ? L"Task discarded" : L"Changes discarded");
    DestroyWindow(g_editor);
}

// Dark colors for the text boxes, and rounded owner-drawn buttons.
LRESULT StyleControls(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, RGB(234, 237, 246));
        SetBkColor(dc, RGB(38, 42, 55));
        return (LRESULT)g_fieldBg;
    }
    if (msg != WM_DRAWITEM) return DefWindowProcW(hwnd, msg, wParam, lParam);
    auto* item = (DRAWITEMSTRUCT*)lParam;
    const bool disabled = (item->itemState & ODS_DISABLED) != 0;
    const bool primary = item->CtlID == IDOK && !disabled;
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const RECT& r = item->rcItem;
    FillRect(item->hDC, &r, g_editorBg);
    Graphics g(item->hDC);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const RectF box(0.5f, 0.5f, (float)(r.right - r.left) - 1, (float)(r.bottom - r.top) - 1);
    Fill(g, box, box.Height / 3, primary ? Accent(pressed ? 0.8f : 1.0f) : Rgb(48, 53, 70));
    if (item->itemState & ODS_FOCUS) Outline(g, box, box.Height / 3, Rgb(255, 255, 255, 0.5f));
    const Color ink = disabled ? Rgb(120, 126, 145) : Rgb(255, 255, 255);
    if (item->CtlID == kIdUp)  // U+E74A is an up arrow in Windows' icon font
        Text(g, L"\uE74A", box, ink, 15 * g_editorScale, false, true, false, false,
             L"Segoe MDL2 Assets");
    else
        Text(g, WindowText(item->hwndItem), box, ink, 14 * g_editorScale, false, true);
    return TRUE;
}

// The calendar and time boxes edit whichever tab is showing.
When& Cur() { return g_ed.reminderTab ? g_ed.custom : g_ed.due; }
bool CurSet() { return g_ed.reminderTab ? g_ed.remindMode == 2 : g_ed.due.set; }
void Activate() {
    if (g_ed.reminderTab) g_ed.remindMode = 2;
    else g_ed.due.set = true;
}

void SetDate(When& when, long long minutes) {
    const SYSTEMTIME st = FromMinutes(minutes);
    when.year = st.wYear;
    when.month = st.wMonth;
    when.day = st.wDay;
}
void SetTime(When& when, long long minutes) {
    const SYSTEMTIME st = FromMinutes(minutes);
    when.hour = st.wHour;
    when.minute = st.wMinute;
}
void ShowMonthOf(const When& when) {
    g_ed.viewYear = when.year;
    g_ed.viewMonth = when.month;
}

// ---- smooth scrolling of the description, with its own scrollbar

constexpr float kBarX = 686, kBarY = 218, kBarW = 6;  // as tall as the text
constexpr UINT_PTR kTimerScroll = 1;  // a timer of the editor window

struct DescScroll {
    int line = 1, content = 0, view = 0;  // pixels
    bool Needed() const { return content > view; }
    int Max() const { return std::max(0, content - view); }
    float Thumb() const { return std::max(18.0f, DescViewH() * view / content); }
    float Top() const { return kBarY + (DescViewH() - Thumb()) * std::min(1.0f, g_ed.offset / Max()); }
};

DescScroll ReadDescScroll() {
    DescScroll info;
    HWND box = DescBox();
    if (!box) return info;
    HDC dc = GetDC(box);
    HGDIOBJ old = SelectObject(dc, g_editorFont);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    SelectObject(dc, old);
    ReleaseDC(box, dc);
    info.line = std::max(1, (int)metrics.tmHeight);
    info.content = info.line * (int)SendMessageW(box, EM_GETLINECOUNT, 0, 0);
    info.view = Px((int)DescViewH());
    return info;
}

int DescLineHeight() { return ReadDescScroll().line; }

// Slides the box to the current offset and cuts it to the field.
void PlaceDesc() {
    HWND box = DescBox();
    const DescScroll info = ReadDescScroll();
    const int offset = (int)std::lround(g_ed.offset), width = Px(652);
    // Spare room below the text, so typing never scrolls the box by itself.
    const int height = std::min(32000, std::max(info.content, info.view) + 40 * info.line);
    SetWindowPos(box, nullptr, 0, -offset, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
    const RECT field{Px(21), Px(211), Px(699), Px((int)DescViewH() + 225)};
    RedrawWindow(g_editor, &field, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

// Call after the text changes: the height and the scroll range may differ.
void LayoutDesc() {
    HWND box = DescBox();
    if (!box) return;
    const float most = (float)ReadDescScroll().Max();
    g_ed.offset = std::min(g_ed.offset, most);
    g_ed.target = std::min(g_ed.target, most);
    PlaceDesc();
    const int first = (int)SendMessageW(box, EM_GETFIRSTVISIBLELINE, 0, 0);
    if (first) SendMessageW(box, EM_LINESCROLL, 0, -first);  // only the sliding scrolls
}

// Scrolls to a position, gliding there unless told or set not to animate.
void ScrollDescTo(float pixels, bool glide = true) {
    g_ed.target = std::max(0.0f, std::min(pixels, (float)ReadDescScroll().Max()));
    if (glide && g_cfg.animations) {
        if (g_ed.target != g_ed.offset && !g_ed.tick) {
            g_ed.tick = GetTickCount64();
            SetTimer(g_editor, kTimerScroll, 15, nullptr);
        }
    } else if (g_ed.target != g_ed.offset) {
        g_ed.offset = g_ed.target;
        PlaceDesc();
    }
}

void FollowCaret() {
    HWND box = DescBox();
    POINT caret;
    if (GetFocus() != box || !GetCaretPos(&caret)) return;
    const DescScroll info = ReadDescScroll();
    if (caret.y < g_ed.target) ScrollDescTo((float)caret.y);
    else if (caret.y + info.line > g_ed.target + info.view)
        ScrollDescTo((float)(caret.y + info.line - info.view));
}

void StepDescScroll() {
    const ULONGLONG now = GetTickCount64();
    const float dt = std::min(0.05f, (now - g_ed.tick) / 1000.0f);
    g_ed.tick = now;
    g_ed.offset += (g_ed.target - g_ed.offset) * (1 - std::exp(-dt * 18));
    if (std::fabs(g_ed.target - g_ed.offset) < 0.5f) g_ed.offset = g_ed.target;
    PlaceDesc();
    // A selection held past the edge keeps growing as the text slides.
    HWND box = DescBox();
    if (GetCapture() == box) {
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(box, &p);
        SendMessageW(box, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(p.x, p.y));
    }
    if (g_ed.offset == g_ed.target) {
        KillTimer(g_editor, kTimerScroll);
        g_ed.tick = 0;
    }
}

// Where the pointer is on the scrollbar, as a scroll position.
void DragDescScroll(float y, bool glide) {
    const DescScroll info = ReadDescScroll();
    if (!info.Needed()) return;
    const float room = DescViewH() - info.Thumb();
    if (room > 0) ScrollDescTo((y - g_ed.grab - kBarY) / room * info.Max(), glide);
}

void PaintDescScroll(Graphics& g) {
    const DescScroll info = ReadDescScroll();
    if (!info.Needed()) return;
    Fill(g, RectF(kBarX, kBarY, kBarW, DescViewH()), 3, Rgb(255, 255, 255, 0.07f));
    Fill(g, RectF(kBarX, info.Top(), kBarW, info.Thumb()), 3,
         g_ed.dragScroll ? Accent() : Rgb(255, 255, 255, 0.34f));
}

// ---- deadline and reminder: two buttons, each opening a pop-up

// What the two buttons say, and whether there is anything to clear.
bool DueSet() { return g_ed.due.set; }
bool ReminderSet() { return g_ed.remindMode == 2 || (g_ed.remindMode == 1 && g_ed.due.set); }

std::wstring DueSummary() { return DueSet() ? DueText(MinutesOf(g_ed.due)) : L"None"; }

std::wstring ReminderSummary() {
    if (!ReminderSet()) return g_ed.remindMode == 1 ? L"At deadline" : L"Off";
    const long long at = MinutesOf(g_ed.remindMode == 1 ? g_ed.due : g_ed.custom);
    return at <= NowMinutes() && g_ed.remindMode == 2 ? L"Time passed: alerts on save" : DueText(at);
}

void RepaintEditor() {
    if (!g_editor) return;  // a null window would repaint the whole desktop
    InvalidateRect(g_editor, nullptr, FALSE);
    if (g_bubble) InvalidateRect(g_bubble, nullptr, FALSE);
}

// The pop-up's outline: a rounded box with a pointer up to its button.
void BubblePath(GraphicsPath& path, float inset) {
    const float left = inset, top = 8 + inset, right = kBubbleW - inset, bottom = kBubbleH - inset;
    const float d = 32, tip = 112;
    path.AddArc(left, top, d, d, 180, 90);
    path.AddLine(tip - 9, top, tip, inset);
    path.AddLine(tip, inset, tip + 9, top);
    path.AddArc(right - d, top, d, d, 270, 90);
    path.AddArc(right - d, bottom - d, d, d, 0, 90);
    path.AddArc(left, bottom - d, d, d, 90, 90);
    path.CloseFigure();
}

// Cuts the window to the bubble, down to the given height (it unfolds).
void ShapeBubble(int height) {
    const int w = Px(kBubbleW), h = Px(kBubbleH), r = Px(32);
    HRGN shape = CreateRoundRectRgn(0, Px(8), w + 1, h + 1, r, r);
    POINT tail[3] = {{Px(102), Px(9)}, {Px(112), 0}, {Px(122), Px(9)}};
    HRGN point = CreatePolygonRgn(tail, 3, WINDING);
    CombineRgn(shape, shape, point, RGN_OR);
    DeleteObject(point);
    HRGN shown = CreateRectRgn(0, 0, w + 1, height);
    CombineRgn(shape, shape, shown, RGN_AND);
    DeleteObject(shown);
    SetWindowRgn(g_bubble, shape, TRUE);  // the window now owns the region
}

void ShowTime(HWND typing = nullptr);

void OpenBubble(bool reminder) {
    EndRename(true);
    g_ed.menu = -1;
    const bool wasOpen = g_ed.bubble;
    g_ed.bubble = true;
    g_ed.reminderTab = reminder;
    ShowMonthOf(reminder && g_ed.remindMode != 2 && g_ed.due.set ? g_ed.due
                : reminder ? g_ed.custom : g_ed.due);
    g_ed.opening = g_cfg.animations && !wasOpen ? GetTickCount64() : 0;
    ShapeBubble(g_ed.opening ? Px(30) : Px(kBubbleH) + 1);
    SetWindowPos(g_bubble, HWND_TOP, Px(reminder ? 256 : 20), Px(kBubbleTop), 0, 0,
                 SWP_NOSIZE | SWP_SHOWWINDOW);
    if (g_ed.opening) SetTimer(g_bubble, 1, 15, nullptr);
    SetFocus(g_bubble);
    ShowTime();
    RepaintEditor();
}

void CloseBubble() {
    if (!g_ed.bubble) return;
    g_ed.bubble = false;
    const HWND focus = GetFocus();
    if (focus == g_bubble || IsChild(g_bubble, focus)) SetFocus(g_editor);
    KillTimer(g_bubble, 1);
    ShowWindow(g_bubble, SW_HIDE);
    InvalidateRect(g_editor, nullptr, FALSE);
}

// The description grows while there are no links.
void LayoutLinks() {
    HWND host = GetDlgItem(g_editor, kIdDescHost);
    SetWindowPos(host, nullptr, 0, 0, Px(652), Px((int)DescViewH()),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    LayoutDesc();
    InvalidateRect(g_editor, nullptr, FALSE);
}

// ---- painting

bool Hot(Action a, int arg) { return g_ed.hover == a && g_ed.hoverArg == arg; }

void PaintButton(Graphics& g, std::vector<Spot>& spots, RectF r, const std::wstring& label, Action a,
                 int arg, bool primary, float size = 13) {
    Fill(g, r, 9, primary ? Accent(Hot(a, arg) ? 0.85f : 1.0f)
                          : Rgb(255, 255, 255, Hot(a, arg) ? 0.14f : 0.07f));
    Text(g, label, r, Rgb(236, 239, 247), size, primary, true);
    spots.push_back({r, a, arg});
}

// A flag for the deadline, a bell for the reminder.
void PaintKindIcon(Graphics& g, bool reminder, float x, float y, Color color) {
    Gdiplus::Pen pen(color, 1.7f);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    GraphicsPath path;
    if (reminder) {
        path.AddArc(x + 4, y + 2, 10.0f, 10.0f, 180, 180);
        path.AddLine(x + 14, y + 7, x + 15.5f, y + 13);
        path.AddLine(x + 15.5f, y + 13, x + 2.5f, y + 13);
        path.AddLine(x + 2.5f, y + 13, x + 4, y + 7);
        g.DrawPath(&pen, &path);
        g.DrawArc(&pen, x + 7, y + 13, 4.0f, 3.5f, 0, 180);
    } else {
        g.DrawLine(&pen, x + 4, y + 16, x + 4, y + 2);
        path.AddLine(x + 4, y + 3, x + 15, y + 3);
        path.AddLine(x + 15, y + 3, x + 12.5f, y + 6.5f);
        path.AddLine(x + 12.5f, y + 6.5f, x + 15, y + 10);
        path.AddLine(x + 15, y + 10, x + 4, y + 10);
        g.DrawPath(&pen, &path);
    }
}

// A stack of sheets with a cross, about 18 pixels square: "clear them all".
void PaintClearIcon(Graphics& g, float x, float y, Color color) {
    Gdiplus::Pen pen(color, 1.5f);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    const PointF top[] = {PointF(x + 7.5f, y + 2), PointF(x + 13, y + 4.7f), PointF(x + 7.5f, y + 7.4f),
                          PointF(x + 2, y + 4.7f)};
    g.DrawPolygon(&pen, top, 4);
    const PointF middle[] = {PointF(x + 2, y + 8.2f), PointF(x + 7.5f, y + 10.9f),
                             PointF(x + 9.5f, y + 9.9f)};
    g.DrawLines(&pen, middle, 3);
    const PointF bottom[] = {PointF(x + 2, y + 11.6f), PointF(x + 7.5f, y + 14.3f),
                             PointF(x + 9, y + 13.6f)};
    g.DrawLines(&pen, bottom, 3);
    g.DrawLine(&pen, x + 11.5f, y + 11.5f, x + 16, y + 16);
    g.DrawLine(&pen, x + 16, y + 11.5f, x + 11.5f, y + 16);
}

void PaintEditor(Graphics& g) {
    const Color text = Rgb(236, 239, 247), muted = Rgb(140, 148, 174), field = Rgb(38, 42, 55);
    g_spots.clear();
    auto spot = [](RectF r, Action a, int arg = 0) { g_spots.push_back({r, a, arg}); };
    auto button = [&](RectF r, const std::wstring& label, Action a, int arg, bool primary, float size = 13) {
        PaintButton(g, g_spots, r, label, a, arg, primary, size);
    };
    auto frame = [&](RectF r, int id) {
        Fill(g, r, 10, field);
        const bool focused = GetFocus() == (id == kIdDesc ? DescBox() : GetDlgItem(g_editor, id));
        const bool error = id == kIdTitle && g_ed.titleError;
        Outline(g, r, 10, error ? Rgb(255, 105, 118) : focused ? Accent() : Rgb(255, 255, 255, 0.09f),
                focused || error ? 1.5f : 1.0f);
    };
    auto label = [&](const wchar_t* s, float x, float y, float w) {
        Text(g, s, RectF(x, y, w, 18), muted, 12, true);
    };

    // Header.
    Gdiplus::SolidBrush dot(Accent());
    g.FillEllipse(&dot, 22.0f, 21.0f, 10.0f, 10.0f);
    Text(g, g_ed.isNew ? L"New task" : L"Edit task", RectF(40, 10, 400, 32), text, 18, true);
    button(RectF(kEditorW - 44.0f, 12, 28, 28), L"\u00D7", aClose, 0, false, 18);

    label(L"TITLE", 20, 56, 100);
    if (g_ed.titleError)
        Text(g, L"Give the task a title", RectF(520, 56, 180, 18), Rgb(255, 118, 128), 12);
    frame(RectF(20, 78, 680, 36), kIdTitle);

    // The deadline and reminder buttons.
    for (int i = 0; i < 2; ++i) {
        const bool reminder = i == 1, set = reminder ? ReminderSet() : DueSet();
        const bool open = g_ed.bubble && g_ed.reminderTab == reminder;
        const RectF r(20 + i * 236.0f, 126, 224, 50);
        Fill(g, r, 12, set || open ? Accent(Hot(aTab, i) ? 0.24f : 0.16f)
                                   : Rgb(255, 255, 255, Hot(aTab, i) ? 0.11f : 0.06f));
        Outline(g, r, 12, open ? Accent() : set ? Accent(0.5f) : Rgb(255, 255, 255, 0.10f),
                open ? 2.0f : 1.0f);
        PaintKindIcon(g, reminder, r.X + 13, r.Y + 16, set || open ? Accent() : muted);
        Text(g, reminder ? L"REMINDER" : L"DEADLINE", RectF(r.X + 40, r.Y + 7, 150, 16),
             set || open ? Accent() : muted, 11, true);
        Text(g, reminder ? ReminderSummary() : DueSummary(), RectF(r.X + 40, r.Y + 24, 156, 20),
             set ? text : muted, 13);
        spot(r, aTab, i);
        if (set) {
            const RectF clear(r.X + r.Width - 30, r.Y + 13, 24, 24);
            if (Hot(aClear, i)) Fill(g, clear, 7, Rgb(255, 255, 255, 0.14f));
            Text(g, L"\u00D7", clear, Rgb(174, 180, 202), 15, false, true);
            spot(clear, aClear, i);
        }
    }

    label(L"DESCRIPTION", 20, 188, 200);
    frame(RectF(20, 210, 680, DescViewH() + 16), kIdDesc);
    PaintDescScroll(g);

    // Links.
    if (g_editLinks.empty()) {
        const RectF add(20, 516, 680, 34);
        Gdiplus::Pen dashed(Accent(0.45f), 1.0f);
        dashed.SetDashStyle(Gdiplus::DashStyleDash);
        GraphicsPath path;
        RoundedPath(path, add, 10);
        if (Hot(aAddFile, 0)) Fill(g, add, 10, Accent(0.10f));
        g.DrawPath(&dashed, &path);
        Text(g, L"+ Add link: file, folder or app (websites: paste or drop)", add, Accent(), 13, false, true);
        spot(add, aAddFile);
        button(RectF(632, 520, 62, 26), L"Paste", aPaste, 0, false, 12);
    } else {
        label(L"LINKS", 20, 436, 60);
        const RectF wipe(428, 430, 28, 28);  // red under the pointer
        const bool warn = Hot(aClearLinks, 0);
        Fill(g, wipe, 9, warn ? Rgb(255, 90, 105, 0.3f) : Rgb(255, 255, 255, 0.07f));
        PaintClearIcon(g, wipe.X + 5, wipe.Y + 5, warn ? Rgb(255, 170, 176) : Rgb(174, 180, 202));
        spot(wipe, aClearLinks);
        button(RectF(464, 430, 80, 28), L"Paste", aPaste, 0, false);
        button(RectF(552, 430, 148, 28), L"+ File or folder", aAddFile, 0, false);
        const RectF list(20, 464, 680, 86);
        Fill(g, list, 10, Rgb(29, 32, 43));
        Outline(g, list, 10, Rgb(255, 255, 255, 0.09f));
        for (int row = 0; row < kLinkRows; ++row) {
            const int i = g_ed.scroll + row;
            if (i >= (int)g_editLinks.size()) break;
            const RectF r(24, kListY + row * kRowStep, 668, 26);
            if (i == g_ed.selected) Fill(g, r, 7, Accent(0.22f));
            else if (Hot(aRow, i) || Hot(aName, i) || Hot(aRemove, i))
                Fill(g, r, 7, Rgb(255, 255, 255, 0.06f));
            spot(r, aRow, i);
            Text(g, L"\u2197", RectF(r.X + 4, r.Y, 20, 26), Accent(), 14, true, true);
            if (i == g_ed.renaming)
                Outline(g, RectF(48, r.Y + 1, 194, 24), 6, Accent(), 1.5f);
            else
                Text(g, LinkLabel(g_editLinks[i]), RectF(r.X + 28, r.Y, 186, 26), text, 13);
            spot(RectF(48, r.Y, 194, 26), aName, i);
            Text(g, LinkTarget(g_editLinks[i]), RectF(254, r.Y, 400, 26), muted, 11);
            const RectF remove(r.X + r.Width - 28, r.Y + 1, 24, 24);
            if (Hot(aRemove, i)) Fill(g, remove, 7, Rgb(255, 90, 105, 0.3f));
            Text(g, L"\u00D7", remove, Rgb(255, 170, 176), 15, false, true);
            spot(remove, aRemove, i);
        }
        if ((int)g_editLinks.size() > kLinkRows) {
            const float thumb = std::max(12.0f, 80.0f * kLinkRows / g_editLinks.size());
            const float pos = (80 - thumb) * g_ed.scroll / (g_editLinks.size() - kLinkRows);
            Fill(g, RectF(694, 467 + pos, 4, thumb), 2, Rgb(255, 255, 255, 0.25f));
        }
        Text(g, L"Double-click a link\u2019s name to rename it, or right-click for more.",
             RectF(20, 562, 460, 34), muted, 12);
    }

    button(RectF(496, 562, 96, 34), L"Cancel", aCancel, 0, false, 14);
    button(RectF(604, 562, 96, 34), L"Save", aSave, 0, true, 14);

    // A link's right-click menu, over everything else.
    if (g_ed.menu >= 0) {
        const RectF box(g_ed.menuX, g_ed.menuY, 168, 122);
        Fill(g, box, 10, Rgb(31, 34, 49));
        Outline(g, box, 10, Accent(0.6f));
        spot(box, aNone);  // clicks between items do nothing
        const wchar_t* items[] = {L"Rename", L"Open", L"Use default name", L"Remove"};
        for (int i = 0; i < 4; ++i) {
            const RectF item(box.X + 5, box.Y + 5 + i * 28.0f, box.Width - 10, 28);
            if (Hot(aMenu, i)) Fill(g, item, 7, Accent(0.85f));
            Text(g, items[i], RectF(item.X + 9, item.Y, item.Width - 9, 28),
                 i == 3 && !Hot(aMenu, i) ? Rgb(255, 154, 140) : text, 13);
            spot(item, aMenu, i);
        }
    }
}

void PaintBubble(Graphics& g) {
    static const wchar_t* months[] = {L"January", L"February", L"March",     L"April",   L"May",      L"June",
                                      L"July",    L"August",   L"September", L"October", L"November", L"December"};
    static const wchar_t* weekdays[] = {L"Mo", L"Tu", L"We", L"Th", L"Fr", L"Sa", L"Su"};
    const Color text = Rgb(236, 239, 247), muted = Rgb(140, 148, 174), field = Rgb(38, 42, 55);
    g_bubbleSpots.clear();
    auto button = [&](RectF r, const std::wstring& label, Action a, int arg, bool primary, float size = 12) {
        PaintButton(g, g_bubbleSpots, r, label, a, arg, primary, size);
    };

    GraphicsPath outline;
    BubblePath(outline, 1.0f);
    Gdiplus::Pen edge(Accent(), 1.6f);
    g.DrawPath(&edge, &outline);

    Text(g, g_ed.reminderTab ? L"REMIND ME ON" : L"DUE ON", RectF(14, 18, 200, 16), Accent(), 12, true);
    if (g_ed.reminderTab) {
        const wchar_t* modes[] = {L"Off", L"At deadline", L"Custom"};
        for (int i = 0; i < 3; ++i)
            button(RectF(14 + i * 82.7f, 42, 78, 28), modes[i], aRemind, i, g_ed.remindMode == i);
    } else {
        const wchar_t* quick[] = {L"Today", L"Tmrw", L"+1 week", L"None"};
        for (int i = 0; i < 4; ++i)
            button(RectF(14 + i * 62.0f, 42, 58, 28), quick[i], aQuick, i, i == 3 && !g_ed.due.set);
    }

    button(RectF(14, 78, 28, 28), L"\u2039", aPrevMonth, 0, false, 18);
    button(RectF(230, 78, 28, 28), L"\u203A", aNextMonth, 0, false, 18);
    Text(g, std::wstring(months[g_ed.viewMonth - 1]) + L" " + std::to_wstring(g_ed.viewYear),
         RectF(42, 78, 188, 28), text, 13, true, true);
    for (int i = 0; i < 7; ++i)
        Text(g, weekdays[i], RectF(14 + i * 35.0f, 110, 34, 16), muted, 11, false, true);

    // The date being set is filled in; the other one is marked D or R.
    const When& cur = Cur();
    const When* other = g_ed.reminderTab ? (g_ed.due.set ? &g_ed.due : nullptr)
                                         : (g_ed.remindMode == 2 ? &g_ed.custom : nullptr);
    auto is = [](const When& w, int day) {
        return w.year == g_ed.viewYear && w.month == g_ed.viewMonth && w.day == day;
    };
    const long long first = MakeMinutes(g_ed.viewYear, g_ed.viewMonth, 1, 0, 0) / 1440;
    const long long next = MakeMinutes(g_ed.viewMonth == 12 ? g_ed.viewYear + 1 : g_ed.viewYear,
                                       g_ed.viewMonth % 12 + 1, 1, 0, 0) / 1440;
    const long long today = NowMinutes() / 1440;
    const int offset = (int)(first % 7);  // 1 January 1601 was a Monday
    for (int d = 1; d <= (int)(next - first); ++d) {
        const int cell = offset + d - 1;
        const int column = cell % 7, line = cell / 7;  // whole numbers on purpose
        const RectF r(15 + column * 35.0f, 128 + line * 26.0f, 32, 25);
        const bool chosen = CurSet() && is(cur, d);
        if (chosen) Fill(g, r, 8, Accent());
        else if (Hot(aDay, d)) Fill(g, r, 8, Rgb(255, 255, 255, 0.10f));
        if (first + d - 1 == today) Outline(g, r, 8, Accent(0.9f));
        Text(g, std::to_wstring(d), r, chosen ? Rgb(255, 255, 255) : first + d - 1 < today ? muted : text,
             12, chosen, true);
        if (other && is(*other, d)) {
            Gdiplus::SolidBrush mark(chosen ? Rgb(255, 255, 255) : Accent());
            g.FillEllipse(&mark, r.X + 23, r.Y + 2, 4.0f, 4.0f);
            Text(g, g_ed.reminderTab ? L"D" : L"R", RectF(r.X + 22, r.Y + 8, 10, 12),
                 chosen ? Rgb(255, 255, 255) : Accent(), 8, true, true);
        }
        g_bubbleSpots.push_back({r, aDay, d});
    }

    Text(g, L"TIME", RectF(14, 292, 44, 32), muted, 12, true);
    auto stepper = [&](float x, int id, Action down, Action up) {
        Fill(g, RectF(x, 292, 90, 32), 9, field);
        if (GetFocus() == TimeBox(id)) Outline(g, RectF(x, 292, 90, 32), 9, Accent(), 1.5f);
        button(RectF(x + 3, 295, 26, 26), L"\u2212", down, 0, false, 15);
        button(RectF(x + 61, 295, 26, 26), L"+", up, 0, false, 15);
    };
    stepper(60, kIdHour, aHourDown, aHourUp);
    Text(g, L":", RectF(150, 292, 14, 32), muted, 16, true, true);
    stepper(164, kIdMinute, aMinuteDown, aMinuteUp);

    if (other)
        Text(g, g_ed.reminderTab ? L"\u2022 D  deadline day" : L"\u2022 R  reminder day",
             RectF(14, 332, 160, 30), muted, 11);
    button(RectF(182, 332, 76, 30), L"Done", aDone, 0, true, 13);
}

// Paints a window off screen with GDI+, then copies it over.
void PaintBuffered(HWND hwnd, HBRUSH background, void (*paint)(Graphics&)) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client{};
    GetClientRect(hwnd, &client);
    HDC memory = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
    HGDIOBJ old = SelectObject(memory, bitmap);
    FillRect(memory, &client, background);
    {
        Graphics g(memory);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        g.ScaleTransform(g_editorScale, g_editorScale);
        paint(g);
    }
    BitBlt(dc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);
    SelectObject(memory, old);
    DeleteObject(bitmap);
    DeleteDC(memory);
    EndPaint(hwnd, &ps);
}

const Spot* SpotAt(const std::vector<Spot>& spots, LPARAM lParam) {
    const PointF p(GET_X_LPARAM(lParam) / g_editorScale, GET_Y_LPARAM(lParam) / g_editorScale);
    for (auto it = spots.rbegin(); it != spots.rend(); ++it)
        if (it->rect.Contains(p)) return &*it;
    return nullptr;
}

// Writes the time into its two boxes, leaving alone the one being typed in.
void ShowTime(HWND typing) {
    g_fillingTime = true;
    for (int id : {kIdHour, kIdMinute}) {
        HWND box = TimeBox(id);
        if (box == typing) continue;
        wchar_t two[8];
        wsprintfW(two, L"%02d", id == kIdHour ? Cur().hour : Cur().minute);
        SetWindowTextW(box, two);
        InvalidateRect(box, nullptr, TRUE);  // its color depends on the deadline
    }
    g_fillingTime = false;
}

// Applies a typed hour or minute. Too large a number becomes the largest one.
void ReadTime(int id) {
    HWND box = TimeBox(id);
    const std::wstring typed = WindowText(box);
    if (g_fillingTime || typed.empty()) return;
    const int value = std::max(0, (int)wcstol(typed.c_str(), nullptr, 10));
    if (id == kIdHour) Cur().hour = std::min(value, 23);
    else Cur().minute = std::min(value, 59);
    Activate();
    ShowTime(box);
}

// Changing the time turns the deadline or custom reminder on.
void ChangeTime(int hours, int minutes) {
    Activate();
    Cur().hour = (Cur().hour + hours + 24) % 24;
    Cur().minute = (Cur().minute + minutes + 60) % 60;
}

void ChangeMonth(int step) {
    g_ed.viewMonth += step;
    if (g_ed.viewMonth < 1) { g_ed.viewMonth = 12; --g_ed.viewYear; }
    if (g_ed.viewMonth > 12) { g_ed.viewMonth = 1; ++g_ed.viewYear; }
}

void EditorClick(HWND hwnd, Action action, int arg) {
    switch (action) {
    case aClose:
    case aCancel:
        CancelEditor();
        return;
    case aSave:
        SaveEditor();
        return;
    case aAddFile: {
        const auto picked = PickLinks(hwnd);
        if (g_editor == hwnd) AddEditorLinks(picked);
        break;
    }
    case aPaste:
        PasteLinks();
        break;
    case aRow:
    case aName:
        RefreshLinkList(arg);
        break;
    case aRemove:
        RemoveLink(arg);
        break;
    case aClearLinks:  // nothing is lost until Save
        EndRename(true);
        g_editLinks.clear();
        RefreshLinkList();
        break;
    case aMenu: {
        const int link = g_ed.menu;
        g_ed.menu = -1;
        if (link < 0 || link >= (int)g_editLinks.size()) break;
        if (arg == 0) BeginRename(link);
        if (arg == 1) OpenLink(g_editLinks[link]);
        if (arg == 2) g_editLinks[link] = LinkTarget(g_editLinks[link]);
        if (arg == 3) RemoveLink(link);
        break;
    }
    case aTab:  // a second click on the same button closes the pop-up
        if (g_ed.bubble && g_ed.reminderTab == (arg == 1)) CloseBubble();
        else OpenBubble(arg == 1);
        break;
    case aClear:
        CloseBubble();
        if (arg == 0) g_ed.due.set = false;
        else g_ed.remindMode = 0;
        break;
    case aDone:
        CloseBubble();
        break;
    case aPrevMonth:
        ChangeMonth(-1);
        break;
    case aNextMonth:
        ChangeMonth(1);
        break;
    case aDay:
        Activate();
        Cur().year = g_ed.viewYear;
        Cur().month = g_ed.viewMonth;
        Cur().day = arg;
        break;
    case aQuick:
        if (arg == 3) {
            g_ed.due.set = false;
        } else {
            g_ed.due.set = true;
            SetDate(g_ed.due, NowMinutes() + (arg == 0 ? 0 : arg == 1 ? 1440 : 7 * 1440));
            ShowMonthOf(g_ed.due);
        }
        break;
    case aRemind:
        g_ed.remindMode = arg;
        break;
    case aHourDown:
        ChangeTime(-1, 0);
        break;
    case aHourUp:
        ChangeTime(1, 0);
        break;
    case aMinuteDown:  // to the previous multiple of five
        ChangeTime(0, -((Cur().minute + 4) % 5 + 1));
        break;
    case aMinuteUp:
        ChangeTime(0, 5 - Cur().minute % 5);
        break;
    default:
        return;
    }
    if (g_editor) {
        ShowTime();
        RepaintEditor();
    }
}

// Hover highlight and press-then-release clicking, shared by both windows.
bool SpotMouse(HWND hwnd, UINT msg, LPARAM lParam, const std::vector<Spot>& spots) {
    switch (msg) {
    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE: {
        const Spot* hit = msg == WM_MOUSEMOVE ? SpotAt(spots, lParam) : nullptr;
        const Action action = hit ? hit->action : aNone;
        const int arg = hit ? hit->arg : 0;
        if (action != g_ed.hover || arg != g_ed.hoverArg) {
            g_ed.hover = action;
            g_ed.hoverArg = arg;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (msg == WM_MOUSEMOVE) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
        }
        return true;
    }
    case WM_LBUTTONUP: {
        const Spot* hit = SpotAt(spots, lParam);
        const Action down = g_ed.down;
        g_ed.down = aNone;
        if (hit && hit->action == down && hit->arg == g_ed.downArg)
            EditorClick(g_editor, down, g_ed.downArg);
        return true;
    }
    }
    return false;
}

void PressSpot(const std::vector<Spot>& spots, LPARAM lParam) {
    const Spot* hit = SpotAt(spots, lParam);
    g_ed.down = hit ? hit->action : aNone;
    g_ed.downArg = hit ? hit->arg : 0;
}

LRESULT CALLBACK BubbleProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT: {
        HBRUSH fill = CreateSolidBrush(RGB(31, 34, 49));
        PaintBuffered(hwnd, fill, PaintBubble);
        DeleteObject(fill);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER: {  // unfolding
        const float t = std::min(1.0f, (GetTickCount64() - g_ed.opening) / 140.0f);
        const float eased = 1 - (1 - t) * (1 - t);
        ShapeBubble(Px(30) + (int)((Px(kBubbleH) + 1 - Px(30)) * eased));
        if (t >= 1) KillTimer(hwnd, 1);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        SetFocus(hwnd);
        PressSpot(g_bubbleSpots, lParam);
        return 0;
    case WM_MOUSEWHEEL: {
        const int step = GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? 1 : -1;
        POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &p);
        const float x = p.x / g_editorScale, y = p.y / g_editorScale;
        if (y >= 292 && y < 324) {
            if (x < 156) ChangeTime(step, 0);
            else ChangeTime(0, step);
        } else if (y >= 78 && y < 290) {
            ChangeMonth(-step);
        }
        ShowTime();
        RepaintEditor();
        return 0;
    }
    case WM_SETCURSOR:
        if ((HWND)wParam == hwnd) {
            SetCursor(LoadCursorW(nullptr, g_ed.hover != aNone ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_COMMAND:  // from the time boxes
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        return SendMessageW(GetParent(hwnd), msg, wParam, lParam);
    case WM_DESTROY:
        g_bubble = nullptr;
        return 0;
    }
    if (SpotMouse(hwnd, msg, lParam, g_bubbleSpots)) return 0;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK EditorProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT:
        PaintBuffered(hwnd, g_editorBg, [](Graphics& g) {
            PaintEditor(g);
            Outline(g, RectF(0.5f, 0.5f, kEditorW - 1.0f, kEditorH - 1.0f), 9, Rgb(255, 255, 255, 0.12f));
        });
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wParam == kTimerScroll) StepDescScroll();
        return 0;
    case WM_NCHITTEST: {  // drag the window by its header
        POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &p);
        const bool header = p.y < 50 * g_editorScale && p.x < (kEditorW - 52) * g_editorScale;
        return header ? HTCAPTION : HTCLIENT;
    }
    case WM_MOUSEMOVE:
        if (g_ed.dragScroll) {
            DragDescScroll(GET_Y_LPARAM(lParam) / g_editorScale, false);
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if ((HWND)wParam == hwnd && LOWORD(lParam) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, g_ed.hover != aNone ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        const float x = GET_X_LPARAM(lParam) / g_editorScale, y = GET_Y_LPARAM(lParam) / g_editorScale;
        const Spot* hit = SpotAt(g_spots, lParam);
        // A press outside the menu or pop-up closes it.
        if (g_ed.menu >= 0 && !(hit && (hit->action == aMenu || hit->action == aNone))) {
            g_ed.menu = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (g_ed.bubble && !(hit && hit->action == aTab)) CloseBubble();
        const DescScroll bar = ReadDescScroll();
        if (bar.Needed() && x >= 682 && x < 698 && y >= kBarY && y < kBarY + DescViewH()) {
            // On the thumb: drag it. Elsewhere: jump there, then drag.
            const bool onThumb = y >= bar.Top() && y < bar.Top() + bar.Thumb();
            g_ed.grab = onThumb ? y - bar.Top() : bar.Thumb() / 2;
            g_ed.dragScroll = true;
            SetCapture(hwnd);
            DragDescScroll(y, !onThumb);  // a click on the track glides
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        SetFocus(hwnd);  // also finishes a rename
        PressSpot(g_spots, lParam);
        if (msg == WM_LBUTTONDBLCLK && g_ed.down == aName) {
            g_ed.down = aNone;
            BeginRename(g_ed.downArg);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        const Spot* hit = SpotAt(g_spots, lParam);
        CloseBubble();
        SetFocus(hwnd);
        g_ed.menu = -1;
        if (hit && (hit->action == aRow || hit->action == aName || hit->action == aRemove)) {
            g_ed.menu = g_ed.selected = hit->arg;
            g_ed.menuX = std::min(GET_X_LPARAM(lParam) / g_editorScale, kEditorW - 188.0f);
            g_ed.menuY = std::min(GET_Y_LPARAM(lParam) / g_editorScale, kEditorH - 130.0f);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_ed.dragScroll) {
            g_ed.dragScroll = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_ed.dragScroll) {
            ReleaseCapture();
            return 0;
        }
        break;
    case WM_MOUSEWHEEL: {
        const int step = GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? 1 : -1;
        POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &p);
        const float x = p.x / g_editorScale, y = p.y / g_editorScale;
        if (g_ed.bubble) return 0;  // the pop-up handles its own wheel
        if (x >= 20 && x < 700 && y >= 210 && y < 226 + DescViewH()) {  // the description
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            const float notches = GET_WHEEL_DELTA_WPARAM(wParam) / (float)WHEEL_DELTA;
            ScrollDescTo(g_ed.target - notches * std::min(lines, 20u) * ReadDescScroll().line);
        } else if (x >= 20 && x < 700 && y >= 464 && y < 550 && !g_editLinks.empty()) {
            EndRename(true);
            g_ed.menu = -1;
            g_ed.scroll = std::max(0, std::min(g_ed.scroll - step, (int)g_editLinks.size() - kLinkRows));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:  // reached when no text box has the focus
        if (wParam == VK_DELETE && SelectedLink() >= 0) EditorClick(hwnd, aRemove, SelectedLink());
        if (wParam == VK_F2 && SelectedLink() >= 0) BeginRename(SelectedLink());
        return 0;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK) {  // Enter finishes the innermost thing
            if (g_ed.renaming >= 0) EndRename(true);
            else if (g_ed.bubble) CloseBubble();
            else SaveEditor();
        } else if (LOWORD(wParam) == IDCANCEL) {  // so does Esc
            if (g_ed.renaming >= 0) EndRename(false);
            else if (g_ed.bubble) CloseBubble();
            else if (g_ed.menu >= 0) g_ed.menu = -1, InvalidateRect(hwnd, nullptr, FALSE);
            else CancelEditor();
        } else if (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS) {
            if (LOWORD(wParam) == kIdHour || LOWORD(wParam) == kIdMinute) {
                if (HIWORD(wParam) == EN_KILLFOCUS) ShowTime();  // tidy up, e.g. "7" to "07"
                else PostMessageW((HWND)lParam, EM_SETSEL, 0, -1);  // typing replaces it
            } else if (HIWORD(wParam) == EN_SETFOCUS) {  // moved to another field
                g_ed.menu = -1;
                CloseBubble();
            } else if (LOWORD(wParam) == kIdLinkName) {
                EndRename(true);
            }
            RepaintEditor();
        } else if ((LOWORD(wParam) == kIdHour || LOWORD(wParam) == kIdMinute) &&
                   HIWORD(wParam) == EN_CHANGE) {
            ReadTime(LOWORD(wParam));
            RepaintEditor();
        } else if (LOWORD(wParam) == kIdDesc && HIWORD(wParam) == EN_CHANGE) {
            LayoutDesc();  // the scrollbar may appear or go
        } else if (LOWORD(wParam) == kIdTitle && HIWORD(wParam) == EN_CHANGE && g_ed.titleError) {
            g_ed.titleError = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        const LRESULT brush = StyleControls(hwnd, msg, wParam, lParam);
        const int id = GetDlgCtrlID((HWND)lParam);
        if (!CurSet() && (id == kIdHour || id == kIdMinute))
            SetTextColor((HDC)wParam, RGB(140, 148, 174));  // greyed until a time is set
        return brush;
    }
    case WM_CLOSE:
        CancelEditor();
        return 0;
    case WM_DESTROY:
        RevokeDragDrop(hwnd);
        g_editor = nullptr;
        if (g_hwnd) PostMessageW(g_hwnd, kMsgEditorClosed, 0, 0);
        StartFrames();
        return 0;
    }
    if (SpotMouse(hwnd, msg, lParam, g_spots)) return 0;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------- File browser

// A small browser of our own, so that the clicks behave predictably:
// click selects, "Link" links the selection (files or folders), and
// double-click opens a folder.
// [paths-begin]
std::wstring WithSlash(std::wstring folder) {
    if (!folder.empty() && folder.back() != L'\\') folder += L'\\';
    return folder;
}

// "" stands for This PC, the list of drives.
std::wstring ParentFolder(std::wstring folder) {
    if (!folder.empty() && folder.back() == L'\\') folder.pop_back();
    const size_t slash = folder.find_last_of(L'\\');
    if (slash == std::wstring::npos) return L"";
    if (folder.compare(0, 2, L"\\\\") == 0 && folder.find(L'\\', 2) == slash) return L"";  // share
    return folder.substr(0, slash + 1);
}
// [paths-end]

struct Entry {
    std::wstring name, path;
    bool folder;
};

struct Browser {
    HWND window = nullptr, owner = nullptr;
    std::wstring folder, next;
    std::vector<Entry> entries;
    std::vector<std::wstring> picked;
};
Browser* g_browser;
std::wstring g_lastFolder;

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path))) result = WithSlash(path);
    CoTaskMemFree(path);
    return result;
}

int IconIndex(const Entry& e) {
    const size_t dot = e.name.find_last_of(L'.');
    const std::wstring ext = dot == std::wstring::npos ? L"" : e.name.substr(dot);
    // Programs, shortcuts and drives have their own icons; for everything else
    // the type is enough, which avoids opening each file.
    const bool own = lstrcmpiW(ext.c_str(), L".exe") == 0 || lstrcmpiW(ext.c_str(), L".lnk") == 0 ||
                     e.path.size() <= 3;
    SHFILEINFOW info{};
    SHGetFileInfoW(e.path.c_str(), e.folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &info,
                   sizeof(info),
                   SHGFI_SYSICONINDEX | SHGFI_SMALLICON | (own ? 0 : SHGFI_USEFILEATTRIBUTES));
    return info.iIcon;
}

bool ListFolder(const std::wstring& folder, std::vector<Entry>& out) {
    if (folder.empty()) {
        const DWORD drives = GetLogicalDrives();
        for (int i = 0; i < 26; ++i) {
            if (!(drives & (1u << i))) continue;
            const std::wstring root = std::wstring(1, (wchar_t)(L'A' + i)) + L":\\";
            out.push_back({root, root, true});
        }
        return true;
    }
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileExW((folder + L"*").c_str(), FindExInfoBasic, &data,
                                   FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L".." ||
            (data.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
            continue;
        out.push_back({name, folder + name, (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
    } while (FindNextFileW(find, &data));
    FindClose(find);
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        if (a.folder != b.folder) return a.folder;
        return lstrcmpiW(a.name.c_str(), b.name.c_str()) < 0;
    });
    return true;
}

void Navigate(const std::wstring& folder) {
    Browser& b = *g_browser;
    std::vector<Entry> entries;
    HCURSOR previous = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    const bool ok = ListFolder(folder, entries);
    SetCursor(previous);
    if (!ok) {
        MessageBoxW(b.window, L"That folder can't be opened.", L"To-Do", MB_OK | MB_ICONINFORMATION);
        return;
    }
    b.folder = g_lastFolder = folder;
    b.entries = std::move(entries);
    SetDlgItemTextW(b.window, kIdPath, folder.empty() ? L"This PC" : folder.c_str());

    HWND list = GetDlgItem(b.window, kIdFiles);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    for (size_t i = 0; i < b.entries.size(); ++i) {
        LVITEMW item{};
        item.mask = LVIF_TEXT | LVIF_IMAGE;
        item.iItem = (int)i;
        item.pszText = const_cast<wchar_t*>(b.entries[i].name.c_str());
        item.iImage = IconIndex(b.entries[i]);
        SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&item);
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
    EnableWindow(GetDlgItem(b.window, IDOK), FALSE);  // nothing selected yet
    SetFocus(list);
}

void CloseBrowser() {
    EnableWindow(g_browser->owner, TRUE);  // before destroying, so focus returns to it
    DestroyWindow(g_browser->window);
}

void LinkSelection() {
    Browser& b = *g_browser;
    HWND list = GetDlgItem(b.window, kIdFiles);
    for (int i = -1; (i = ListView_GetNextItem(list, i, LVNI_SELECTED)) >= 0;)
        if (i < (int)b.entries.size()) b.picked.push_back(b.entries[i].path);
    if (!b.picked.empty()) CloseBrowser();
}

LRESULT CALLBACK BrowserProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!g_browser) return DefWindowProcW(hwnd, msg, wParam, lParam);
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDOK:  // the Link button, or Enter
            LinkSelection();
            return 0;
        case IDCANCEL:
            CloseBrowser();
            return 0;
        case kIdUp:
            Navigate(ParentFolder(g_browser->folder));
            return 0;
        case kIdDesktop:
            Navigate(KnownFolder(FOLDERID_Desktop));
            return 0;
        case kIdDocuments:
            Navigate(KnownFolder(FOLDERID_Documents));
            return 0;
        case kIdDownloads:
            Navigate(KnownFolder(FOLDERID_Downloads));
            return 0;
        case kIdThisPc:
            Navigate(L"");
            return 0;
        }
        break;
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<NMHDR*>(lParam);
        if (header->idFrom != kIdFiles) break;
        if (header->code == LVN_ITEMCHANGED) {
            EnableWindow(GetDlgItem(hwnd, IDOK), ListView_GetSelectedCount(header->hwndFrom) > 0);
        } else if (header->code == NM_DBLCLK) {
            const int i = reinterpret_cast<NMITEMACTIVATE*>(lParam)->iItem;
            if (i >= 0 && i < (int)g_browser->entries.size()) {
                if (g_browser->entries[i].folder) {
                    g_browser->next = g_browser->entries[i].path;
                    PostMessageW(hwnd, kMsgOpenFolder, 0, 0);  // after the list is done
                } else {
                    PostMessageW(hwnd, WM_COMMAND, IDOK, 0);
                }
            }
        } else if (header->code == LVN_KEYDOWN &&
                   reinterpret_cast<NMLVKEYDOWN*>(lParam)->wVKey == VK_BACK) {
            g_browser->next = ParentFolder(g_browser->folder);
            PostMessageW(hwnd, kMsgOpenFolder, 0, 0);
        }
        return 0;
    }
    case kMsgOpenFolder:
        Navigate(g_browser->next.empty() ? L"" : WithSlash(g_browser->next));
        return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_DRAWITEM:
        return StyleControls(hwnd, msg, wParam, lParam);  // same styling as the editor
    case WM_CLOSE:
        CloseBrowser();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

std::vector<std::wstring> PickLinks(HWND owner) {
    Browser browser;
    browser.owner = owner;
    g_browser = &browser;

    RECT r{0, 0, Px(520), Px(470)};
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_TOPMOST);
    const RECT work = MonitorAtAnchor().rcWork;
    const int w = r.right - r.left, h = r.bottom - r.top;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_CONTROLPARENT, kBrowserClass,
                                  L"Link files, apps or folders", style,
                                  (work.left + work.right - w) / 2,
                                  std::max((int)work.top, (int)(work.top + work.bottom - h) / 2), w, h,
                                  owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        g_browser = nullptr;
        return {};
    }
    browser.window = window;
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(window, 20 /* immersive dark mode */, &dark, sizeof(dark));

    const DWORD button = WS_TABSTOP | BS_OWNERDRAW;
    Child(window, L"BUTTON", L"Up", button, 16, 14, 34, 30, kIdUp);
    Child(window, L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 58, 14, 446, 30, kIdPath);
    Child(window, L"BUTTON", L"Desktop", button, 16, 52, 116, 30, kIdDesktop);
    Child(window, L"BUTTON", L"Documents", button, 140, 52, 116, 30, kIdDocuments);
    Child(window, L"BUTTON", L"Downloads", button, 264, 52, 116, 30, kIdDownloads);
    Child(window, L"BUTTON", L"This PC", button, 388, 52, 116, 30, kIdThisPc);
    HWND list = Child(window, WC_LISTVIEWW, L"",
                      WS_TABSTOP | WS_BORDER | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SHOWSELALWAYS |
                          LVS_SHAREIMAGELISTS,
                      16, 90, 488, 328, kIdFiles);
    Child(window, L"BUTTON", L"Cancel", button, 296, 426, 100, 34, IDCANCEL);
    Child(window, L"BUTTON", L"Link", button, 404, 426, 100, 34, IDOK);

    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetBkColor(list, RGB(38, 42, 55));
    ListView_SetTextBkColor(list, RGB(38, 42, 55));
    ListView_SetTextColor(list, RGB(234, 237, 246));
    SHFILEINFOW info{};
    auto icons = (HIMAGELIST)SHGetFileInfoW(L"C:\\", 0, &info, sizeof(info),
                                            SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
    ListView_SetImageList(list, icons, LVSIL_SMALL);
    RECT area{};
    GetClientRect(list, &area);
    LVCOLUMNW column{};
    column.mask = LVCF_WIDTH;
    column.cx = area.right - GetSystemMetrics(SM_CXVSCROLL);
    SendMessageW(list, LVM_INSERTCOLUMNW, 0, (LPARAM)&column);

    EnableWindow(owner, FALSE);
    ShowWindow(window, SW_SHOW);
    Navigate(!g_lastFolder.empty() && GetFileAttributesW(g_lastFolder.c_str()) != INVALID_FILE_ATTRIBUTES
                 ? g_lastFolder
                 : KnownFolder(FOLDERID_Desktop));

    MSG msg;
    while (IsWindow(window)) {
        if (GetMessageW(&msg, nullptr, 0, 0) <= 0) {
            PostQuitMessage((int)msg.wParam);  // pass the quit on to the main loop
            if (IsWindow(window)) DestroyWindow(window);
            break;
        }
        // Enter in the address box goes there, even while "Link" is disabled.
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN &&
            msg.hwnd == GetDlgItem(window, kIdPath)) {
            const std::wstring typed = WindowText(msg.hwnd);
            Navigate(lstrcmpiW(typed.c_str(), L"This PC") == 0 ? L"" : WithSlash(typed));
            continue;
        }
        if (IsWindow(window) && IsDialogMessageW(window, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_browser = nullptr;
    return browser.picked;
}

void OpenEditor(int id, const std::wstring& title) {
    if (g_editor) {
        SetForegroundWindow(g_editor);
        return;
    }
    const Task* t = id ? FindTask(id) : nullptr;
    g_editId = t ? id : 0;
    g_editLinks = t ? t->links : std::vector<std::wstring>();

    g_ed = EditorState();
    g_ed.isNew = !t;
    const long long due = t ? t->due : 0;
    g_ed.due.set = due != 0;
    SetDate(g_ed.due, due ? due : NowMinutes());
    if (due) SetTime(g_ed.due, due);
    // New tasks default to reminding at the deadline; saved ones show what is set.
    g_ed.remindMode = !t ? 1 : !t->remindAt ? 0 : t->remindAt == due ? 1 : 2;
    // A custom reminder starts from its saved time, the deadline, or in an hour.
    const long long custom = t && t->remindAt ? t->remindAt : due ? due : NowMinutes() + 60;
    SetDate(g_ed.custom, custom);
    SetTime(g_ed.custom, custom);
    ShowMonthOf(g_ed.due);

    // Scale with the font setting, but always fit on screen.
    const RECT work = MonitorAtAnchor().rcWork;
    g_editorScale = g_scale * std::max(1.0f, g_cfg.font / 14.0f);
    g_editorScale = std::min({g_editorScale, (work.bottom - work.top) / (kEditorH + 20.0f),
                              (work.right - work.left) / (kEditorW + 20.0f)});
    EnsureGdiplus();  // stays loaded while the editor is open
    if (g_editorFont) DeleteObject(g_editorFont);
    g_editorFont = CreateFontW(-Px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, L"Segoe UI");

    const int w = Px(kEditorW), h = Px(kEditorH);
    g_editor = CreateWindowExW(WS_EX_TOPMOST | WS_EX_CONTROLPARENT, kEditorClass,
                               t ? L"Edit task" : L"New task", WS_POPUP | WS_CLIPCHILDREN,
                               (work.left + work.right - w) / 2,
                               std::max((int)work.top, (int)(work.top + work.bottom - h) / 2), w, h,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_editor) return;
    const int rounded = 2;  // Windows 11 rounded corners
    DwmSetWindowAttribute(g_editor, 33 /* corner preference */, &rounded, sizeof(rounded));

    HWND titleBox = Child(g_editor, L"EDIT", t ? t->title.c_str() : title.c_str(),
                          WS_TABSTOP | ES_AUTOHSCROLL, 30, 85, 660, 22, kIdTitle);
    SendMessageW(titleBox, EM_SETLIMITTEXT, 240, 0);
    std::wstring desc;
    if (t) for (wchar_t c : t->desc) {
        if (c == L'\n') desc += L'\r';
        desc += c;
    }
    HWND host = CreateWindowExW(WS_EX_CONTROLPARENT, kDescHostClass, L"",
                                WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, Px(30),
                                Px(218), Px(652), Px((int)DescViewH()),
                                g_editor, (HMENU)(INT_PTR)kIdDescHost, GetModuleHandleW(nullptr), nullptr);
    HWND descBox = Child(host, L"EDIT", desc.c_str(),
                         WS_TABSTOP | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL, 0, 0, 652, 194,
                         kIdDesc);
    SetWindowSubclass(descBox, DescProc, 2, 0);
    LayoutDesc();
    SendMessageW(descBox, EM_SETLIMITTEXT, 4000, 0);
    HWND name = Child(g_editor, L"EDIT", L"", ES_AUTOHSCROLL | WS_CLIPSIBLINGS, 52, 470, 186, 20,
                      kIdLinkName);
    ShowWindow(name, SW_HIDE);  // shown over a link while it is renamed
    SendMessageW(name, EM_SETLIMITTEXT, 120, 0);
    g_bubble = CreateWindowExW(WS_EX_CONTROLPARENT, kBubbleClass, L"",
                               WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, Px(kBubbleTop),
                               Px(kBubbleW), Px(kBubbleH), g_editor, nullptr, GetModuleHandleW(nullptr),
                               nullptr);
    for (int id : {kIdHour, kIdMinute}) {
        HWND box = Child(g_bubble, L"EDIT", L"", WS_TABSTOP | ES_CENTER | ES_NUMBER,
                         id == kIdHour ? 93 : 197, 298, 24, 20, id);
        SendMessageW(box, EM_SETLIMITTEXT, 2, 0);
    }
    ShowTime();
    RefreshLinkList();
    g_opened = EditorContents();
    RegisterDragDrop(g_editor, &g_dropTarget);  // also covers the text boxes
    ShowWindow(g_editor, SW_SHOW);
    SetForegroundWindow(g_editor);
    SetFocus(titleBox);
}

// ---------------------------------------------------------------- Island window

const HitBox* HitTest(PointF p) {
    for (auto it = g_hits.rbegin(); it != g_hits.rend(); ++it)
        if (it->rect.Contains(p)) return &*it;
    return nullptr;
}

PointF LogicalPoint(LPARAM lParam) {
    return PointF(GET_X_LPARAM(lParam) / g_scale, GET_Y_LPARAM(lParam) / g_scale);
}

// Is the pointer on the island itself (not its shadow, nor a window above it)?
bool PointerInside() {
    POINT cursor;
    RECT r;
    if (!GetCursorPos(&cursor) || WindowFromPoint(cursor) != g_hwnd) return false;
    GetWindowRect(g_hwnd, &r);
    InflateRect(&r, -(int)(kMargin * g_scale), -(int)(kMargin * g_scale));
    return PtInRect(&r, cursor) != 0;
}

bool MayHoverOpen() {
    return g_cfg.mode != 1 && !g_alert.active && !g_suppressHover && !g_hoverOpen && g_downKind == Hit::None;
}

bool MayHoverClose() {
    const bool typing = g_typing && GetFocus() == g_hwnd && !g_input.empty();
    return g_hoverOpen && !typing && !g_editor && !g_inMenu && g_downKind == Hit::None;
}

void PlanHover(int what) {
    if (g_hoverPending == what) return;  // keep the delay that is already running
    g_hoverPending = what;
    if (what) SetTimer(g_hwnd, kTimerHover, what == 1 ? 120 : 450, nullptr);
    else KillTimer(g_hwnd, kTimerHover);
}

// Run when something happens that can affect hovering; nothing polls.
void UpdateHover() {
    if (g_hidden) return;
    if (PointerInside()) {
        if (!g_tracking) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, g_hwnd, 0};
            g_tracking = TrackMouseEvent(&track) != 0;
        }
        PlanHover(MayHoverOpen() ? 1 : 0);
        return;
    }
    g_suppressHover = false;
    if (g_hoverId || g_hoverKind != Hit::None) {
        g_hoverId = 0;
        g_hoverKind = Hit::None;
        StartFrames();
    }
    PlanHover(MayHoverClose() ? 2 : 0);
}

void HoverElapsed() {
    const int what = g_hoverPending;
    PlanHover(0);
    if (what == 1 && MayHoverOpen() && PointerInside()) g_hoverOpen = true;
    else if (what == 2 && MayHoverClose() && !PointerInside()) g_hoverOpen = false;
    else return;
    StartFrames();
}

// One redraw at the next moment the text changes by itself: a task becoming
// overdue, or midnight turning "Tomorrow" into "Today".
void ScheduleRefresh() {
    if (!g_hwnd || g_hidden) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    const long long now = ToMinutes(st);
    long long next = (now / 1440 + 1) * 1440;
    for (const auto& t : g_tasks)
        if (t.due && !t.done && !t.removing && t.due >= now) next = std::min(next, t.due + 1);
    const long long ms = (next - now) * 60000 - (st.wSecond * 1000 + st.wMilliseconds) + 50;
    SetTimer(g_hwnd, kTimerRefresh, (UINT)std::max(1000LL, ms), nullptr);
}

// ---------------------------------------------------------------- Reminders

// ---- chime
// [chime-begin]
// A soft two-note bell, generated as a WAV in memory so no file is needed.
std::vector<uint8_t> MakeChime() {
    constexpr uint32_t rate = 22050, samples = rate * 11 / 10;
    std::vector<uint8_t> wav;
    auto tag = [&](const char* t) { wav.insert(wav.end(), t, t + 4); };
    tag("RIFF");
    Put(wav, uint32_t(36 + samples * 2));
    tag("WAVE");
    tag("fmt ");
    Put(wav, uint32_t(16));
    Put(wav, uint16_t(1));  // PCM
    Put(wav, uint16_t(1));  // mono
    Put(wav, rate);
    Put(wav, uint32_t(rate * 2));
    Put(wav, uint16_t(2));
    Put(wav, uint16_t(16));
    tag("data");
    Put(wav, uint32_t(samples * 2));
    for (uint32_t i = 0; i < samples; ++i) {
        const double t = double(i) / rate;
        auto note = [t](double start, double hz) {
            const double u = t - start;
            if (u < 0) return 0.0;
            const double attack = u < 0.008 ? u / 0.008 : 1.0;
            const double wave = std::sin(6.283185307 * hz * u) + 0.25 * std::sin(6.283185307 * hz * 2 * u);
            return attack * std::exp(-4.5 * u) * wave;
        };
        const double fade = std::min(1.0, (samples - i) / 500.0);  // no click at the end
        const double value = (note(0.0, 880.0) + note(0.22, 1318.5)) * 0.35 * fade;
        Put(wav, static_cast<int16_t>(std::max(-1.0, std::min(1.0, value)) * 32000));
    }
    return wav;
}
// [chime-end]

void PlayChime() {
    if (g_chime.empty()) g_chime = MakeChime();  // kept until playback is over
    PlaySoundW(reinterpret_cast<LPCWSTR>(g_chime.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// ---- alert on the pill

void ShowAlert(const std::vector<int>& ids, const std::wstring& title) {
    if (!g_alert.active || g_alert.snoozed) {
        g_alert.ids.clear();
        if (!g_alert.active && g_hidden) {  // bring up a closed pill just for the alert
            g_alertRevealed = true;
            g_pinnedBefore = g_pinned;
            g_pinned = g_hoverOpen = false;
            g_open = 0;
            SetHidden(false);
        }
    }
    g_alert.active = true;
    g_toastUntil = 0;  // nothing may cover a reminder
    g_alert.snoozed = false;
    g_alert.ids.insert(g_alert.ids.begin(), ids.begin(), ids.end());  // newest first
    g_alert.title = title;
    g_alert.detail = L"Reminder \u00B7 " + DueText(NowMinutes());
    if (g_alert.ids.size() > 1)
        g_alert.detail += L" \u00B7 +" + std::to_wstring(g_alert.ids.size() - 1) + L" more";
    g_alert.start = GetTickCount64();
    SetTimer(g_hwnd, kTimerAlert, kAlertMs, nullptr);
    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (g_cfg.sound) PlayChime();
    StartFrames();
}

// Removes the alert, and hides the island again if the alert brought it up.
void EndAlert() {
    if (!g_alert.active) return;
    g_alert.active = false;
    KillTimer(g_hwnd, kTimerAlert);
    if (g_alertRevealed) {
        g_alertRevealed = false;
        g_pinned = g_pinnedBefore;
        g_hoverOpen = false;
        SetHidden(true);
    }
    StartFrames();
}

// Sets the alerted tasks to remind again, and says so on the pill.
void Snooze() {
    const long long until = NowMinutes() + g_cfg.snooze;
    std::wstring first;
    int count = 0;
    for (int id : g_alert.ids)
        if (Task* t = FindTask(id)) {
            if (t->done) continue;
            t->remindAt = until;
            if (!count++) first = t->title;
        }
    if (count) {
        SaveTasks();
        FlushTasks();
    }
    const SYSTEMTIME back = FromMinutes(until);
    wchar_t time[8];
    wsprintfW(time, L"%02d:%02d", back.wHour, back.wMinute);
    g_alert.snoozed = true;
    g_alert.title = L"Snoozed for " + DurationText(g_cfg.snooze);
    g_alert.detail = !count ? std::wstring(L"Test only: nothing to bring back")
                            : L"Back at " + std::wstring(time) + L" \u00B7 " +
                                  (count > 1 ? std::to_wstring(count) + L" tasks" : first);
    g_alert.start = GetTickCount64();
    SetTimer(g_hwnd, kTimerAlert, kSnoozedMs, nullptr);  // then the alert closes
    StartFrames();
}

// Every reminder whose time has come goes off once and is removed.
void CheckReminders() {
    const long long now = NowMinutes();
    std::wstring title;
    std::vector<int> ids;
    for (auto& t : g_tasks) {
        if (!t.remindAt || t.remindAt > now || t.done || t.removing) continue;
        if (ids.empty()) title = t.title;
        ids.push_back(t.id);
        t.remindAt = 0;
    }
    if (ids.empty()) {
        ArmReminder();
        return;
    }
    SaveTasks();
    FlushTasks();
    ShowAlert(ids, title);
}

// Sets the single alarm for the earliest reminder, or none at all. The time is
// absolute, so sleep and clock adjustments don't push it back.
void ArmReminder() {
    if (!g_alarm) return;
    long long next = 0;
    for (const auto& t : g_tasks)
        if (t.remindAt && !t.done && !t.removing && (!next || t.remindAt < next)) next = t.remindAt;
    if (!next) {
        CancelWaitableTimer(g_alarm);
        return;
    }
    const SYSTEMTIME local = FromMinutes(next);
    SYSTEMTIME utc{};
    FILETIME at{}, now{};
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc) || !SystemTimeToFileTime(&utc, &at)) return;
    LARGE_INTEGER due;
    due.LowPart = at.dwLowDateTime;
    due.HighPart = at.dwHighDateTime;
    due.QuadPart += 200000;  // 20 ms into the minute
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER current;
    current.LowPart = now.dwLowDateTime;
    current.HighPart = now.dwHighDateTime;
    // A repeated clock hour can make a future reminder look past; don't spin.
    if (next > NowMinutes() && due.QuadPart <= (LONGLONG)current.QuadPart)
        due.QuadPart = current.QuadPart + 600000000;
    SetWaitableTimer(g_alarm, &due, 0, nullptr, nullptr, FALSE);
    Wh_Log(L"Next reminder at %02d:%02d", local.wHour, local.wMinute);
}

// Runs on a system thread when the alarm goes off; the island does the work.
void CALLBACK OnAlarm(void* window, BOOLEAN) {
    PostMessageW(static_cast<HWND>(window), kMsgReminder, 0, 0);
}

// Opens the island on a task, when its alert is clicked.
void ShowTask(int id) {
    g_pinned = true;
    if (Task* task = FindTask(id)) {
        for (auto& other : g_tasks) other.expanded = false;
        task->expanded = true;
        g_scrollTarget = task->targetY;
    }
    StartFrames();
}

void ShowMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"New task...");
    AppendMenuW(menu, MF_STRING, 2, L"Clear completed");
    AppendMenuW(menu, MF_STRING, 3, L"Reset position");
    AppendMenuW(menu, MF_STRING, 4, ((g_hidden ? L"Show\t" : L"Hide\t") + g_cfg.hotkey).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 5, L"Open Windhawk");
    POINT p;
    GetCursorPos(&p);
    g_inMenu = true;
    SetForegroundWindow(g_hwnd);
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, g_hwnd, nullptr);
    DestroyMenu(menu);
    if (command == 1) OpenEditor(0);
    if (command == 2 && MessageBoxW(g_hwnd, L"Delete all completed tasks?", L"To-Do",
                                    MB_YESNO | MB_ICONQUESTION | MB_TOPMOST) == IDYES) {
        for (auto& t : g_tasks)
            if (t.done) t.removing = true;
        SaveTasks();
    }
    if (command == 3) {
        ResetPosition();
        SaveTasks();
    }
    if (command == 4) SetHidden(!g_hidden);
    if (command == 5) {
        // windhawk.exe brings up the Windhawk window. It sits next to this
        // program, which from Windhawk 2.0 is a separate mod host, not itself.
        wchar_t path[MAX_PATH];
        const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
        if (length && length < ARRAYSIZE(path)) {
            std::wstring app(path, length);
            app.resize(app.find_last_of(L'\\') + 1);
            app += L"windhawk.exe";
            ShellExecuteW(nullptr, L"open", app.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    g_inMenu = false;
    UpdateHover();
    StartFrames();
}

void Click(Hit kind, int id, int link) {
    Task* t = id ? FindTask(id) : nullptr;
    switch (kind) {
    case Hit::Header:
        if (g_alert.active) {  // open the task that is calling
            const int task = g_alert.ids.empty() ? 0 : g_alert.ids.front();
            g_alertRevealed = false;  // stay visible
            EndAlert();
            ShowTask(task);
            break;
        }
        if (g_cfg.mode == 0 && !g_pinned) break;
        g_pinned = !g_pinned;
        if (!g_pinned) {
            g_hoverOpen = false;
            g_suppressHover = true;
        }
        break;
    case Hit::Snooze:
        if (g_alert.active) Snooze();
        break;
    case Hit::Check:
        if (t) {
            t->done = !t->done;
            SaveTasks();
        }
        break;
    case Hit::Card:
        if (t) {
            const bool expand = !t->expanded;
            for (auto& other : g_tasks) other.expanded = false;
            t->expanded = expand;
        }
        break;
    case Hit::Sub:  // here "link" is where the line starts
        if (!t) break;
        if (g_editor && g_editId == id) {  // saving the editor would undo the tick
            SetForegroundWindow(g_editor);
        } else if (link >= 0 && link <= (int)t->desc.size() && ToggleBox(t->desc, link)) {
            SaveTasks();
        }
        break;
    case Hit::Link:
        if (t && link >= 0 && link < (int)t->links.size()) OpenLink(t->links[link]);
        break;
    case Hit::Edit:
        if (t) OpenEditor(id);
        break;
    case Hit::Delete:
        if (!t) break;
        if (g_confirmId == id && g_confirmUntil > GetTickCount64()) {
            t->removing = true;
            g_confirmUntil = 0;
            if (g_editor && g_editId == id) DestroyWindow(g_editor);
            SaveTasks();
        } else {
            g_confirmId = id;
            g_confirmUntil = GetTickCount64() + 2500;
        }
        break;
    case Hit::Add:  // with nothing typed, "+" opens the editor instead
        if (g_input.find_first_not_of(L" \t") == std::wstring::npos) OpenEditor(0);
        else SubmitInput();
        break;
    default:
        break;
    }
    StartFrames();
}

void OnKey(WPARAM key) {
    auto step = [](size_t pos, int direction) {
        if (direction < 0 && pos > 0) {
            --pos;
            if (pos > 0 && g_input[pos] >= 0xDC00 && g_input[pos] <= 0xDFFF) --pos;
        } else if (direction > 0 && pos < g_input.size()) {
            ++pos;
            if (pos < g_input.size() && g_input[pos] >= 0xDC00 && g_input[pos] <= 0xDFFF) ++pos;
        }
        return pos;
    };
    if (!g_typing && key != VK_ESCAPE) return;
    if (key == VK_LEFT) g_caret = step(g_caret, -1);
    else if (key == VK_RIGHT) g_caret = step(g_caret, 1);
    else if (key == VK_HOME) g_caret = 0;
    else if (key == VK_END) g_caret = g_input.size();
    else if (key == VK_DELETE) g_input.erase(g_caret, step(g_caret, 1) - g_caret);
    else if (key == VK_RETURN) {
        if (GetKeyState(VK_SHIFT) >= 0) {
            SubmitInput();
        } else if (!g_editor) {  // the text moves to the editor
            OpenEditor(0, g_input);
            if (g_editor) {
                g_input.clear();
                g_caret = 0;
            }
        }
    } else if (key == VK_ESCAPE) {
        g_pinned = g_hoverOpen = false;
        g_suppressHover = true;
    } else if (key == 'V' && GetKeyState(VK_CONTROL) < 0 && OpenClipboard(g_hwnd)) {
        HANDLE data = GetClipboardData(CF_UNICODETEXT);
        if (data) {
            const wchar_t* text = (const wchar_t*)GlobalLock(data);
            if (text) {
                std::wstring paste = text;
                for (auto& c : paste)
                    if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
                paste.resize(std::min(paste.size(), (size_t)240 - std::min<size_t>(240, g_input.size())));
                g_input.insert(g_caret, paste);
                g_caret += paste.size();
                GlobalUnlock(data);
            }
        }
        CloseClipboard();
    }
    StartFrames();
}

LRESULT CALLBACK IslandProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_LBUTTONDOWN: {
        g_mouse = g_downPoint = LogicalPoint(lParam);
        const HitBox* hit = HitTest(g_mouse);
        // A click anywhere but the add-task card puts it back to sleep.
        g_typing = hit && (hit->kind == Hit::Input || (hit->kind == Hit::Add && g_typing));
        StartFrames();
        if (!hit) return 0;
        g_downKind = hit->kind;
        g_downId = hit->taskId;
        g_downLink = hit->link;
        g_moved = false;
        GetCursorPos(&g_downScreen);
        g_downAnchor = g_anchor;
        if (g_downKind == Hit::Card) {
            const Task* t = FindTask(g_downId);
            const float top = kMargin + (g_upward ? 0 : PillH()) + 8;
            if (t) g_grabOffset = g_mouse.Y - (top + t->y - g_scroll);
        }
        if (g_downKind == Hit::Input) SetForegroundWindow(hwnd);
        SetFocus(hwnd);
        SetCapture(hwnd);
        StartFrames();
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        UpdateHover();
        SetTimer(hwnd, kTimerTrim, kTrimAfterMs, nullptr);
        return 0;
    case WM_MOUSEMOVE: {
        g_mouse = LogicalPoint(lParam);
        if (g_downKind != Hit::None) {
            POINT now;
            GetCursorPos(&now);
            const int dx = now.x - g_downScreen.x, dy = now.y - g_downScreen.y;
            if (dx * dx + dy * dy > 25) g_moved = true;
            if (g_moved && g_downKind == Hit::Header) {
                g_anchor = {g_downAnchor.x + dx, g_downAnchor.y + dy};
                Render();
            }
        }
        const HitBox* hit = HitTest(g_mouse);
        g_hoverKind = hit ? hit->kind : Hit::None;
        g_hoverId = hit ? hit->taskId : 0;
        UpdateHover();
        StartFrames();
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_downKind == Hit::None) return 0;
        const Hit kind = g_downKind;
        const bool moved = g_moved;
        g_downKind = Hit::None;  // before ReleaseCapture, which sends WM_CAPTURECHANGED
        ReleaseCapture();
        if (moved) {
            if (kind == Hit::Header) ClampAnchor();
            if (kind == Hit::Header || kind == Hit::Card) SaveTasks();
            StartFrames();
        } else {
            const HitBox* hit = HitTest(LogicalPoint(lParam));
            if (hit && hit->kind == kind && hit->taskId == g_downId && hit->link == g_downLink)
                Click(kind, g_downId, g_downLink);
        }
        UpdateHover();
        return 0;
    }
    case WM_CAPTURECHANGED:
        g_downKind = Hit::None;
        StartFrames();
        return 0;
    case WM_RBUTTONUP: {
        const HitBox* hit = HitTest(LogicalPoint(lParam));
        if (!hit || (hit->kind != Hit::Input && hit->kind != Hit::Add)) g_typing = false;
        ShowMenu();
        return 0;
    }
    case WM_SETCURSOR: {
        const bool clickable = g_hoverKind != Hit::None && g_hoverKind != Hit::Header;
        SetCursor(LoadCursorW(nullptr, g_hoverKind == Hit::Input ? IDC_IBEAM
                                       : clickable ? IDC_HAND : IDC_ARROW));
        return TRUE;
    }
    case WM_MOUSEWHEEL:
        g_scrollTarget -= GET_WHEEL_DELTA_WPARAM(wParam) / (float)WHEEL_DELTA * 70;
        StartFrames();
        return 0;
    case WM_CHAR:
        g_caretOn = true;
        if (g_typing && g_open > 0.9f && (g_input.size() < 240 || wParam == 8 || wParam == 0x7F)) {
            const wchar_t c = (wchar_t)wParam;
            if (c == 0x7F) {  // Ctrl+Backspace
                const size_t from = WordStart(g_input, g_caret);
                g_input.erase(from, g_caret - from);
                g_caret = from;
                StartFrames();
            } else if (c >= 32) {
                g_input.insert(g_caret++, 1, c);
                StartFrames();
            } else if (c == 8 && g_caret > 0) {
                size_t from = g_caret - 1;
                if (from > 0 && g_input[from] >= 0xDC00 && g_input[from] <= 0xDFFF) --from;
                g_input.erase(from, g_caret - from);
                g_caret = from;
                StartFrames();
            }
        }
        UpdateHover();
        return 0;
    case WM_KEYDOWN:
        g_caretOn = true;
        if (g_open > 0.9f) OnKey(wParam);
        UpdateHover();
        return 0;
    case WM_KILLFOCUS:
        g_typing = false;
        [[fallthrough]];
    case WM_SETFOCUS:
        StartFrames();
        UpdateHover();
        return 0;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wParam;
        POINT p{};
        DragQueryPoint(drop, &p);
        const auto files = DroppedFiles(drop);
        DragFinish(drop);
        const HitBox* hit = HitTest(PointF(p.x / g_scale, p.y / g_scale));
        Task* t = hit && hit->taskId ? FindTask(hit->taskId) : nullptr;
        if (t) {
            t->links.insert(t->links.end(), files.begin(), files.end());
            t->expanded = true;
            SaveTasks();
        } else if (!files.empty()) {
            AddTask(FileName(files[0]), files);
        }
        StartFrames();
        return 0;
    }
    case WM_HOTKEY:
        if (g_alertRevealed) {  // dismisses an alert that popped up while hidden
            EndAlert();
            return 0;
        }
        EndAlert();
        SetHidden(!g_hidden);
        return 0;
    case WM_TIMER:
        if (wParam == kTimerFrame) Frame();
        if (wParam == kTimerHover) HoverElapsed();
        if (wParam == kTimerSave) FlushTasks();
        if (wParam == kTimerCaret) {
            if (CaretActive()) {
                g_caretOn = !g_caretOn;
                Render();
            } else {
                KillTimer(hwnd, kTimerCaret);
                SetTimer(hwnd, kTimerTrim, kTrimAfterMs, nullptr);
            }
        }
        if (wParam == kTimerExpire) {
            KillTimer(hwnd, kTimerExpire);
            StartFrames();
        }
        if (wParam == kTimerRefresh) {
            ScheduleRefresh();
            StartFrames();
        }
        if (wParam == kTimerTrim) Trim();
        if (wParam == kTimerCover) CoverCheck();
        if (wParam == kTimerAlert) EndAlert();
        return 0;
    case kMsgReminder:
        Wh_Log(L"Reminder alarm");
        CheckReminders();
        return 0;
    case WM_TIMECHANGE:  // the clock or time zone changed
        CheckReminders();
        ScheduleRefresh();
        StartFrames();
        return 0;
    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC) {
            CheckReminders();
            ScheduleRefresh();
            StartFrames();
        }
        return TRUE;
    case kMsgEditorClosed:
        if (!g_editor && g_editorFont) {
            DeleteObject(g_editorFont);
            g_editorFont = nullptr;
        }
        UpdateHover();
        SetTimer(hwnd, kTimerTrim, kTrimAfterMs, nullptr);
        return 0;
    case WM_DPICHANGED:
        g_scale = HIWORD(wParam) / 96.0f;
        StartFrames();
        return 0;
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        if (ApplyAccent()) {
            StartFrames();
            RepaintEditor();
        }
        return 0;
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        if (ApplyAccent()) RepaintEditor();
        ClampAnchor();
        StartFrames();
        return 0;
    case kMsgSettings:
        EndAlert();
        LoadSettings();
        g_pinned = g_hoverOpen = false;
        g_hidden = false;
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        RegisterShortcut();
        Watch(true);
        StartFrames();
        return 0;
    case WM_CLOSE:  // Alt+F4 hides instead of destroying the island
        SetHidden(true);
        return 0;
    case WM_ENDSESSION:  // sign-out or shutdown
        if (wParam) FlushTasks();
        return 0;
    case kMsgQuit:
        FlushTasks();
        if (g_editor) DestroyWindow(g_editor);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        UnregisterHotKey(hwnd, kHotkeyId);
        Watch(false);
        PlaySoundW(nullptr, nullptr, 0);  // stop before the module unloads
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

DWORD WINAPI IslandThread(void*) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(nullptr);  // needed for drag and drop
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    g_editorBg = CreateSolidBrush(RGB(22, 24, 33));
    g_fieldBg = CreateSolidBrush(RGB(38, 42, 55));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = IslandProc;
    wc.lpszClassName = kIslandClass;
    RegisterClassExW(&wc);
    wc.style = CS_DROPSHADOW | CS_DBLCLKS;
    wc.lpfnWndProc = EditorProc;
    wc.lpszClassName = kEditorClass;
    wc.hbrBackground = g_editorBg;
    RegisterClassExW(&wc);
    wc.style = 0;
    wc.lpfnWndProc = BrowserProc;
    wc.lpszClassName = kBrowserClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = DescHostProc;
    wc.lpszClassName = kDescHostClass;
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = BubbleProc;
    wc.lpszClassName = kBubbleClass;
    RegisterClassExW(&wc);

    LoadSettings();
    ResetPosition();
    LoadTasks();

    g_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, kIslandClass,
                             L"Floating To-Do", WS_POPUP, g_anchor.x, g_anchor.y, 1, 1,
                             nullptr, nullptr, wc.hInstance, nullptr);
    SetEvent(g_ready);
    if (g_hwnd) {
        g_scale = GetDpiForWindow(g_hwnd) / 96.0f;
        ClampAnchor();
        DragAcceptFiles(g_hwnd, TRUE);
        RegisterShortcut();
        if (g_loadFailed) Toast(L"Could not read tasks. Changes won't save.");
        ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
        g_alarm = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        if (g_alarm)
            RegisterWaitForSingleObject(&g_alarmWait, g_alarm, OnAlarm, g_hwnd, INFINITE, WT_EXECUTEDEFAULT);
        Watch(true);
        CheckReminders();  // anything missed while not running, then arms
        if (g_dirty) SaveTasks();  // recovered from the backup
        StartFrames();

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (g_editor && msg.message == WM_KEYDOWN && msg.wParam == 'V' &&
                GetKeyState(VK_CONTROL) < 0 && (msg.hwnd == g_editor || IsChild(g_editor, msg.hwnd))) {
                wchar_t cls[16]{};
                GetClassNameW(msg.hwnd, cls, 16);
                if (lstrcmpiW(cls, L"Edit") != 0) {
                    PasteLinks();
                    continue;
                }
            }
            if (g_editor && IsDialogMessageW(g_editor, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (g_alarmWait) UnregisterWaitEx(g_alarmWait, INVALID_HANDLE_VALUE);  // waits for it
    if (g_alarm) CloseHandle(g_alarm);
    g_alarmWait = g_alarm = nullptr;
    g_hwnd = nullptr;
    UnregisterClassW(kIslandClass, wc.hInstance);
    UnregisterClassW(kEditorClass, wc.hInstance);
    UnregisterClassW(kBrowserClass, wc.hInstance);
    UnregisterClassW(kDescHostClass, wc.hInstance);
    UnregisterClassW(kBubbleClass, wc.hInstance);
    if (g_editorFont) DeleteObject(g_editorFont);
    DeleteObject(g_editorBg);
    DeleteObject(g_fieldBg);
    ReleaseGdiplus();
    OleUninitialize();
    return 0;
}

}  // namespace

BOOL WhTool_ModInit() {
    g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, IslandThread, nullptr, 0, nullptr);
    return g_thread != nullptr;
}

void WhTool_ModSettingsChanged() {
    WaitForSingleObject(g_ready, 3000);
    if (g_hwnd) PostMessageW(g_hwnd, kMsgSettings, 0, 0);
}

void WhTool_ModUninit() {
    WaitForSingleObject(g_ready, 3000);
    if (g_hwnd) PostMessageW(g_hwnd, kMsgQuit, 0, 0);
    if (g_thread) {
        WaitForSingleObject(g_thread, 3000);
        CloseHandle(g_thread);
    }
}

////////////////////////////////////////////////////////////////////////////////
// Windhawk "tool mod" launcher: runs the mod in its own windhawk.exe process,
// so a crash or a slow file dialog cannot affect Explorer.
// https://github.com/ramensoftware/windhawk/wiki/Mods-as-tools:-Running-mods-in-a-dedicated-process

bool g_isToolModProcessLauncher;
HANDLE g_toolModProcessMutex;

void WINAPI EntryPoint_Hook() {
    ExitThread(0);
}

BOOL Wh_ModInit() {
    DWORD sessionId;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) && sessionId == 0) return FALSE;

    bool isExcluded = false, isToolModProcess = false, isCurrentToolModProcess = false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return FALSE;
    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"-service") == 0 || wcscmp(argv[i], L"-service-start") == 0 ||
            wcscmp(argv[i], L"-service-stop") == 0) {
            isExcluded = true;
        }
    }
    for (int i = 1; i < argc - 1; i++) {
        if (wcscmp(argv[i], L"-tool-mod") == 0) {
            isToolModProcess = true;
            isCurrentToolModProcess = wcscmp(argv[i + 1], WH_MOD_ID) == 0;
            break;
        }
    }
    LocalFree(argv);
    if (isExcluded) return FALSE;

    if (isCurrentToolModProcess) {
        g_toolModProcessMutex = CreateMutexW(nullptr, TRUE, L"windhawk-tool-mod_" WH_MOD_ID);
        if (!g_toolModProcessMutex || GetLastError() == ERROR_ALREADY_EXISTS) ExitProcess(1);
        if (!WhTool_ModInit()) ExitProcess(1);
        auto* dos = (IMAGE_DOS_HEADER*)GetModuleHandleW(nullptr);
        auto* nt = (IMAGE_NT_HEADERS*)((BYTE*)dos + dos->e_lfanew);
        void* entryPoint = (BYTE*)dos + nt->OptionalHeader.AddressOfEntryPoint;
        Wh_SetFunctionHook(entryPoint, (void*)EntryPoint_Hook, nullptr);
        return TRUE;
    }
    if (isToolModProcess) return FALSE;
    g_isToolModProcessLauncher = true;
    return TRUE;
}

void Wh_ModAfterInit() {
    if (!g_isToolModProcessLauncher) return;
    WCHAR path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return;
    std::wstring command = L"\"" + std::wstring(path) + L"\" -tool-mod \"" WH_MOD_ID L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_FORCEOFFFEEDBACK;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(path, &command[0], nullptr, nullptr, FALSE, NORMAL_PRIORITY_CLASS, nullptr,
                        nullptr, &si, &pi)) {
        Wh_Log(L"CreateProcess failed: %u", GetLastError());
        return;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

void Wh_ModSettingsChanged() {
    if (!g_isToolModProcessLauncher) WhTool_ModSettingsChanged();
}

void Wh_ModUninit() {
    if (g_isToolModProcessLauncher) return;
    WhTool_ModUninit();
    ExitProcess(0);
}
