#include "inputHooks.h"

#include "fatalError.h"
#include "gameForeground.h"
#include "gameWindow.h"
#include "methodTable.h"
#include "moduleWatch.h"
#include "sessionLog.h"
#include "user32Hook.h"

#include <windows.h>

// The interfaces' identifiers are defined here rather than taken from a library.
#include <initguid.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <utility>

typedef HRESULT (WINAPI* DirectInput8CreateFunction)(HINSTANCE, DWORD, REFIID, void**, IUnknown*);
// dinput.dll, for games made before DirectX 8.
typedef HRESULT (WINAPI* DirectInputCreateFunction)(HINSTANCE, DWORD, void**, IUnknown*);
typedef HRESULT (STDAPICALLTYPE* GetClassObjectFunction)(REFCLSID, REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE* CreateInstanceFunction)(void*, IUnknown*, REFIID, void**);
typedef HHOOK (WINAPI* SetWindowsHookExFunction)(int, HOOKPROC, HINSTANCE, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* CreateInputDeviceFunction)(void*, REFGUID, void**, IUnknown*);
typedef HRESULT (STDMETHODCALLTYPE* CreateInputDeviceExFunction)(void*, REFGUID, REFIID, void**, IUnknown*);
typedef HRESULT (STDMETHODCALLTYPE* SetCooperativeLevelFunction)(void*, HWND, DWORD);
typedef BOOL (WINAPI* SetCursorPosFunction)(int, int);
typedef BOOL (WINAPI* ClipCursorFunction)(const RECT*);
typedef SHORT (WINAPI* GetAsyncKeyStateFunction)(int);
typedef BOOL (WINAPI* RegisterRawInputDevicesFunction)(const RAWINPUTDEVICE*, UINT, UINT);

// Slots in the method tables of DirectInput's interfaces, the same in all their versions and forms.
static const size_t classFactoryCreateInstanceSlot = 3;
static const size_t directInputCreateDeviceSlot = 3;
static const size_t directInputCreateDeviceExSlot = 9;
static const size_t inputDeviceSetCooperativeLevelSlot = 13;

// The original behind one method. Its ANSI and Unicode forms, and its versions in dinput.dll and dinput8.dll, can each have a
// function of their own, so each function found gets the next detour, which knows its number.
static const size_t formCapacity = 8;

template <typename Function>
struct MethodForms {
  const char* name;
  size_t slot;
  void* targets[formCapacity];
  Function originals[formCapacity];
  size_t count;
};

static MethodForms<CreateInstanceFunction> createInstanceForms = { "DirectInput's IClassFactory::CreateInstance", classFactoryCreateInstanceSlot, {}, {}, 0 };
static MethodForms<CreateInputDeviceFunction> createDeviceForms = { "IDirectInput::CreateDevice", directInputCreateDeviceSlot, {}, {}, 0 };
static MethodForms<CreateInputDeviceExFunction> createDeviceExForms = { "IDirectInput7::CreateDeviceEx", directInputCreateDeviceExSlot, {}, {}, 0 };
static MethodForms<SetCooperativeLevelFunction> setCooperativeLevelForms = { "IDirectInputDevice::SetCooperativeLevel",
  inputDeviceSetCooperativeLevelSlot, {}, {}, 0 };
static SRWLOCK formsLock = SRWLOCK_INIT;

static DirectInput8CreateFunction originalDirectInput8Create = nullptr;
static DirectInput8CreateFunction originalDirectInputCreateEx = nullptr;
static DirectInputCreateFunction originalDirectInputCreateA = nullptr;
static DirectInputCreateFunction originalDirectInputCreateW = nullptr;
static GetClassObjectFunction originalGetClassObject8 = nullptr;
static GetClassObjectFunction originalGetClassObject = nullptr;
static SetWindowsHookExFunction originalSetWindowsHookExA = nullptr;
static SetWindowsHookExFunction originalSetWindowsHookExW = nullptr;
static RegisterRawInputDevicesFunction originalRegisterRawInputDevices = nullptr;
static SetCursorPosFunction originalSetCursorPos = nullptr;
static ClipCursorFunction originalClipCursor = nullptr;
static GetAsyncKeyStateFunction originalGetAsyncKeyState = nullptr;

