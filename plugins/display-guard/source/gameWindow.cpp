#include "gameWindow.h"

#include "fatalError.h"
#include "gameForeground.h"
#include "hookRegistry.h"
#include "inputHooks.h"
#include "presentationPolicy.h"
#include "sessionLog.h"
#include "user32Hook.h"
#include "windowPlacement.h"

#include <windowsx.h>

#include <string>

// The window procedure is read and set through SetWindowLongPtr, which a 32-bit user32 exports as SetWindowLong.
#ifdef _WIN64
typedef LONG_PTR WindowLong;
#define windowLongName(name) name "Ptr"
#else
typedef LONG WindowLong;
#define windowLongName(name) name
#endif
typedef WindowLong (WINAPI* SetWindowLongFunction)(HWND, int, WindowLong);
typedef WindowLong (WINAPI* GetWindowLongFunction)(HWND, int);
typedef BOOL (WINAPI* SetWindowPosFunction)(HWND, HWND, int, int, int, int, UINT);
typedef BOOL (WINAPI* MoveWindowFunction)(HWND, int, int, int, int, BOOL);
typedef BOOL (WINAPI* GetClientRectFunction)(HWND, RECT*);
typedef BOOL (WINAPI* GetWindowRectFunction)(HWND, RECT*);
typedef BOOL (WINAPI* ConvertPointFunction)(HWND, POINT*);
typedef BOOL (WINAPI* SetForegroundWindowFunction)(HWND);
typedef int (WINAPI* GetSystemMetricsFunction)(int);
typedef LONG (WINAPI* ChangeDisplaySettingsAFunction)(DEVMODEA*, DWORD);
typedef LONG (WINAPI* ChangeDisplaySettingsWFunction)(DEVMODEW*, DWORD);
typedef LONG (WINAPI* ChangeDisplaySettingsExAFunction)(LPCSTR, DEVMODEA*, HWND, DWORD, LPVOID);
typedef LONG (WINAPI* ChangeDisplaySettingsExWFunction)(LPCWSTR, DEVMODEW*, HWND, DWORD, LPVOID);

struct Letterbox {
  RECT picture;
  UINT backBufferWidth;
  UINT backBufferHeight;
};

struct GameWindow {
  HWND window;
  WNDPROC procedure;
  bool isUnicode;
  UINT backBufferWidth;
  UINT backBufferHeight;
};

static SetWindowLongFunction originalSetWindowLongA = nullptr;
static SetWindowLongFunction originalSetWindowLongW = nullptr;
static GetWindowLongFunction originalGetWindowLongA = nullptr;
static GetWindowLongFunction originalGetWindowLongW = nullptr;
static SetWindowPosFunction originalSetWindowPos = nullptr;
static MoveWindowFunction originalMoveWindow = nullptr;
static GetClientRectFunction originalGetClientRect = nullptr;
static GetWindowRectFunction originalGetWindowRect = nullptr;
static ConvertPointFunction originalClientToScreen = nullptr;
static ConvertPointFunction originalScreenToClient = nullptr;
static SetForegroundWindowFunction originalSetForegroundWindow = nullptr;
static GetSystemMetricsFunction originalGetSystemMetrics = nullptr;
static ChangeDisplaySettingsAFunction originalChangeDisplaySettingsA = nullptr;
static ChangeDisplaySettingsWFunction originalChangeDisplaySettingsW = nullptr;
static ChangeDisplaySettingsExAFunction originalChangeDisplaySettingsExA = nullptr;
static ChangeDisplaySettingsExWFunction originalChangeDisplaySettingsExW = nullptr;

static std::string monitor;
static RenderResolution renderResolution = RenderResolution::native;
static bool isStartMinimized = false;
static bool isStartupShowPending = false;
static bool isForegroundRequestLogged = false;
static bool isRestorePending = false;
static bool isFrontPending = false;
static UINT restoreMessage = 0;
static UINT frontMessage = 0;
static UINT placeMessage = 0;
static UINT minimizeMessage = 0;
static volatile bool hasShownFrame = false;
// While a launcher's place is being taken: the game's size stays what it was, so it hears nothing of it. Some reset their
// device for every size message.
static bool isBeingPlaced = false;
static volatile bool isSmallWindow = false;
static SRWLOCK stateLock = SRWLOCK_INIT;
static GameWindow gameWindow = {};

// How the main window was before display-guard placed it.
struct WindowAsMade {
  LONG style;
  LONG extendedStyle;
  RECT rectangle;
};

