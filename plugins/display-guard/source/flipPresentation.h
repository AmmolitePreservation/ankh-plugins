#pragma once

#include <d3d9.h>

// The device shows its frames by flipping (D3DSWAPEFFECT_FLIPEX, Direct3D 9Ex), which Windows treats like fullscreen. A
// flip chain has no multisampling, cannot be locked, keeps no contents and scales nothing, so the game draws into a canvas
// of ours that can do what the back buffer it asked for can. The canvas is what every call gives it as its back buffer;
// presenting copies it into the chain.

// Installs the hooks; any device of the process will do, as all share their methods.
void installFlipPresentation(IDirect3DDevice9* device);

// The chain for a window of this size, showing a canvas with these parameters.
D3DPRESENT_PARAMETERS flipChainParameters(const D3DPRESENT_PARAMETERS& canvas, SIZE window);

// After the device's creation, and after a reset of it: makes the canvas and has the device draw into it, with the state a
// new device has (a 9Ex device keeps its state over a reset).
void attachCanvas(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS& canvas);

// Before the game makes another device: a window takes one flip chain, and a device the game has let go of can live on for a
// reference it forgot. That one gives the window up and keeps an own small one, which resetDevice (Direct3D's own Reset) does.
void retireDevice(HRESULT (STDMETHODCALLTYPE* resetDevice)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*));

// The game's device is gone from the hooks' view until attachCanvas; called before a reset.
void detachCanvas(IDirect3DDevice9* device);

// Copies the source part of the canvas (null: all of it) to where the picture goes in the window (null: all of it).
// False when the chain no longer has the window's size, and nothing was copied.
bool copyCanvas(IDirect3DDevice9* device, const RECT* source, const RECT* picture, SIZE window);

// The targets, viewport and scissor rectangle of the device, taken over a reset the game knows nothing of.
struct DrawingTargets {
  IDirect3DSurface9* targets[4];
  IDirect3DSurface9* depth;
  D3DVIEWPORT9 viewport;
  RECT scissor;
};

DrawingTargets takeDrawingTargets(IDirect3DDevice9* device);
void putBackDrawingTargets(IDirect3DDevice9* device, const DrawingTargets& drawing);