static bool isInputReleased = false;
static bool isConfinementWanted = false;
static bool isConfining = false;
static RECT confinement = {};
static bool isCursorMoveLogged = false;
static bool isCursorClipLogged = false;

static const char* deviceKind(void* device) {
  DIDEVCAPS capabilities = {};
  capabilities.dwSize = sizeof(capabilities);
  if (FAILED(static_cast<IDirectInputDevice8A*>(device)->GetCapabilities(&capabilities))) {
    return "unknown";
  }
  // dinput.dll's numbers, which dinput.h leaves out for DirectInput 8.
  const DWORD oldMouse = 2;
  const DWORD oldKeyboard = 3;
  switch (GET_DIDEVICE_TYPE(capabilities.dwDevType)) {
    case DI8DEVTYPE_KEYBOARD:
    case oldKeyboard:
      return "keyboard";
    case DI8DEVTYPE_MOUSE:
    case oldMouse:
      return "mouse";
    default:
      return "other";
  }
}

static HRESULT setReleasedCooperativeLevel(SetCooperativeLevelFunction original, void* device, HWND window, DWORD requested) {
  const DWORD applied = (requested & ~static_cast<DWORD>(DISCL_EXCLUSIVE | DISCL_BACKGROUND | DISCL_NOWINKEY))
    | DISCL_NONEXCLUSIVE | DISCL_FOREGROUND;
  const HRESULT result = original(device, window, applied);
  writeLogLine(SUCCEEDED(result) ? "INFO" : "ERROR", "cooperativeLevelSet device=%s requested=0x%02lX applied=0x%02lX result=0x%08lX",
    deviceKind(device), requested, applied, static_cast<unsigned long>(result));
  return result;
}

// Hooks the object's own function for the method, unless it is hooked already.
template <typename Function, size_t... numbers>
static void hookForm(MethodForms<Function>& forms, void* object, const Function (&detours)[sizeof...(numbers)], std::index_sequence<numbers...>) {
  void* const target = methodOf(object, forms.slot);
  AcquireSRWLockExclusive(&formsLock);
  size_t number = 0;
  while (number < forms.count && forms.targets[number] != target) {
    number++;
  }
  if (number == formCapacity) {
    fatalError("%s has more than %zu forms; raise formCapacity", forms.name, formCapacity);
  }
  if (number == forms.count) {
    forms.targets[number] = target;
    installHook(forms.name, target, reinterpret_cast<void*>(detours[number]), reinterpret_cast<void**>(&forms.originals[number]));
    forms.count++;
  }
  ReleaseSRWLockExclusive(&formsLock);
}

template <size_t number>
static HRESULT STDMETHODCALLTYPE setCooperativeLevelDetour(void* device, HWND window, DWORD requested) {
  return setReleasedCooperativeLevel(setCooperativeLevelForms.originals[number], device, window, requested);
}

template <size_t... numbers>
static void hookSetCooperativeLevel(void* device, std::index_sequence<numbers...> all) {
  hookForm(setCooperativeLevelForms, device, { &setCooperativeLevelDetour<numbers>... }, all);
}

// Every form of the object's that has one of these interfaces, whichever the game asked for: it can get at the others.
template <size_t count, typename Action>
static void forEachForm(void* object, const IID* const (&interfaces)[count], const Action& action) {
  for (const IID* const interfaceID : interfaces) {
    IUnknown* form = nullptr;
    if (SUCCEEDED(static_cast<IUnknown*>(object)->QueryInterface(*interfaceID, reinterpret_cast<void**>(&form)))) {
      action(form);
      form->Release();
    }
  }
}

static void hookInputDevice(void* device) {
  const IID* const interfaces[] = { &IID_IDirectInputDevice8A, &IID_IDirectInputDevice8W, &IID_IDirectInputDevice7A, &IID_IDirectInputDevice7W,
    &IID_IDirectInputDevice2A, &IID_IDirectInputDevice2W, &IID_IDirectInputDeviceA, &IID_IDirectInputDeviceW };
  forEachForm(device, interfaces, [](void* form) { hookSetCooperativeLevel(form, std::make_index_sequence<formCapacity>()); });
}

