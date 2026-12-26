#pragma once

#include <windows.h>
#include <d3d9.h>

#include "hookRegistry.h"

#include <cstddef>

// Slots in the method tables of IDirect3D9, IDirect3DDevice9 and IDirect3DSwapChain9, and of the 9Ex forms of the first two.
const size_t direct3DCreateDeviceSlot = 16;
const size_t direct3DCreateDeviceExSlot = 20;
const size_t deviceCreateAdditionalSwapChainSlot = 13;
const size_t deviceResetSlot = 16;
const size_t devicePresentSlot = 17;
const size_t devicePresentExSlot = 121;
const size_t deviceResetExSlot = 132;
const size_t swapChainPresentSlot = 3;

typedef HRESULT (STDMETHODCALLTYPE* CreateDeviceFunction)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
  IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE* CreateDeviceExFunction)(IDirect3D9Ex*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
  D3DDISPLAYMODEEX*, IDirect3DDevice9Ex**);
typedef HRESULT (STDMETHODCALLTYPE* PresentFunction)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT (STDMETHODCALLTYPE* PresentExFunction)(IDirect3DDevice9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* SwapChainPresentFunction)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND,
  const RGNDATA*, DWORD);

// Calls back with the first IDirect3D9 the game creates and with the first IDirect3D9Ex, on the thread creating it and before
// the game has it; extended is null for the plain one. All of a kind share one method table, so hooks on this object's methods
// cover the ones created later. initializeHookRegistry comes first. With isExtended the game gets a Direct3D 9Ex object each
// time it asks for a plain one, and the callback too; both kinds, and the devices they make, share the plain one's methods, so
// other plugins' hooks cover it.
void whenDirect3D9IsCreated(void (*callback)(IDirect3D9* direct3D, IDirect3D9Ex* extended), bool isExtended = false);

struct CreatedDevice9 {
  IDirect3DDevice9* device;
  DWORD behaviorFlags;
  const D3DPRESENT_PARAMETERS* parameters;
};

// Calls back with each device the game creates that can show frames, whether with CreateDevice or CreateDeviceEx, on the thread
// creating it and before the game has it. Not together with whenDirect3D9IsCreated.
void whenDevice9IsCreated(void (*callback)(const CreatedDevice9& created));

// Direct3D's own function behind a method of the device. Windows' compatibility layer puts wrappers over some methods of every
// new device, Reset, CreateAdditionalSwapChain and Release among them, and Direct3D takes them off again once the game records
// a state block: a hook on the wrapper would then no longer be called, and one on Direct3D's own function is either way. For a
// device the game does not have yet. A slot of 9Ex's own methods is for a 9Ex device.
void* ownDeviceMethod(IDirect3DDevice9* device, size_t slot);

// hookMethod on ownDeviceMethod.
template <typename Function>
void hookOwnDeviceMethod(const char* methodName, IDirect3DDevice9* device, size_t slot, Function detour, Function* original) {
  installHookOnce(methodName, ownDeviceMethod(device, slot), reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

// The device as a 9Ex one, with a reference of its own, or null.
IDirect3DDevice9Ex* extendedDevice(IDirect3DDevice9* device);

struct PresentDetours9 {
  PresentFunction present;
  PresentFunction* originalPresent;
  PresentExFunction presentEx;
  PresentExFunction* originalPresentEx;
  SwapChainPresentFunction swapChainPresent;
  SwapChainPresentFunction* originalSwapChainPresent;
};

// Hooks the ways a game presents a frame, the device's Present, a 9Ex device's PresentEx and its implicit swap chain's Present,
// once each however many devices come. One can call the other, so a detour that must act once a frame counts its depth.
void hookPresents(IDirect3DDevice9* device, const PresentDetours9& detours);

// Null for what is not followed.
struct FrameFollower9 {
  // The frame is drawn and about to be shown.
  void (*before)(IDirect3DDevice9* device);
  void (*after)(IDirect3DDevice9* device, HRESULT result);
};

// Calls the follower once for each frame the game shows, in whichever of these ways, with this device or another.
void followFrames(IDirect3DDevice9* device, const FrameFollower9& follower);