static WindowAsMade windowAsMade = {};

static GameWindow currentGame() {
  AcquireSRWLockShared(&stateLock);
  const GameWindow game = gameWindow;
  ReleaseSRWLockShared(&stateLock);
  return game;
}

static bool isGameWindow(HWND window) {
  return window != nullptr && window == currentGame().window;
}

bool isMainWindow(HWND window) {
  const HWND current = currentGame().window;
  if (current == nullptr || current == window || !hasShownFrame || !IsWindow(current) || !IsWindowVisible(current)) {
    return true;
  }
  writeLogLine("INFO", "otherWindowLeftAlone window=%p", static_cast<void*>(window));
  return false;
}

void noteFrameShown() {
  hasShownFrame = true;
}

bool placeGameWindow(const RECT* rectangle, bool isSmall) {
  if (isWindowKeptOverMonitor()) {
    return false;
  }
  if (rectangle == nullptr) {
    resetWindowRectangle();
  } else {
    setWindowRectangle(*rectangle);
  }
  isSmallWindow = isSmall;
  const HWND window = currentGame().window;
  if (window != nullptr) {
    PostMessageA(window, placeMessage, 0, 0);
  }
  return true;
}

bool gameBackBuffer(HWND* window, UINT* width, UINT* height) {
  const GameWindow game = currentGame();
  if (game.window == nullptr || game.backBufferWidth == 0) {
    return false;
  }
  *window = game.window;
  *width = game.backBufferWidth;
  *height = game.backBufferHeight;
  return true;
}

static bool letterboxOf(HWND window, Letterbox* letterbox) {
  const GameWindow game = currentGame();
  if (window == nullptr || window != game.window || game.backBufferWidth == 0) {
    return false;
  }
  // The picture is placed in the size the window has when it is shown rather than the live client rectangle, which is
  // empty while the window is minimized.
  const RECT target = windowRectangle(monitor);
  const RECT client = { 0, 0, target.right - target.left, target.bottom - target.top };
  const RECT picture = presentationRectangle(game.backBufferWidth, game.backBufferHeight, client);
  if (IsRectEmpty(&picture)) {
    fatalError("A %ux%u back buffer has no picture in a %ldx%ld window", game.backBufferWidth, game.backBufferHeight,
      client.right, client.bottom);
  }
  *letterbox = { picture, game.backBufferWidth, game.backBufferHeight };
  return true;
}

static long floorDivide(long long numerator, long long denominator) {
  const long long quotient = numerator / denominator;
  return static_cast<long>(numerator % denominator != 0 && numerator < 0 ? quotient - 1 : quotient);
}

static POINT backBufferPoint(const Letterbox& letterbox, POINT client) {
  const RECT& picture = letterbox.picture;
  return {
    floorDivide(static_cast<long long>(client.x - picture.left) * letterbox.backBufferWidth, picture.right - picture.left),
    floorDivide(static_cast<long long>(client.y - picture.top) * letterbox.backBufferHeight, picture.bottom - picture.top),
  };
}

// The center of the back-buffer pixel, so mapping the result back gives the same pixel while the picture is no
// smaller than the back buffer.
static POINT clientPoint(const Letterbox& letterbox, POINT backBuffer) {
  const RECT& picture = letterbox.picture;
  return {
    picture.left + floorDivide((2LL * backBuffer.x + 1) * (picture.right - picture.left), 2LL * letterbox.backBufferWidth),
    picture.top + floorDivide((2LL * backBuffer.y + 1) * (picture.bottom - picture.top), 2LL * letterbox.backBufferHeight),
  };
}

static long nearestPixel(long position, UINT pixelCount) {
  if (position < 0) {
    return 0;
  }
  return position >= static_cast<long>(pixelCount) ? static_cast<long>(pixelCount) - 1 : position;
}

// Wheel messages carry screen coordinates; the other mouse messages carry client coordinates.
static bool hasClientPosition(UINT message) {
  return message >= WM_MOUSEFIRST && message <= WM_MOUSELAST && message != WM_MOUSEWHEEL && message != WM_MOUSEHWHEEL;
}