template <size_t number>
static HRESULT STDMETHODCALLTYPE createInputDeviceDetour(void* directInput, REFGUID deviceID, void** device, IUnknown* outer) {
  const HRESULT result = createDeviceForms.originals[number](directInput, deviceID, device, outer);
  if (SUCCEEDED(result) && device != nullptr && *device != nullptr) {
    hookInputDevice(*device);
  }
  return result;
}

template <size_t number>
static HRESULT STDMETHODCALLTYPE createInputDeviceExDetour(void* directInput, REFGUID deviceID, REFIID interfaceID, void** device, IUnknown* outer) {
  const HRESULT result = createDeviceExForms.originals[number](directInput, deviceID, interfaceID, device, outer);
  if (SUCCEEDED(result) && device != nullptr && *device != nullptr) {
    hookInputDevice(*device);
  }
  return result;
}

template <size_t... numbers>
static void hookCreateDevice(void* directInput, std::index_sequence<numbers...> all) {
  hookForm(createDeviceForms, directInput, { &createInputDeviceDetour<numbers>... }, all);
}

template <size_t... numbers>
static void hookCreateDeviceEx(void* directInput, std::index_sequence<numbers...> all) {
  hookForm(createDeviceExForms, directInput, { &createInputDeviceExDetour<numbers>... }, all);
}

static void hookDirectInput(void* directInput) {
  const IID* const interfaces[] = { &IID_IDirectInput8A, &IID_IDirectInput8W, &IID_IDirectInput7A, &IID_IDirectInput7W, &IID_IDirectInput2A,
    &IID_IDirectInput2W, &IID_IDirectInputA, &IID_IDirectInputW };
  const IID* const interfacesWithDeviceEx[] = { &IID_IDirectInput7A, &IID_IDirectInput7W };
  forEachForm(directInput, interfaces, [](void* form) { hookCreateDevice(form, std::make_index_sequence<formCapacity>()); });
  forEachForm(directInput, interfacesWithDeviceEx, [](void* form) { hookCreateDeviceEx(form, std::make_index_sequence<formCapacity>()); });
}

static HRESULT hookCreated(HRESULT result, void** directInput) {
  if (SUCCEEDED(result) && directInput != nullptr && *directInput != nullptr) {
    hookDirectInput(*directInput);
  }
  return result;
}

static HRESULT WINAPI directInput8CreateDetour(HINSTANCE instance, DWORD version, REFIID interfaceID, void** directInput, IUnknown* outer) {
  return hookCreated(originalDirectInput8Create(instance, version, interfaceID, directInput, outer), directInput);
}

static HRESULT WINAPI directInputCreateExDetour(HINSTANCE instance, DWORD version, REFIID interfaceID, void** directInput, IUnknown* outer) {
  return hookCreated(originalDirectInputCreateEx(instance, version, interfaceID, directInput, outer), directInput);
}

static HRESULT WINAPI directInputCreateADetour(HINSTANCE instance, DWORD version, void** directInput, IUnknown* outer) {
  return hookCreated(originalDirectInputCreateA(instance, version, directInput, outer), directInput);
}

static HRESULT WINAPI directInputCreateWDetour(HINSTANCE instance, DWORD version, void** directInput, IUnknown* outer) {
  return hookCreated(originalDirectInputCreateW(instance, version, directInput, outer), directInput);
}

// CoCreateInstance makes DirectInput, or a device of it, through the library's class factory.
template <size_t number>
static HRESULT STDMETHODCALLTYPE createInstanceDetour(void* factory, IUnknown* outer, REFIID interfaceID, void** object) {
  const HRESULT result = createInstanceForms.originals[number](factory, outer, interfaceID, object);
  if (SUCCEEDED(result) && object != nullptr && *object != nullptr) {
    hookDirectInput(*object);
    hookInputDevice(*object);
  }
  return result;
}

template <size_t... numbers>
static void hookCreateInstance(void* factory, std::index_sequence<numbers...> all) {
  hookForm(createInstanceForms, factory, { &createInstanceDetour<numbers>... }, all);
}

