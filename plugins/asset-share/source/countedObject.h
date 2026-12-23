#pragma once

#include <windows.h>
#include <unknwn.h>

// Direct3D holds one under a key of a resource and lets it go when the resource ends, inside a lock of its own: destructors
// may take locks nobody calls Direct3D with, and never call it.
class CountedObject : public IUnknown {
public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** object) override {
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(InterlockedIncrement(&references));
  }
  ULONG STDMETHODCALLTYPE Release() override {
    const LONG left = InterlockedDecrement(&references);
    if (left == 0) {
      delete this;
    }
    return static_cast<ULONG>(left);
  }
  // A reference for whom has only the address, false when the last one is gone already.
  bool holdIfAlive() {
    LONG count = references;
    while (count != 0) {
      const LONG seen = InterlockedCompareExchange(&references, count + 1, count);
      if (seen == count) {
        return true;
      }
      count = seen;
    }
    return false;
  }
  CountedObject(const CountedObject&) = delete;
  CountedObject& operator=(const CountedObject&) = delete;

protected:
  CountedObject() = default;
  virtual ~CountedObject() = default;

private:
  volatile LONG references = 1;
};

// A reference that goes with its scope.
template <typename Object>
class Held {
public:
  explicit Held(Object* heldObject) : object(heldObject) {
  }
  ~Held() {
    if (object != nullptr) {
      object->Release();
    }
  }
  Held(const Held&) = delete;
  Held& operator=(const Held&) = delete;
  Object* operator->() const {
    return object;
  }
  Object* get() const {
    return object;
  }
  explicit operator bool() const {
    return object != nullptr;
  }

private:
  Object* const object;
};