static void eraseBars(HWND window, HDC deviceContext, const RECT& picture) {
  RECT client = {};
  if (!GetClientRect(window, &client)) {
    fatalError("GetClientRect failed for the game's window (error %lu)", GetLastError());
  }
  const RECT bars[] = {
    { client.left, client.top, picture.left, client.bottom },
    { picture.right, client.top, client.right, client.bottom },
    { picture.left, client.top, picture.right, picture.top },
    { picture.left, picture.bottom, picture.right, client.bottom },
  };
  for (const RECT& bar : bars) {
    if (!IsRectEmpty(&bar)) {
      FillRect(deviceContext, &bar, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }
  }
}

// The size the game is told its window has: its back buffer's, which at the native resolution is the one its display
// handler wants now, so a size change display-guard asks for reaches the game with the new size.
static SIZE clientSize(const GameWindow& game) {
  if (renderResolution != RenderResolution::native) {
    return { static_cast<LONG>(game.backBufferWidth), static_cast<LONG>(game.backBufferHeight) };
  }
  const RECT target = monitorRectangle(monitor);
  return nativeBackBufferSize(target.right - target.left, target.bottom - target.top);
}

static void bringToFront(HWND window) {
  isFrontPending = false;
  writeLogLine("INFO", "foregroundOnStart result=%s", SetForegroundWindow(window) ? "done" : "refused");
}

static void keepBorderless(int index, STYLESTRUCT* change) {
  if (index != GWL_STYLE && index != GWL_EXSTYLE) {
    return;
  }
  const LONG requested = static_cast<LONG>(change->styleNew);
  const LONG applied = index == GWL_STYLE ? borderlessStyle(requested) : borderlessExtendedStyle(requested);
  if (applied == requested) {
    return;
  }
  change->styleNew = static_cast<DWORD>(applied);
  writeLogLine("INFO", "gameWindowRestyled index=%d requested=0x%08lX applied=0x%08lX", index,
    static_cast<unsigned long>(requested), static_cast<unsigned long>(applied));
}

static LRESULT CALLBACK gameWindowProcedure(HWND window, UINT message, WPARAM wordParameter, LPARAM longParameter) {
  const GameWindow game = currentGame();
  if (message == frontMessage) {
    bringToFront(window);
    return 0;
  }
  if (message == WM_SHOWWINDOW && wordParameter != FALSE && isFrontPending && !PostMessageA(window, frontMessage, 0, 0)) {
    isFrontPending = false;
    writeLogLine("WARN", "foregroundOnStartNotPosted error=%lu", GetLastError());
  }
  if (message == restoreMessage) {
    isRestorePending = false;
    if (!IsIconic(window)) {
      placeBorderless(window, monitor);
      if (isGameInForeground()) {
        updateCursorConfinement(window, true);
      }
    }
    return 0;
  }
  if (message == placeMessage) {
    if (!IsIconic(window)) {
      isBeingPlaced = true;
      placeBorderless(window, monitor);
      isBeingPlaced = false;
      if (isGameInForeground()) {
        updateCursorConfinement(window, true);
      }
    }
    return 0;
  }
  if (message == minimizeMessage) {
    ShowWindow(window, SW_SHOWMINNOACTIVE);
    writeLogLine("INFO", "startupMinimized");
    return 0;
  }
  // Whatever call shows the window comes by here before anything is seen of it: it is shown minimized instead.
  if (message == WM_WINDOWPOSCHANGING && isStartupShowPending) {
    WINDOWPOS* const change = reinterpret_cast<WINDOWPOS*>(longParameter);
    if ((change->flags & SWP_SHOWWINDOW) != 0 && PostMessageA(window, minimizeMessage, 0, 0)) {
      isStartupShowPending = false;
      change->flags = (change->flags & ~static_cast<UINT>(SWP_SHOWWINDOW)) | SWP_NOACTIVATE;
    }
  }
  if (message == WM_MOUSEACTIVATE && isSmallWindow && !isGameInForeground()) {
    return MA_ACTIVATEANDEAT;
  }
  if (message == WM_SIZE && isBeingPlaced) {
    return 0;
  }
  // The style is kept borderless here rather than where the game calls SetWindowLong, so a library the game loads,
  // whose calls display-guard does not see, cannot give the window a frame either.
  if (message == WM_STYLECHANGING) {
    keepBorderless(static_cast<int>(wordParameter), reinterpret_cast<STYLESTRUCT*>(longParameter));
  }
  // Placement is posted rather than done here: resizing inside the game's own size handling can reenter it.
  if (message == WM_SIZE && wordParameter != SIZE_MINIMIZED && !isRestorePending) {
    isRestorePending = PostMessageA(window, restoreMessage, 0, 0) != FALSE;
  }
  Letterbox letterbox = {};
  if (message == WM_ERASEBKGND && wordParameter != 0 && !IsIconic(window) && letterboxOf(window, &letterbox)) {
    eraseBars(window, reinterpret_cast<HDC>(wordParameter), letterbox.picture);
    return 1;
  }
  if (message == WM_SIZE && wordParameter != SIZE_MINIMIZED && game.backBufferWidth != 0) {
    const SIZE client = clientSize(game);
    longParameter = MAKELPARAM(client.cx, client.cy);
  }
  if (hasClientPosition(message) && letterboxOf(window, &letterbox)) {
    // A position over the bars is moved to the nearest picture pixel: the game reads message positions as
    // unsigned, so a point left of or above the picture would wrap to its far edge.
    const POINT mapped = backBufferPoint(letterbox, { GET_X_LPARAM(longParameter), GET_Y_LPARAM(longParameter) });
    longParameter = MAKELPARAM(static_cast<WORD>(nearestPixel(mapped.x, letterbox.backBufferWidth)),
      static_cast<WORD>(nearestPixel(mapped.y, letterbox.backBufferHeight)));
  }
  const LRESULT result = game.isUnicode ? CallWindowProcW(game.procedure, window, message, wordParameter, longParameter)
    : CallWindowProcA(game.procedure, window, message, wordParameter, longParameter);
  // After the game's own handling, so a game that confines or releases the cursor as it is activated does not undo it.
  if (message == WM_ACTIVATEAPP) {
    updateCursorConfinement(window, wordParameter != FALSE);
  }
  return result;
}

// Gives a window that turns out not to be the main one back as it was. Its own procedure is put back first: one of its threads
// may be in display-guard's.
static void leaveGameWindow() {
  const GameWindow game = currentGame();
  if (game.window == nullptr) {
    return;
  }
  if (IsWindow(game.window)) {
    const WindowLong procedure = reinterpret_cast<WindowLong>(game.procedure);
    if (game.isUnicode) {
      originalSetWindowLongW(game.window, GWLP_WNDPROC, procedure);
    } else {
      originalSetWindowLongA(game.window, GWLP_WNDPROC, procedure);
    }
    SetWindowLongA(game.window, GWL_STYLE, windowAsMade.style | (GetWindowLongA(game.window, GWL_STYLE) & WS_VISIBLE));
    SetWindowLongA(game.window, GWL_EXSTYLE, windowAsMade.extendedStyle);
    const RECT& made = windowAsMade.rectangle;
    SetWindowPos(game.window, nullptr, made.left, made.top, made.right - made.left, made.bottom - made.top,
      SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
    writeLogLine("INFO", "gameWindowLeft window=%p hasShownFrame=%s", static_cast<void*>(game.window), hasShownFrame ? "true" : "false");
  }
  AcquireSRWLockExclusive(&stateLock);
  gameWindow = {};
  ReleaseSRWLockExclusive(&stateLock);
  hasShownFrame = false;
}

// The procedure is replaced under the lock, so the window's thread cannot run the new one before the old one is
// stored. Nothing fatal happens under it: the fatal message box pumps messages into the window procedure.
static void subclassGameWindow(HWND window) {
  DWORD error = 0;
  AcquireSRWLockExclusive(&stateLock);
  const bool isUnicode = IsWindowUnicode(window) != FALSE;
  const WindowLong replacement = reinterpret_cast<WindowLong>(&gameWindowProcedure);
  const WindowLong previous = isUnicode ? originalSetWindowLongW(window, GWLP_WNDPROC, replacement)
    : originalSetWindowLongA(window, GWLP_WNDPROC, replacement);
  if (previous == 0) {
    error = GetLastError();
  } else {
    gameWindow = { window, reinterpret_cast<WNDPROC>(previous), isUnicode, 0, 0 };
    isRestorePending = false;
  }
  ReleaseSRWLockExclusive(&stateLock);
  if (previous == 0) {
    fatalError("Replacing the game window's procedure failed (error %lu)", error);
  }
}

static void noteWindowAsMade(HWND window) {
  RECT& rectangle = windowAsMade.rectangle;
  if (!GetWindowRect(window, &rectangle)) {
    fatalError("GetWindowRect failed for the game's window (error %lu)", GetLastError());
  }
  windowAsMade.style = GetWindowLongA(window, GWL_STYLE);
  windowAsMade.extendedStyle = GetWindowLongA(window, GWL_EXSTYLE);
  writeLogLine("INFO",
    "gameWindowAdopted window=%p unicode=%s style=0x%08lX extendedStyle=0x%08lX left=%ld top=%ld width=%ld height=%ld visible=%s",
    static_cast<void*>(window), IsWindowUnicode(window) ? "true" : "false",
    static_cast<unsigned long>(windowAsMade.style), static_cast<unsigned long>(windowAsMade.extendedStyle), rectangle.left,
    rectangle.top, rectangle.right - rectangle.left, rectangle.bottom - rectangle.top, IsWindowVisible(window) ? "true" : "false");
}

// Test and multi-client launchers start a game without activating it, as Windows' show command says.
static bool isStartedWithoutActivation() {
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  GetStartupInfoW(&startup);
  if ((startup.dwFlags & STARTF_USESHOWWINDOW) == 0) {
    return false;
  }
  switch (startup.wShowWindow) {
  case SW_HIDE:
  case SW_SHOWMINIMIZED:
  case SW_SHOWNOACTIVATE:
  case SW_MINIMIZE:
  case SW_SHOWMINNOACTIVE:
  case SW_SHOWNA:
    return true;
  default:
    return false;
  }
}

// A game's window calls come from its executable or from a library of its own; a packed game's executable imports none of them
// itself, so what has been hooked or looked up says so only once the game has a window.
static void requireWindowCalls() {
  requireWindowModules();
  void* const originals[] = {
    reinterpret_cast<void*>(originalChangeDisplaySettingsA), reinterpret_cast<void*>(originalChangeDisplaySettingsW),
    reinterpret_cast<void*>(originalChangeDisplaySettingsExA), reinterpret_cast<void*>(originalChangeDisplaySettingsExW),
    reinterpret_cast<void*>(originalSetWindowPos), reinterpret_cast<void*>(originalMoveWindow), reinterpret_cast<void*>(originalGetClientRect),
    reinterpret_cast<void*>(originalGetWindowRect), reinterpret_cast<void*>(originalClientToScreen),
    reinterpret_cast<void*>(originalScreenToClient), reinterpret_cast<void*>(originalSetForegroundWindow),
  };
  for (void* const original : originals) {
    if (original != nullptr) {
      return;
    }
  }
  fatalError("Neither the game's executable nor a library in display-guard.cfg's windowModules calls a window function display-guard "
    "changes: name the game's library that makes its window calls in windowModules");
}

void adoptGameWindow(HWND window, UINT backBufferWidth, UINT backBufferHeight, bool isFullscreenRequested) {
  if (window == nullptr) {
    fatalError("The game draws into no window");
  }
  const bool isNew = !isGameWindow(window);
  if (isNew) {
    if ((GetWindowLongA(window, GWL_STYLE) & WS_CHILD) != 0) {
      fatalError("The game draws into a child window, which display-guard cannot place");
    }
    requireWindowCalls();
    leaveGameWindow();
    noteWindowAsMade(window);
    subclassGameWindow(window);
  }
  setGameBackBuffer(window, backBufferWidth, backBufferHeight);
  if (!isNew) {
    return;
  }
  // A game can read its window's size once, before display-guard adopted the window, and again only after a size
  // message; it then kept the monitor's size for a smaller back buffer and drew its interface past the picture's edge.
  // Sent once, at adoption: a game may reset its device for every size message.
  if (!IsIconic(window) && !PostMessageA(window, WM_SIZE, SIZE_RESTORED, MAKELPARAM(backBufferWidth, backBufferHeight))) {
    fatalError("Could not tell the game its window's size (error %lu)", GetLastError());
  }
  // An OpenGL game can set up its window from a render thread while the window's own thread waits for it: placing
  // the window from there would wait on that thread in turn, so the window's thread is asked to place it.
  const bool isOtherThread = GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId();
  if (isOtherThread) {
    isRestorePending = PostMessageA(window, restoreMessage, 0, 0) != FALSE;
    if (!isRestorePending) {
      fatalError("Posting the game window's placement failed (error %lu)", GetLastError());
    }
  } else if (!IsIconic(window)) {
    placeBorderless(window, monitor);
  }
  if (isStartupShowPending && IsWindowVisible(window)) {
    isStartupShowPending = false;
    if (isOtherThread) {
      ShowWindowAsync(window, SW_SHOWMINNOACTIVE);
    } else {
      ShowWindow(window, SW_SHOWMINNOACTIVE);
    }
    writeLogLine("INFO", "startupMinimized");
  }
  // An exclusive fullscreen device takes the foreground; the borderless window that replaces it takes it once, when
  // it first shows. Windows still refuses it when the player has moved on to another window since starting the game.
  if (isFullscreenRequested) {
    if (isStartMinimized) {
      writeLogLine("INFO", "foregroundOnStartSkipped reason=startMinimized");
    } else if (isStartedWithoutActivation()) {
      writeLogLine("INFO", "foregroundOnStartSkipped reason=startedWithoutActivation");
    } else if (IsWindowVisible(window)) {
      bringToFront(window);
    } else {
      isFrontPending = true;
    }
  }
}

void setGameBackBuffer(HWND window, UINT width, UINT height) {
  if (width == 0 || height == 0) {
    fatalError("The Direct3D device has an empty back buffer");
  }
  AcquireSRWLockExclusive(&stateLock);
  const bool isForGameWindow = window != nullptr && window == gameWindow.window;
  if (isForGameWindow) {
    gameWindow.backBufferWidth = width;
    gameWindow.backBufferHeight = height;
  }
  ReleaseSRWLockExclusive(&stateLock);
  if (!isForGameWindow) {
    fatalError("The Direct3D device presents into a window that is not the game's main window");
  }
  writeLogLine("INFO", "gameWindowMapped backBufferWidth=%u backBufferHeight=%u", width, height);
}

// A procedure any module puts on the game window goes beneath display-guard's, which stays the window's own, and the
// caller gets back the one it replaces there; reading the procedure gives that one too. So a library that saves the
// window's procedure and puts it back when it is done, as a game's login screens can, never takes display-guard out.
static bool setProcedureBeneath(HWND window, WindowLong value, bool isUnicode, WindowLong* previous) {
  if (reinterpret_cast<WNDPROC>(value) == &gameWindowProcedure) {
    fatalError("A module set display-guard's own window procedure on the game window");
  }
  AcquireSRWLockExclusive(&stateLock);
  const bool isGame = window != nullptr && window == gameWindow.window;
  if (isGame) {
    *previous = reinterpret_cast<WindowLong>(gameWindow.procedure);
    gameWindow.procedure = reinterpret_cast<WNDPROC>(value);
    gameWindow.isUnicode = isUnicode;
  }
  ReleaseSRWLockExclusive(&stateLock);
  if (isGame) {
    writeLogLine("INFO", "gameWindowProcedureBeneath unicode=%s", isUnicode ? "true" : "false");
  }
  return isGame;
}

static WindowLong WINAPI setWindowLongADetour(HWND window, int index, WindowLong value) {
  WindowLong previous = 0;
  if (index == GWLP_WNDPROC && setProcedureBeneath(window, value, false, &previous)) {
    return previous;
  }
  return originalSetWindowLongA(window, index, value);
}

static WindowLong WINAPI setWindowLongWDetour(HWND window, int index, WindowLong value) {
  WindowLong previous = 0;
  if (index == GWLP_WNDPROC && setProcedureBeneath(window, value, true, &previous)) {
    return previous;
  }
  return originalSetWindowLongW(window, index, value);
}

static WindowLong WINAPI getWindowLongADetour(HWND window, int index) {
  const GameWindow game = currentGame();
  if (index == GWLP_WNDPROC && window != nullptr && window == game.window) {
    return reinterpret_cast<WindowLong>(game.procedure);
  }
  return originalGetWindowLongA(window, index);
}

static WindowLong WINAPI getWindowLongWDetour(HWND window, int index) {
  const GameWindow game = currentGame();
  if (index == GWLP_WNDPROC && window != nullptr && window == game.window) {
    return reinterpret_cast<WindowLong>(game.procedure);
  }
  return originalGetWindowLongW(window, index);
}

// Where the window is and how large is display-guard's; whether it is shown stays the game's.
static BOOL WINAPI setWindowPosDetour(HWND window, HWND insertAfter, int left, int top, int width, int height, UINT flags) {
  if (!isGameWindow(window)) {
    return originalSetWindowPos(window, insertAfter, left, top, width, height, flags);
  }
  writeLogLine("INFO", "gameWindowMoveReplaced insertAfter=%p left=%d top=%d width=%d height=%d flags=0x%04X",
    static_cast<void*>(insertAfter), left, top, width, height, flags);
  if (!IsIconic(window)) {
    placeBorderless(window, monitor);
  }
  const UINT visibility = flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW);
  if (visibility == 0) {
    return TRUE;
  }
  return originalSetWindowPos(window, nullptr, 0, 0, 0, 0,
    visibility | (flags & SWP_NOACTIVATE) | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER);
}

static BOOL WINAPI moveWindowDetour(HWND window, int left, int top, int width, int height, BOOL repaint) {
  if (!isGameWindow(window)) {
    return originalMoveWindow(window, left, top, width, height, repaint);
  }
  writeLogLine("INFO", "gameWindowMoveReplaced left=%d top=%d width=%d height=%d", left, top, width, height);
  if (!IsIconic(window)) {
    placeBorderless(window, monitor);
  }
  return TRUE;
}

// The size of the screen, to a game, is the primary monitor's, and some render no larger than that in a window. A game is
// told the size of the monitor it covers.
static int WINAPI getSystemMetricsDetour(int index) {
  if (index != SM_CXSCREEN && index != SM_CYSCREEN) {
    return originalGetSystemMetrics(index);
  }
  const RECT target = monitorRectangle(monitor);
  return index == SM_CXSCREEN ? target.right - target.left : target.bottom - target.top;
}

static BOOL WINAPI getClientRectDetour(HWND window, RECT* rectangle) {
  const GameWindow game = currentGame();
  if (rectangle == nullptr || window == nullptr || window != game.window || game.backBufferWidth == 0) {
    return originalGetClientRect(window, rectangle);
  }
  *rectangle = { 0, 0, static_cast<LONG>(game.backBufferWidth), static_cast<LONG>(game.backBufferHeight) };
  return TRUE;
}

// A game that sizes its window from this (a size poll, a cursor scale) must find the size of its back buffer, as it does
// from GetClientRect, or the cursor lands beside what it points at: the picture can be smaller than the window, between
// bars, and the back buffer is the picture's size at the native resolution. The rectangle is where the picture is, so a
// test of the cursor against the window agrees with what the game drew.
static BOOL WINAPI getWindowRectDetour(HWND window, RECT* rectangle) {
  Letterbox letterbox = {};
  if (rectangle == nullptr || IsIconic(window) || !letterboxOf(window, &letterbox)) {
    return originalGetWindowRect(window, rectangle);
  }
  POINT origin = { letterbox.picture.left, letterbox.picture.top };
  if (!ClientToScreen(window, &origin)) {
    fatalError("ClientToScreen failed for the game's window (error %lu)", GetLastError());
  }
  *rectangle = { origin.x, origin.y, origin.x + static_cast<LONG>(letterbox.backBufferWidth),
    origin.y + static_cast<LONG>(letterbox.backBufferHeight) };
  return TRUE;
}

static BOOL WINAPI clientToScreenDetour(HWND window, POINT* point) {
  Letterbox letterbox = {};
  if (point != nullptr && letterboxOf(window, &letterbox)) {
    *point = clientPoint(letterbox, *point);
  }
  return originalClientToScreen(window, point);
}

static BOOL WINAPI screenToClientDetour(HWND window, POINT* point) {
  const BOOL result = originalScreenToClient(window, point);
  Letterbox letterbox = {};
  if (result && point != nullptr && letterboxOf(window, &letterbox)) {
    *point = backBufferPoint(letterbox, *point);
  }
  return result;
}

// While inactive, a game's fullscreen message loop asks for the foreground on every message. It may still move the
// focus among its own windows.
static BOOL WINAPI setForegroundWindowDetour(HWND window) {
  if (isGameInForeground()) {
    return originalSetForegroundWindow(window);
  }
  if (!isForegroundRequestLogged) {
    isForegroundRequestLogged = true;
    writeLogLine("INFO", "foregroundRequestIgnored");
  }
  return FALSE;
}

// Mode enumeration and testing stay real. Applying a mode belongs to Windows, not a borderless game: neither startup
// nor Alt+Tab should change the desktop's mode.
static bool isModeChangeIgnored(DWORD flags, DWORD width, DWORD height) {
  if ((flags & CDS_TEST) != 0) {
    return false;
  }
  writeLogLine("INFO", "displayModeChangeIgnored flags=0x%08lX width=%lu height=%lu", flags, width, height);
  return true;
}

static LONG WINAPI changeDisplaySettingsADetour(DEVMODEA* mode, DWORD flags) {
  if (isModeChangeIgnored(flags, mode != nullptr ? mode->dmPelsWidth : 0, mode != nullptr ? mode->dmPelsHeight : 0)) {
    return DISP_CHANGE_SUCCESSFUL;
  }
  return originalChangeDisplaySettingsA(mode, flags);
}

static LONG WINAPI changeDisplaySettingsWDetour(DEVMODEW* mode, DWORD flags) {
  if (isModeChangeIgnored(flags, mode != nullptr ? mode->dmPelsWidth : 0, mode != nullptr ? mode->dmPelsHeight : 0)) {
    return DISP_CHANGE_SUCCESSFUL;
  }
  return originalChangeDisplaySettingsW(mode, flags);
}

static LONG WINAPI changeDisplaySettingsExADetour(LPCSTR device, DEVMODEA* mode, HWND window, DWORD flags, LPVOID parameter) {
  if (isModeChangeIgnored(flags, mode != nullptr ? mode->dmPelsWidth : 0, mode != nullptr ? mode->dmPelsHeight : 0)) {
    return DISP_CHANGE_SUCCESSFUL;
  }
  return originalChangeDisplaySettingsExA(device, mode, window, flags, parameter);
}

static LONG WINAPI changeDisplaySettingsExWDetour(LPCWSTR device, DEVMODEW* mode, HWND window, DWORD flags, LPVOID parameter) {
  if (isModeChangeIgnored(flags, mode != nullptr ? mode->dmPelsWidth : 0, mode != nullptr ? mode->dmPelsHeight : 0)) {
    return DISP_CHANGE_SUCCESSFUL;
  }
  return originalChangeDisplaySettingsExW(device, mode, window, flags, parameter);
}

void installGameWindowHooks(const Configuration& configuration) {
  monitor = configuration.monitor;
  renderResolution = configuration.renderResolution;
  isStartMinimized = configuration.startMinimized;
  isStartupShowPending = configuration.startMinimized;
  restoreMessage = RegisterWindowMessageA("ankh-plugins.display-guard.restoreBorderless");
  frontMessage = RegisterWindowMessageA("ankh-plugins.display-guard.bringToFront");
  placeMessage = RegisterWindowMessageA("ankh-plugins.display-guard.place");
  minimizeMessage = RegisterWindowMessageA("ankh-plugins.display-guard.minimize");
  if (restoreMessage == 0 || frontMessage == 0 || placeMessage == 0 || minimizeMessage == 0) {
    fatalError("RegisterWindowMessageA failed (error %lu)", GetLastError());
  }
  installExportHook("user32.dll", windowLongName("SetWindowLong") "A", reinterpret_cast<void*>(&setWindowLongADetour),
    reinterpret_cast<void**>(&originalSetWindowLongA));
  installExportHook("user32.dll", windowLongName("SetWindowLong") "W", reinterpret_cast<void*>(&setWindowLongWDetour),
    reinterpret_cast<void**>(&originalSetWindowLongW));
  installExportHook("user32.dll", windowLongName("GetWindowLong") "A", reinterpret_cast<void*>(&getWindowLongADetour),
    reinterpret_cast<void**>(&originalGetWindowLongA));
  installExportHook("user32.dll", windowLongName("GetWindowLong") "W", reinterpret_cast<void*>(&getWindowLongWDetour),
    reinterpret_cast<void**>(&originalGetWindowLongW));
  hookUser32("ChangeDisplaySettingsA", &changeDisplaySettingsADetour, &originalChangeDisplaySettingsA);
  hookUser32("ChangeDisplaySettingsW", &changeDisplaySettingsWDetour, &originalChangeDisplaySettingsW);
  hookUser32("ChangeDisplaySettingsExA", &changeDisplaySettingsExADetour, &originalChangeDisplaySettingsExA);
  hookUser32("ChangeDisplaySettingsExW", &changeDisplaySettingsExWDetour, &originalChangeDisplaySettingsExW);
  hookUser32("SetWindowPos", &setWindowPosDetour, &originalSetWindowPos);
  hookUser32("MoveWindow", &moveWindowDetour, &originalMoveWindow);
  hookUser32("GetSystemMetrics", &getSystemMetricsDetour, &originalGetSystemMetrics);
  hookUser32("GetClientRect", &getClientRectDetour, &originalGetClientRect);
  hookUser32("GetWindowRect", &getWindowRectDetour, &originalGetWindowRect);
  hookUser32("ClientToScreen", &clientToScreenDetour, &originalClientToScreen);
  hookUser32("ScreenToClient", &screenToClientDetour, &originalScreenToClient);
  hookUser32("SetForegroundWindow", &setForegroundWindowDetour, &originalSetForegroundWindow);
}