static HRESULT hookFactory(HRESULT result, void** factory) {
  if (SUCCEEDED(result) && factory != nullptr && *factory != nullptr) {
    const IID* const interfaces[] = { &IID_IClassFactory };
    forEachForm(*factory, interfaces, [](void* form) { hookCreateInstance(form, std::make_index_sequence<formCapacity>()); });
  }
  return result;
}

static HRESULT STDAPICALLTYPE getClassObject8Detour(REFCLSID classID, REFIID interfaceID, void** factory) {
  return hookFactory(originalGetClassObject8(classID, interfaceID, factory), factory);
}

static HRESULT STDAPICALLTYPE getClassObjectDetour(REFCLSID classID, REFIID interfaceID, void** factory) {
  return hookFactory(originalGetClassObject(classID, interfaceID, factory), factory);
}

template <typename Function>
static void hookExport(const char* moduleName, const char* exportName, Function detour, Function* original) {
  installExportHook(moduleName, exportName, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

static void hookDirectInput8() {
  hookExport("dinput8.dll", "DirectInput8Create", &directInput8CreateDetour, &originalDirectInput8Create);
  hookExport("dinput8.dll", "DllGetClassObject", &getClassObject8Detour, &originalGetClassObject8);
}

static void hookOldDirectInput() {
  hookExport("dinput.dll", "DirectInputCreateA", &directInputCreateADetour, &originalDirectInputCreateA);
  hookExport("dinput.dll", "DirectInputCreateW", &directInputCreateWDetour, &originalDirectInputCreateW);
  hookExport("dinput.dll", "DirectInputCreateEx", &directInputCreateExDetour, &originalDirectInputCreateEx);
  hookExport("dinput.dll", "DllGetClassObject", &getClassObjectDetour, &originalGetClassObject);
}

// A low-level hook sees every key and mouse movement on the machine, whichever window they are for.
template <bool isWide>
static HHOOK WINAPI setWindowsHookExDetour(int kind, HOOKPROC procedure, HINSTANCE module, DWORD threadID) {
  if (kind == WH_KEYBOARD_LL || kind == WH_MOUSE_LL) {
    writeLogLine("INFO", "systemInputHookRefused kind=%d", kind);
    SetLastError(ERROR_ACCESS_DENIED);
    return nullptr;
  }
  return (isWide ? originalSetWindowsHookExW : originalSetWindowsHookExA)(kind, procedure, module, threadID);
}

// Raw input too can be asked for while another window is in front, and with the Windows key and its like switched off.
static BOOL WINAPI registerRawInputDevicesDetour(const RAWINPUTDEVICE* devices, UINT count, UINT size) {
  const size_t deviceCapacity = 16;
  if (devices == nullptr || size != sizeof(RAWINPUTDEVICE) || count > deviceCapacity) {
    return originalRegisterRawInputDevices(devices, count, size);
  }
  RAWINPUTDEVICE released[deviceCapacity];
  for (UINT index = 0; index < count; index++) {
    released[index] = devices[index];
    released[index].dwFlags &= ~static_cast<DWORD>(RIDEV_INPUTSINK | RIDEV_EXINPUTSINK | RIDEV_NOHOTKEYS);
    if (released[index].dwFlags != devices[index].dwFlags) {
      writeLogLine("INFO", "rawInputReleased usage=0x%X requested=0x%lX applied=0x%lX", devices[index].usUsage, devices[index].dwFlags,
        released[index].dwFlags);
    }
  }
  return originalRegisterRawInputDevices(released, count, size);
}

static BOOL WINAPI setCursorPosDetour(int x, int y) {
  if (isGameInForeground()) {
    return originalSetCursorPos(x, y);
  }
  if (!isCursorMoveLogged) {
    isCursorMoveLogged = true;
    writeLogLine("INFO", "cursorMoveIgnored x=%d y=%d", x, y);
  }
  return TRUE;
}

static BOOL confineToWindow(HWND window) {
  RECT rectangle = {};
  if (!GetWindowRect(window, &rectangle)) {
    fatalError("GetWindowRect failed for the game's window (error %lu)", GetLastError());
  }
  const BOOL result = originalClipCursor(&rectangle);
  if (!result) {
    writeLogLine("WARN", "cursorConfinementRefused error=%lu", GetLastError());
    return result;
  }
  if (!isConfining || !EqualRect(&rectangle, &confinement)) {
    writeLogLine("INFO", "cursorConfined left=%ld top=%ld right=%ld bottom=%ld", rectangle.left, rectangle.top, rectangle.right,
      rectangle.bottom);
  }
  isConfining = true;
  confinement = rectangle;
  return result;
}

// The confinement is let go only while it is still the one display-guard set: the window now active may have set its own.
static void releaseConfinement() {
  isConfining = false;
  RECT current = {};
  if (!GetClipCursor(&current)) {
    fatalError("GetClipCursor failed (error %lu)", GetLastError());
  }
  if (!EqualRect(&current, &confinement)) {
    writeLogLine("INFO", "cursorConfinementLeft left=%ld top=%ld right=%ld bottom=%ld", current.left, current.top, current.right,
      current.bottom);
    return;
  }
  if (!originalClipCursor(nullptr)) {
    writeLogLine("WARN", "cursorReleaseRefused error=%lu", GetLastError());
    return;
  }
  writeLogLine("INFO", "cursorReleased");
}

void updateCursorConfinement(HWND window, bool isActive) {
  if (!isConfinementWanted) {
    return;
  }
  if (isActive) {
    confineToWindow(window);
  } else if (isConfining) {
    releaseConfinement();
  }
}

// A game's own confinement is kept while it is in front; its release then confines the cursor to its window again. In the
// background its confinement is ignored rather than released: the clip belongs to whichever application is active.
static BOOL WINAPI clipCursorDetour(const RECT* rectangle) {
  const bool isInFront = isGameInForeground();
  HWND window = nullptr;
  UINT width = 0;
  UINT height = 0;
  if (rectangle == nullptr && isInFront && isConfinementWanted && gameBackBuffer(&window, &width, &height)) {
    return confineToWindow(window);
  }
  if (rectangle == nullptr || isInFront || !isInputReleased) {
    return originalClipCursor(rectangle);
  }
  if (!isCursorClipLogged) {
    isCursorClipLogged = true;
    writeLogLine("INFO", "cursorClipIgnored left=%ld top=%ld right=%ld bottom=%ld", rectangle->left, rectangle->top,
      rectangle->right, rectangle->bottom);
  }
  return TRUE;
}

static SHORT WINAPI getAsyncKeyStateDetour(int key) {
  return isGameInForeground() ? originalGetAsyncKeyState(key) : 0;
}

void installInputHooks(const Configuration& configuration) {
  isInputReleased = configuration.releaseInput;
  isConfinementWanted = configuration.confineCursor;
  // display-guard's own confinement calls the real ClipCursor whether or not the game imports it.
  originalClipCursor = reinterpret_cast<ClipCursorFunction>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("user32.dll"),
    "ClipCursor")));
  if (originalClipCursor == nullptr) {
    fatalError("user32.dll has no ClipCursor");
  }
  if (isInputReleased || isConfinementWanted) {
    hookUser32("ClipCursor", &clipCursorDetour, &originalClipCursor);
  }
  if (!isInputReleased) {
    writeLogLine("INFO", "inputLeftToTheGame");
    return;
  }
  whenModuleLoads("dinput8.dll", &hookDirectInput8);
  whenModuleLoads("dinput.dll", &hookOldDirectInput);
  hookUser32("SetWindowsHookExA", &setWindowsHookExDetour<false>, &originalSetWindowsHookExA);
  hookUser32("SetWindowsHookExW", &setWindowsHookExDetour<true>, &originalSetWindowsHookExW);
  hookUser32("RegisterRawInputDevices", &registerRawInputDevicesDetour, &originalRegisterRawInputDevices);
  hookUser32("SetCursorPos", &setCursorPosDetour, &originalSetCursorPos);
  hookUser32("GetAsyncKeyState", &getAsyncKeyStateDetour, &originalGetAsyncKeyState);
  writeLogLine("INFO", "inputReleased");
}
