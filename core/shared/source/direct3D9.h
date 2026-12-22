#pragma once

#include <windows.h>
#include <d3d9.h>

#include "hookRegistry.h"

#include <cstddef>

// Slots in the method tables of IDirect3D9, IDirect3DDevice9 and IDirect3DSwapChain9.
const size_t direct3DCreateDeviceSlot = 16;
const size_t deviceCreateAdditionalSwapChainSlot = 13;
const size_t deviceResetSlot = 16;
const size_t devicePresentSlot = 17;
const size_t swapChainPresentSlot = 3;

typedef HRESULT (STDMETHODCALLTYPE* CreateDeviceFunction)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
  IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE* PresentFunction)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT (STDMETHODCALLTYPE* SwapChainPresentFunction)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND,
  const RGNDATA*, DWORD);

// Calls back once with the first IDirect3D9 the game creates, on the thread creating it and before the game has
// it. Every IDirect3D9 shares one method table, so hooks on this object's methods cover the ones created later.
// initializeHookRegistry comes first. With isExtended the game gets a Direct3D 9Ex object each time it asks for a plain
// one, and the callback too; both kinds, and the devices they make, share their methods, so other plugins' hooks cover it.
void whenDirect3D9IsCreated(void (*callback)(IDirect3D9* direct3D), bool isExtended = false);

// Direct3D's own function behind a method of the device. Windows' compatibility layer puts wrappers over some methods of every
// new device, Reset, CreateAdditionalSwapChain and Release among them, and Direct3D takes them off again once the game records
// a state block: a hook on the wrapper would then no longer be called, and one on Direct3D's own function is either way. For a
// device the game does not have yet.
void* ownDeviceMethod(IDirect3DDevice9* device, size_t slot);

// hookMethod on ownDeviceMethod.
template <typename Function>
void hookOwnDeviceMethod(const char* methodName, IDirect3DDevice9* device, size_t slot, Function detour, Function* original) {
  installHookOnce(methodName, ownDeviceMethod(device, slot), reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

// Hooks the two ways a game presents a frame, the device's Present and its implicit swap chain's, once each
// however many devices come. One can call the other, so a detour that must act once a frame counts its depth.
void hookPresents(IDirect3DDevice9* device, PresentFunction presentDetour, PresentFunction* originalPresent,
  SwapChainPresentFunction swapChainPresentDetour, SwapChainPresentFunction* originalSwapChainPresent);
